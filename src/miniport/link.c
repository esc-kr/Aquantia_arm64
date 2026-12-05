// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: the service work, which reads the link state and the
 * counters of the firmware one time in each second.
 *
 * Upstream: aq_nic.c:243 aq_nic_service_task and aq_nic.c:164
 * aq_nic_update_link_status do the same work for Linux.
 */

#include "miniport.h"

VOID AqIndicateLinkState(PAQ_ADAPTER Adapter)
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
	link.PauseFunctions = NdisPauseFunctionsUnsupported;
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

	if (Adapter->FwOps->update_link_status(hw))
		return FALSE;

	mbps = hw->aq_link_status.mbps;
	if (mbps == Adapter->LinkMbps)
		return FALSE;

	Adapter->HwOps->hw_interrupt_moderation_set(hw);

	/* Step 1 of the plan has no flow control. */
	if (Adapter->HwOps->hw_set_fc)
		Adapter->HwOps->hw_set_fc(hw, AQ_NIC_FC_OFF, 0U);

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
	NdisReleaseSpinLock(&Adapter->TxLock);

	/* With LinkMbps 0, the send path adds no frame to the queue. */
	if (!mbps)
		AqTxAbort(Adapter, NDIS_STATUS_MEDIA_DISCONNECTED);

	return TRUE;
}

VOID AqServiceWork(PVOID WorkItemContext, NDIS_HANDLE NdisIoWorkItemHandle)
{
	PAQ_ADAPTER adapter = WorkItemContext;
	BOOLEAN changed = FALSE;

	UNREFERENCED_PARAMETER(NdisIoWorkItemHandle);

	KeWaitForSingleObject(&adapter->HwMutex, Executive, KernelMode, FALSE,
			      NULL);
	if (adapter->HwUp && !AqIsRemoved(adapter)) {
		changed = AqUpdateLink(adapter);
		if (adapter->FwOps->update_stats)
			adapter->FwOps->update_stats(&adapter->Hw);
	}
	KeReleaseMutex(&adapter->HwMutex, FALSE);

	if (changed)
		AqIndicateLinkState(adapter);

	AqTxWatch(adapter);

	AqWorkDone(&adapter->ServiceWork);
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
