// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: the power states of the adapter and wake-on-LAN.
 *
 * Upstream: aq_pci_func.c:379 aq_suspend_common and :400
 * atl_resume_common do the same work for Linux, with aq_nic.c:1454
 * aq_nic_set_power. The firmware watches the network while the adapter
 * is in D3, and it makes the wake signal of the bus.
 *
 * Windows gives the wake settings with OID_PM_PARAMETERS before each
 * OID_PNP_SET_POWER to a low power state (Microsoft, "Low Power for Wake
 * on LAN" and "Low Power on Media Disconnect"). NDIS arms the bus: it
 * sends IRP_MN_WAIT_WAKE to the bus driver.
 *
 * Upstream has two wake modes (aq_nic.h:93, AQ_NIC_WOL_MODES):
 *   WAKE_MAGIC  a magic packet. Windows: NDIS_PM_WOL_MAGIC_PACKET_ENABLED.
 *   WAKE_PHY    the link comes up. Windows: wake on media connect,
 *               NDIS_PM_WAKE_ON_LINK_CHANGE_ENABLED.
 */

#include "miniport.h"

/*
 * The firmware 1.x interface has only the magic packet:
 * hw_atl_utils.c, aq_fw1x_set_power reads only WAKE_MAGIC.
 */
static BOOLEAN AqWakeOnLink(PAQ_ADAPTER Adapter)
{
	return (BOOLEAN)(Adapter->FwOps->set_power &&
			 Adapter->FwOps != &aq_fw_1x_ops);
}

VOID AqPowerCapabilities(PAQ_ADAPTER Adapter,
			 NDIS_PM_CAPABILITIES *Capabilities)
{
	NdisZeroMemory(Capabilities, sizeof(*Capabilities));
	Capabilities->Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
	Capabilities->Header.Revision = NDIS_PM_CAPABILITIES_REVISION_2;
	Capabilities->Header.Size = NDIS_SIZEOF_NDIS_PM_CAPABILITIES_REVISION_2;
	Capabilities->MinMagicPacketWakeUp = NdisDeviceStateUnspecified;
	Capabilities->MinPatternWakeUp = NdisDeviceStateUnspecified;
	Capabilities->MinLinkChangeWakeUp = NdisDeviceStateUnspecified;

	if (!Adapter->FwOps->set_power)
		return;

	/* The magic packet is not in the number of the wake patterns. */
	Capabilities->SupportedWoLPacketPatterns =
		NDIS_PM_WOL_MAGIC_PACKET_SUPPORTED;
	Capabilities->MinMagicPacketWakeUp = NdisDeviceStateD3;

	if (AqWakeOnLink(Adapter)) {
		Capabilities->SupportedWakeUpEvents =
			NDIS_PM_WAKE_ON_MEDIA_CONNECT_SUPPORTED;
		Capabilities->MinLinkChangeWakeUp = NdisDeviceStateD3;
	}
}

/*
 * OID_PM_PARAMETERS: the wake modes for the next low power state. A
 * mode that the driver did not report gives
 * NDIS_STATUS_INVALID_PARAMETER, as Microsoft's page for the OID says.
 */
NDIS_STATUS AqOidPmParameters(PAQ_ADAPTER Adapter, PVOID Buffer, ULONG Length,
			      PULONG Needed)
{
	const NDIS_PM_PARAMETERS *parameters = Buffer;
	ULONG patterns;
	ULONG flags;
	u32 wol = 0U;

	*Needed = NDIS_SIZEOF_NDIS_PM_PARAMETERS_REVISION_1;
	if (Length < *Needed)
		return NDIS_STATUS_INVALID_LENGTH;

	patterns = parameters->EnabledWoLPacketPatterns;
	flags = parameters->WakeUpFlags;

	if (parameters->EnabledProtocolOffloads)
		return NDIS_STATUS_INVALID_PARAMETER;

	if (patterns & ~(ULONG)NDIS_PM_WOL_MAGIC_PACKET_ENABLED)
		return NDIS_STATUS_INVALID_PARAMETER;
	if (patterns & NDIS_PM_WOL_MAGIC_PACKET_ENABLED) {
		if (!Adapter->FwOps->set_power)
			return NDIS_STATUS_INVALID_PARAMETER;
		wol |= WAKE_MAGIC;
	}

	if (flags & ~(ULONG)NDIS_PM_WAKE_ON_LINK_CHANGE_ENABLED)
		return NDIS_STATUS_INVALID_PARAMETER;
	if (flags & NDIS_PM_WAKE_ON_LINK_CHANGE_ENABLED) {
		if (!AqWakeOnLink(Adapter))
			return NDIS_STATUS_INVALID_PARAMETER;
		wol |= WAKE_PHY;
	}

	AqHwLock(Adapter);
	Adapter->Cfg.wol = wol;
	AqHwUnlock(Adapter);

	return NDIS_STATUS_SUCCESS;
}

/*
 * OID_PNP_SET_POWER.
 *
 * To a low power state, as aq_suspend_common: stop the data path, keep
 * the link when a wake mode is set (aq_nic_deinit with link_down =
 * !wol), then give the wake modes to the firmware. The service timer
 * stops: "Cancel all NDIS timers" (Microsoft, OID_PNP_SET_POWER), and
 * aq_nic.c:1434 in aq_nic_stop.
 *
 * To D0, as atl_resume_common: aq_nic_init and aq_nic_start, which
 * start with a reset of the chip.
 *
 * The result is always success: Microsoft's page has no status for a
 * request that failed.
 */
NDIS_STATUS AqSetPower(PAQ_ADAPTER Adapter, NDIS_DEVICE_POWER_STATE State)
{
	BOOLEAN started = FALSE;
	BOOLEAN stopped = FALSE;
	BOOLEAN wasUp;
	int err;

	AqHwLock(Adapter);
	if (State == NdisDeviceStateD0) {
		if (Adapter->PowerState != NdisDeviceStateD0) {
			Adapter->PowerState = NdisDeviceStateD0;
			if (!AqIsRemoved(Adapter)) {
				started = TRUE;
				Adapter->LinkStateDirty = TRUE;
				if (AqNicUp(Adapter) != NDIS_STATUS_SUCCESS) {
					/*
					 * aq_pci_func.c:428: aq_nic_deinit with
					 * link_down after a failed start. Then
					 * the service work starts the chip one
					 * more time (AqRestartCheck).
					 */
					if (!AqIsRemoved(Adapter) &&
					    Adapter->FwOps->deinit)
						Adapter->FwOps->deinit(&Adapter->Hw);
					Adapter->StartFailed = TRUE;
				}
			}
		}
	} else {
		if (Adapter->PowerState == NdisDeviceStateD0) {
			stopped = TRUE;
			Adapter->StartFailed = FALSE;
			wasUp = Adapter->HwUp;
			AqNicDown(Adapter, NDIS_STATUS_LOW_POWER_STATE,
				  (BOOLEAN)!Adapter->Cfg.wol);

			/*
			 * aq_nic_set_power. As Upstream, a failure does not
			 * stop the change of the power state: the adapter
			 * then does not wake the computer.
			 */
			if (wasUp && !AqIsRemoved(Adapter) &&
			    Adapter->FwOps->set_power) {
				err = Adapter->FwOps->set_power(
					&Adapter->Hw, AQ_HW_POWER_STATE_D3,
					Adapter->CurrentAddress);
				if (err < 0)
					pr_err("atlantic: the firmware did not take the power state, error %d\n",
					       err);
			}
		}
		Adapter->PowerState = State;
	}
	AqHwUnlock(Adapter);

	/*
	 * The cancel waits for a timer function that is in progress. A
	 * service work that is in the queue finds HwUp FALSE, and it does
	 * not touch the chip.
	 */
	if (stopped)
		(void)NdisCancelTimerObject(Adapter->ServiceTimer);

	/*
	 * The service work sends the link state: down at its first run,
	 * and up when the firmware has a link again.
	 */
	if (started)
		AqServiceTimerStart(Adapter);

	return NDIS_STATUS_SUCCESS;
}
