// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: the service work, which reads the link state and the
 * counters of the firmware one time in each second.
 *
 * Upstream: aq_nic.c:243 aq_nic_service_task and aq_nic.c:164
 * aq_nic_update_link_status do the same work for Linux.
 *
 * Flow control: aq_nic_cfg_s.fc.req has the pause frame directions that
 * the driver asks for. The firmware negotiates with the link partner,
 * and get_flow_control gives the result. Upstream gives AQ_NIC_FC_RX to
 * Linux as "rx_pause" and AQ_NIC_FC_TX as "tx_pause"
 * (aq_ethtool.c, aq_ethtool_get_pauseparam); the driver gives them to
 * Windows as "receive" and "send".
 */

#include "miniport.h"

C_ASSERT(AQ_NIC_FC_OFF == 0 && AQ_NIC_FC_TX == 1 && AQ_NIC_FC_RX == 2 &&
	 AQ_NIC_FC_FULL == 3);

NDIS_SUPPORTED_PAUSE_FUNCTIONS AqPauseFunctions(ULONG FlowControl)
{
	switch (FlowControl & AQ_NIC_FC_FULL) {
	case AQ_NIC_FC_FULL:
		return NdisPauseFunctionsSendAndReceive;
	case AQ_NIC_FC_TX:
		return NdisPauseFunctionsSendOnly;
	case AQ_NIC_FC_RX:
		return NdisPauseFunctionsReceiveOnly;
	default:
		return NdisPauseFunctionsUnsupported;
	}
}

static VOID AqIndicateLinkState(PAQ_ADAPTER Adapter)
{
	NDIS_STATUS_INDICATION indication;
	NDIS_LINK_STATE link;
	ULONG mbps = Adapter->LinkMbps;

	NdisZeroMemory(&link, sizeof(link));
	link.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
	link.Header.Revision = NDIS_LINK_STATE_REVISION_1;
	link.Header.Size = NDIS_SIZEOF_LINK_STATE_REVISION_1;
	if (mbps) {
		link.MediaConnectState = MediaConnectStateConnected;
		link.MediaDuplexState = Adapter->LinkFullDuplex ?
			MediaDuplexStateFull : MediaDuplexStateHalf;
		link.XmitLinkSpeed = (ULONG64)mbps * 1000000ULL;
		link.RcvLinkSpeed = (ULONG64)mbps * 1000000ULL;
	} else {
		link.MediaConnectState = MediaConnectStateDisconnected;
		link.MediaDuplexState = MediaDuplexStateUnknown;
		link.XmitLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
		link.RcvLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
	}
	link.PauseFunctions = mbps ? AqPauseFunctions(Adapter->LinkPause) :
				     NdisPauseFunctionsUnsupported;
	if (Adapter->Cfg.is_autoneg)
		link.AutoNegotiationFlags =
			NDIS_LINK_STATE_XMIT_LINK_SPEED_AUTO_NEGOTIATED |
			NDIS_LINK_STATE_RCV_LINK_SPEED_AUTO_NEGOTIATED |
			NDIS_LINK_STATE_DUPLEX_AUTO_NEGOTIATED;

	NdisZeroMemory(&indication, sizeof(indication));
	indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
	indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
	indication.Header.Size = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
	indication.SourceHandle = Adapter->MiniportHandle;
	indication.StatusCode = NDIS_STATUS_LINK_STATE;
	indication.StatusBuffer = &link;
	indication.StatusBufferSize = sizeof(link);

	NdisMIndicateStatusEx(Adapter->MiniportHandle, &indication);
}

/*
 * Read the link state from the firmware. The result is TRUE when the
 * speed changed. HwMutex is held.
 */
static BOOLEAN AqUpdateLink(PAQ_ADAPTER Adapter)
{
	struct aq_hw_s *hw = &Adapter->Hw;
	ULONG mbps;
	u32 fc = 0U;

	if (Adapter->FwOps->update_link_status(hw))
		return FALSE;

	/* The firmware 1.x interface has no flow control result. */
	if (Adapter->FwOps->get_flow_control)
		Adapter->FwOps->get_flow_control(hw, &fc);
	Adapter->Cfg.fc.cur = (enum aq_fc_mode)fc;

	mbps = hw->aq_link_status.mbps;
	if (mbps == Adapter->LinkMbps)
		return FALSE;

	Adapter->HwOps->hw_interrupt_moderation_set(hw);

	/* The PTP filters of Atlantic 2, and the delays for the new speed. */
	AqPtpLinkChange(Adapter, mbps, (BOOLEAN)hw->aq_link_status.full_duplex);

	/*
	 * "Driver has to update flow control settings on RX block on any
	 * link event" (aq_nic.c:196).
	 */
	if (Adapter->HwOps->hw_set_fc)
		Adapter->HwOps->hw_set_fc(hw, fc, 0U);

	/*
	 * The link came up: set the send scheduler of the chip, as
	 * aq_nic.c:214 does. No other function writes the weight and the
	 * credit of the traffic class.
	 */
	if (mbps && !Adapter->LinkMbps && Adapter->HwOps->hw_tc_rate_limit_set)
		Adapter->HwOps->hw_tc_rate_limit_set(hw);

	NdisAcquireSpinLock(&Adapter->TxLock);
	Adapter->LinkMbps = mbps;
	Adapter->LinkFullDuplex = (BOOLEAN)hw->aq_link_status.full_duplex;
	Adapter->LinkPause = fc;
	NdisReleaseSpinLock(&Adapter->TxLock);

	/* With LinkMbps 0, the send path adds no frame to the queue. */
	if (!mbps)
		AqTxAbort(Adapter, NDIS_STATUS_MEDIA_DISCONNECTED);

	return TRUE;
}

/* The Linux speed in Mbps and the duplex, as aq_nic.c:1329. */
static u32 AqRateOfSpeed(ULONG64 BitsPerSecond, BOOLEAN FullDuplex)
{
	switch (BitsPerSecond) {
	case 10000000ULL:
		return FullDuplex ? AQ_NIC_RATE_10M : AQ_NIC_RATE_10M_HALF;
	case 100000000ULL:
		return FullDuplex ? AQ_NIC_RATE_100M : AQ_NIC_RATE_100M_HALF;
	case 1000000000ULL:
		return FullDuplex ? AQ_NIC_RATE_1G : AQ_NIC_RATE_1G_HALF;
	case 2500000000ULL:
		return FullDuplex ? AQ_NIC_RATE_2G5 : 0U;
	case 5000000000ULL:
		return FullDuplex ? AQ_NIC_RATE_5G : 0U;
	case 10000000000ULL:
		return FullDuplex ? AQ_NIC_RATE_10G : 0U;
	default:
		return 0U;
	}
}

/*
 * OID_GEN_LINK_PARAMETERS.
 *
 * Speed and duplex, as aq_nic.c:1312 aq_nic_set_link_ksettings: all
 * speeds of the chip with auto-negotiation, or one speed with one
 * duplex mode. Upstream has one switch for the three auto-negotiation
 * flags of Windows, so a request must set all three or none.
 *
 * Pause frames, as aq_ethtool.c aq_ethtool_set_pauseparam: the
 * directions go to fc.req and then to the firmware. With the flag for
 * auto-negotiation of the pause frames, the directions are those of
 * the *FlowControl keyword.
 *
 * The driver makes all checks before the first change. If the firmware
 * then does not take the flow control, the new speed stays.
 */
NDIS_STATUS AqOidLinkParameters(PAQ_ADAPTER Adapter, PVOID Buffer,
				ULONG Length, PULONG Needed)
{
	const ULONG speedFlags =
		NDIS_LINK_STATE_XMIT_LINK_SPEED_AUTO_NEGOTIATED |
		NDIS_LINK_STATE_RCV_LINK_SPEED_AUTO_NEGOTIATED |
		NDIS_LINK_STATE_DUPLEX_AUTO_NEGOTIATED;
	const NDIS_LINK_PARAMETERS *parameters = Buffer;
	struct aq_nic_cfg_s *cfg = &Adapter->Cfg;
	NDIS_STATUS status = NDIS_STATUS_SUCCESS;
	BOOLEAN changed = FALSE;
	BOOLEAN pauseAuto;
	enum aq_fc_mode fc;
	BOOLEAN autoneg;
	u32 rate;

	*Needed = NDIS_SIZEOF_LINK_PARAMETERS_REVISION_1;
	if (Length < *Needed)
		return NDIS_STATUS_INVALID_LENGTH;

	if ((parameters->AutoNegotiationFlags & speedFlags) == speedFlags) {
		autoneg = TRUE;
		rate = (u32)cfg->aq_hw_caps->link_speed_msk;
	} else if (!(parameters->AutoNegotiationFlags & speedFlags)) {
		if (parameters->XmitLinkSpeed != parameters->RcvLinkSpeed ||
		    (parameters->MediaDuplexState != MediaDuplexStateFull &&
		     parameters->MediaDuplexState != MediaDuplexStateHalf))
			return NDIS_STATUS_INVALID_PARAMETER;

		autoneg = FALSE;
		rate = AqRateOfSpeed(parameters->XmitLinkSpeed,
				     (BOOLEAN)(parameters->MediaDuplexState ==
					       MediaDuplexStateFull));
		if (!rate || !(cfg->aq_hw_caps->link_speed_msk & rate))
			return NDIS_STATUS_INVALID_PARAMETER;
	} else {
		return NDIS_STATUS_NOT_SUPPORTED;
	}

	pauseAuto = (BOOLEAN)((parameters->AutoNegotiationFlags &
			       NDIS_LINK_STATE_PAUSE_FUNCTIONS_AUTO_NEGOTIATED) != 0);
	if (pauseAuto) {
		fc = (enum aq_fc_mode)Adapter->FlowControlKeyword;
	} else {
		switch (parameters->PauseFunctions) {
		case NdisPauseFunctionsUnsupported:
			fc = AQ_NIC_FC_OFF;
			break;
		case NdisPauseFunctionsSendOnly:
			fc = AQ_NIC_FC_TX;
			break;
		case NdisPauseFunctionsReceiveOnly:
			fc = AQ_NIC_FC_RX;
			break;
		case NdisPauseFunctionsSendAndReceive:
			fc = AQ_NIC_FC_FULL;
			break;
		default:
			return NDIS_STATUS_INVALID_PARAMETER;
		}
	}

	AqHwLock(Adapter);

	/*
	 * The firmware 1.x interface has no flow control functions, and the
	 * driver reports "pause frames not supported" for it. A request for
	 * no pause frames, or for their auto-negotiation, then changes only
	 * the speed. A request for pause frames is not possible:
	 * "if (!aq_nic->aq_fw_ops->set_flow_control) return -EOPNOTSUPP"
	 * (aq_ethtool.c:798).
	 */
	if (!Adapter->FwOps->set_flow_control) {
		if (!pauseAuto && fc != AQ_NIC_FC_OFF) {
			AqHwUnlock(Adapter);
			return NDIS_STATUS_NOT_SUPPORTED;
		}
		fc = cfg->fc.req;
	}

	if (rate != cfg->link_speed_msk || autoneg != (BOOLEAN)cfg->is_autoneg) {
		if (Adapter->HwUp && !AqIsRemoved(Adapter) &&
		    Adapter->FwOps->set_link_speed(&Adapter->Hw, rate) < 0) {
			status = NDIS_STATUS_HARD_ERRORS;
		} else {
			/* hw_init gives the speeds to the firmware at a start. */
			cfg->link_speed_msk = rate;
			cfg->is_autoneg = autoneg ? true : false;
			changed = TRUE;
		}
	}

	if (status == NDIS_STATUS_SUCCESS && fc != cfg->fc.req) {
		enum aq_fc_mode old = cfg->fc.req;

		/* The firmware functions read fc.req. */
		cfg->fc.req = fc;
		if (Adapter->HwUp && !AqIsRemoved(Adapter) &&
		    Adapter->FwOps->set_flow_control(&Adapter->Hw) < 0) {
			cfg->fc.req = old;
			status = NDIS_STATUS_HARD_ERRORS;
		} else {
			changed = TRUE;
		}
	}

	/*
	 * Microsoft, OID_GEN_LINK_PARAMETERS: tell the new link state. The
	 * link state has the auto-negotiation flags. The service work sends
	 * it in its next period: only that work sends a link state, so two
	 * of them cannot come to Windows in the wrong order.
	 */
	if (changed)
		Adapter->LinkStateDirty = TRUE;

	AqHwUnlock(Adapter);

	return status;
}

VOID AqServiceWork(PVOID WorkItemContext, NDIS_HANDLE NdisIoWorkItemHandle)
{
	PAQ_ADAPTER adapter = WorkItemContext;
	BOOLEAN changed = FALSE;

	UNREFERENCED_PARAMETER(NdisIoWorkItemHandle);

	KeWaitForSingleObject(&adapter->HwMutex, Executive, KernelMode, FALSE,
			      NULL);
	/*
	 * AqSetPower: the start at the return to D0 failed. Start the chip
	 * one more time. AqNicUp begins with a reset of the chip.
	 */
	if (adapter->StartFailed && adapter->PowerState == NdisDeviceStateD0 &&
	    !AqIsRemoved(adapter)) {
		adapter->StartFailed = FALSE;
		(void)AqNicUp(adapter);
	}
	if (adapter->HwUp && !AqIsRemoved(adapter)) {
		changed = AqUpdateLink(adapter);
		if (adapter->FwOps->update_stats)
			adapter->FwOps->update_stats(&adapter->Hw);
	}
	/* AqSetPower, AqOidLinkParameters and the reset ask for it. */
	if (adapter->LinkStateDirty) {
		adapter->LinkStateDirty = FALSE;
		changed = TRUE;
	}
	KeReleaseMutex(&adapter->HwMutex, FALSE);

	if (changed)
		AqIndicateLinkState(adapter);

	AqTxWatch(adapter);
	AqPtpTxWatch(adapter);

	AqWorkDone(&adapter->ServiceWork);
}

/* The first link check comes after 100 ms, then one in each period. */
VOID AqServiceTimerStart(PAQ_ADAPTER Adapter)
{
	LARGE_INTEGER due;

	due.QuadPart = -1000000LL;
	NdisSetTimerObject(Adapter->ServiceTimer, due, AQ_SERVICE_PERIOD_MS,
			   Adapter);
}

VOID AqServiceTimer(PVOID SystemSpecific1, PVOID FunctionContext,
		    PVOID SystemSpecific2, PVOID SystemSpecific3)
{
	PAQ_ADAPTER adapter = FunctionContext;

	UNREFERENCED_PARAMETER(SystemSpecific1);
	UNREFERENCED_PARAMETER(SystemSpecific2);
	UNREFERENCED_PARAMETER(SystemSpecific3);

	AqWorkQueue(&adapter->ServiceWork, AqServiceWork, adapter);
}
