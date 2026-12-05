// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: OID requests. NDIS calls AqOidRequest at
 * PASSIVE_LEVEL and sends one request at a time, so each request is
 * complete when the function returns.
 */

#include "miniport.h"

/*
 * The OIDs that this file answers. OID_GEN_LINK_PARAMETERS is not in
 * the list: step 1 of the plan has no forced link speed. NDIS answers
 * the queries for the offloads and for RSS from the attributes of the
 * adapter. OID_GEN_RECEIVE_SCALE_PARAMETERS must be the last entry:
 * AqSetGeneralAttributes takes it out when the adapter has no RSS.
 */
NDIS_OID AqSupportedOids[] = {
	OID_GEN_HARDWARE_STATUS,
	OID_GEN_MEDIA_SUPPORTED,
	OID_GEN_MEDIA_IN_USE,
	OID_GEN_MAXIMUM_LOOKAHEAD,
	OID_GEN_CURRENT_LOOKAHEAD,
	OID_GEN_MAXIMUM_FRAME_SIZE,
	OID_GEN_MAXIMUM_TOTAL_SIZE,
	OID_GEN_TRANSMIT_BUFFER_SPACE,
	OID_GEN_RECEIVE_BUFFER_SPACE,
	OID_GEN_TRANSMIT_BLOCK_SIZE,
	OID_GEN_RECEIVE_BLOCK_SIZE,
	OID_GEN_VENDOR_ID,
	OID_GEN_VENDOR_DESCRIPTION,
	OID_GEN_VENDOR_DRIVER_VERSION,
	OID_GEN_CURRENT_PACKET_FILTER,
	OID_GEN_MAC_OPTIONS,
	OID_GEN_MEDIA_CONNECT_STATUS,
	OID_GEN_LINK_SPEED,
	OID_GEN_XMIT_OK,
	OID_GEN_RCV_OK,
	OID_GEN_XMIT_ERROR,
	OID_GEN_RCV_ERROR,
	OID_GEN_RCV_NO_BUFFER,
	OID_GEN_STATISTICS,
	OID_GEN_INTERRUPT_MODERATION,
	OID_802_3_PERMANENT_ADDRESS,
	OID_802_3_CURRENT_ADDRESS,
	OID_802_3_MULTICAST_LIST,
	OID_802_3_MAXIMUM_LIST_SIZE,
	OID_802_3_RCV_ERROR_ALIGNMENT,
	OID_802_3_XMIT_ONE_COLLISION,
	OID_802_3_XMIT_MORE_COLLISIONS,
	OID_PNP_QUERY_POWER,
	OID_PNP_SET_POWER,
	OID_TCP_OFFLOAD_PARAMETERS,
	OID_OFFLOAD_ENCAPSULATION,
	OID_GEN_RECEIVE_SCALE_PARAMETERS,
};

const ULONG AqSupportedOidsLength = sizeof(AqSupportedOids);

static const char AqVendorDescription[] = AQ_VENDOR_DESCRIPTION;

VOID AqHwLock(PAQ_ADAPTER Adapter)
{
	KeWaitForSingleObject(&Adapter->HwMutex, Executive, KernelMode, FALSE,
			      NULL);
}

VOID AqHwUnlock(PAQ_ADAPTER Adapter)
{
	KeReleaseMutex(&Adapter->HwMutex, FALSE);
}

/*
 * The total number of bytes, as aq_nic.c:1060 aq_nic_get_stats makes it:
 * the one counter of the firmware when it has a value, and the sum of
 * the counters for each frame type when it does not.
 */
static ULONG64 AqRxOctets(const struct aq_stats_s *Stats)
{
	if (Stats->brc)
		return Stats->brc;
	return Stats->ubrc + Stats->mbrc + Stats->bbrc;
}

static ULONG64 AqTxOctets(const struct aq_stats_s *Stats)
{
	if (Stats->btc)
		return Stats->btc;
	return Stats->ubtc + Stats->mbtc + Stats->bbtc;
}

/*
 * The frame and byte counters come from the firmware, as Upstream gets
 * them (aq_nic.c:1060 aq_nic_get_stats). The service work reads them
 * one time in each second.
 *
 * The B0 firmware interface of Atlantic 2 gives only the total number
 * of bytes (hw_atl2_utils_fw.c, aq_a2_fill_b0_stats). So for Atlantic 2
 * the driver does not report the byte counters for each frame type.
 */
static VOID AqFillStatistics(PAQ_ADAPTER Adapter, NDIS_STATISTICS_INFO *Info)
{
	const struct aq_stats_s *stats = &Adapter->Hw.curr_stats;

	NdisZeroMemory(Info, sizeof(*Info));
	Info->Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
	Info->Header.Revision = NDIS_STATISTICS_INFO_REVISION_1;
	Info->Header.Size = NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
	Info->SupportedStatistics =
		NDIS_STATISTICS_FLAGS_VALID_DIRECTED_FRAMES_RCV |
		NDIS_STATISTICS_FLAGS_VALID_MULTICAST_FRAMES_RCV |
		NDIS_STATISTICS_FLAGS_VALID_BROADCAST_FRAMES_RCV |
		NDIS_STATISTICS_FLAGS_VALID_BYTES_RCV |
		NDIS_STATISTICS_FLAGS_VALID_RCV_DISCARDS |
		NDIS_STATISTICS_FLAGS_VALID_RCV_ERROR |
		NDIS_STATISTICS_FLAGS_VALID_DIRECTED_FRAMES_XMIT |
		NDIS_STATISTICS_FLAGS_VALID_MULTICAST_FRAMES_XMIT |
		NDIS_STATISTICS_FLAGS_VALID_BROADCAST_FRAMES_XMIT |
		NDIS_STATISTICS_FLAGS_VALID_BYTES_XMIT |
		NDIS_STATISTICS_FLAGS_VALID_XMIT_ERROR |
		NDIS_STATISTICS_FLAGS_VALID_XMIT_DISCARDS;
	if (!AqIsAtlantic2(Adapter))
		Info->SupportedStatistics |=
			NDIS_STATISTICS_FLAGS_VALID_DIRECTED_BYTES_RCV |
			NDIS_STATISTICS_FLAGS_VALID_MULTICAST_BYTES_RCV |
			NDIS_STATISTICS_FLAGS_VALID_BROADCAST_BYTES_RCV |
			NDIS_STATISTICS_FLAGS_VALID_DIRECTED_BYTES_XMIT |
			NDIS_STATISTICS_FLAGS_VALID_MULTICAST_BYTES_XMIT |
			NDIS_STATISTICS_FLAGS_VALID_BROADCAST_BYTES_XMIT;

	Info->ifHCInUcastPkts = stats->uprc;
	Info->ifHCInMulticastPkts = stats->mprc;
	Info->ifHCInBroadcastPkts = stats->bprc;
	Info->ifHCInUcastOctets = stats->ubrc;
	Info->ifHCInMulticastOctets = stats->mbrc;
	Info->ifHCInBroadcastOctets = stats->bbrc;
	Info->ifHCInOctets = AqRxOctets(stats);
	Info->ifInErrors = stats->erpr + Adapter->Counters.RxErrors;
	Info->ifInDiscards = stats->dpc + Adapter->Counters.RxDropped;

	Info->ifHCOutUcastPkts = stats->uptc;
	Info->ifHCOutMulticastPkts = stats->mptc;
	Info->ifHCOutBroadcastPkts = stats->bptc;
	Info->ifHCOutUcastOctets = stats->ubtc;
	Info->ifHCOutMulticastOctets = stats->mbtc;
	Info->ifHCOutBroadcastOctets = stats->bbtc;
	Info->ifHCOutOctets = AqTxOctets(stats);
	Info->ifOutErrors = stats->erpt;
	Info->ifOutDiscards = Adapter->Counters.TxDropped;
}

static NDIS_STATUS AqOidQuery(PAQ_ADAPTER Adapter, PNDIS_OID_REQUEST Request)
{
	PVOID buffer = Request->DATA.QUERY_INFORMATION.InformationBuffer;
	ULONG length = Request->DATA.QUERY_INFORMATION.InformationBufferLength;
	const struct aq_stats_s *stats = &Adapter->Hw.curr_stats;
	NDIS_INTERRUPT_MODERATION_PARAMETERS moderation;
	NDIS_STATISTICS_INFO statistics;
	NDIS_HARDWARE_STATUS hardwareStatus;
	NDIS_MEDIUM medium;
	const VOID *source;
	ULONG64 value64 = 0;
	ULONG value32 = 0;
	ULONG size = sizeof(value32);
	BOOLEAN counter = FALSE;

	source = &value32;

	switch (Request->DATA.QUERY_INFORMATION.Oid) {
	case OID_GEN_HARDWARE_STATUS:
		hardwareStatus = Adapter->HwUp ? NdisHardwareStatusReady :
						 NdisHardwareStatusNotReady;
		source = &hardwareStatus;
		size = sizeof(hardwareStatus);
		break;

	case OID_GEN_MEDIA_SUPPORTED:
	case OID_GEN_MEDIA_IN_USE:
		medium = NdisMedium802_3;
		source = &medium;
		size = sizeof(medium);
		break;

	case OID_GEN_MAXIMUM_LOOKAHEAD:
	case OID_GEN_MAXIMUM_FRAME_SIZE:
		value32 = AqMtu(Adapter);
		break;

	case OID_GEN_CURRENT_LOOKAHEAD:
		value32 = Adapter->Lookahead;
		break;

	case OID_GEN_MAXIMUM_TOTAL_SIZE:
		value32 = Adapter->MaxFrame;
		break;

	/* One descriptor has one buffer of this size. */
	case OID_GEN_TRANSMIT_BLOCK_SIZE:
	case OID_GEN_RECEIVE_BLOCK_SIZE:
		value32 = AQ_BUFFER_SIZE;
		break;

	case OID_GEN_TRANSMIT_BUFFER_SPACE:
		value32 = AQ_BUFFER_SIZE * AQ_TX_DESC_COUNT;
		break;

	case OID_GEN_RECEIVE_BUFFER_SPACE:
		value32 = AQ_BUFFER_SIZE * AQ_RX_DESC_COUNT * Adapter->RxQueues;
		break;

	case OID_GEN_VENDOR_ID:
		/* The three bytes that identify the maker, then one zero. */
		value32 = Adapter->PermanentAddress[0] |
			  (Adapter->PermanentAddress[1] << 8) |
			  (Adapter->PermanentAddress[2] << 16);
		break;

	case OID_GEN_VENDOR_DESCRIPTION:
		source = AqVendorDescription;
		size = sizeof(AqVendorDescription);
		break;

	case OID_GEN_VENDOR_DRIVER_VERSION:
		value32 = (AQ_DRIVER_VERSION_MAJOR << 16) |
			  AQ_DRIVER_VERSION_MINOR;
		break;

	case OID_GEN_CURRENT_PACKET_FILTER:
		value32 = Adapter->PacketFilter;
		break;

	case OID_GEN_MAC_OPTIONS:
		value32 = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
			  NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
			  NDIS_MAC_OPTION_NO_LOOPBACK;
		break;

	case OID_GEN_MEDIA_CONNECT_STATUS:
		value32 = Adapter->LinkMbps ? NdisMediaStateConnected :
					      NdisMediaStateDisconnected;
		break;

	case OID_GEN_LINK_SPEED:
		/* The unit is 100 bits in each second. */
		value32 = Adapter->LinkMbps * 10000U;
		break;

	case OID_GEN_XMIT_OK:
		value64 = stats->uptc + stats->mptc + stats->bptc;
		counter = TRUE;
		break;

	case OID_GEN_RCV_OK:
		value64 = stats->uprc + stats->mprc + stats->bprc;
		counter = TRUE;
		break;

	case OID_GEN_XMIT_ERROR:
		value64 = stats->erpt;
		counter = TRUE;
		break;

	case OID_GEN_RCV_ERROR:
		value64 = stats->erpr + Adapter->Counters.RxErrors;
		counter = TRUE;
		break;

	case OID_GEN_RCV_NO_BUFFER:
		value64 = stats->dpc;
		counter = TRUE;
		break;

	case OID_802_3_RCV_ERROR_ALIGNMENT:
	case OID_802_3_XMIT_ONE_COLLISION:
	case OID_802_3_XMIT_MORE_COLLISIONS:
		/* The Hardware layer has no counter for these. */
		value32 = 0;
		break;

	case OID_GEN_STATISTICS:
		AqFillStatistics(Adapter, &statistics);
		source = &statistics;
		size = sizeof(statistics);
		break;

	case OID_GEN_INTERRUPT_MODERATION:
		NdisZeroMemory(&moderation, sizeof(moderation));
		moderation.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
		moderation.Header.Revision =
			NDIS_INTERRUPT_MODERATION_PARAMETERS_REVISION_1;
		moderation.Header.Size =
			NDIS_SIZEOF_INTERRUPT_MODERATION_PARAMETERS_REVISION_1;
		moderation.InterruptModeration =
			(Adapter->Cfg.itr == AQ_CFG_INTERRUPT_MODERATION_OFF) ?
			NdisInterruptModerationDisabled :
			NdisInterruptModerationEnabled;
		source = &moderation;
		size = sizeof(moderation);
		break;

	case OID_802_3_PERMANENT_ADDRESS:
		source = Adapter->PermanentAddress;
		size = ETH_ALEN;
		break;

	case OID_802_3_CURRENT_ADDRESS:
		source = Adapter->CurrentAddress;
		size = ETH_ALEN;
		break;

	case OID_802_3_MULTICAST_LIST:
		source = Adapter->McList;
		size = Adapter->McCount * ETH_ALEN;
		break;

	case OID_802_3_MAXIMUM_LIST_SIZE:
		value32 = AQ_HW_MULTICAST_ADDRESS_MAX;
		break;

	case OID_PNP_QUERY_POWER:
		/* The adapter can go to each power state at each time. */
		Request->DATA.QUERY_INFORMATION.BytesWritten = 0;
		return NDIS_STATUS_SUCCESS;

	default:
		return NDIS_STATUS_NOT_SUPPORTED;
	}

	/* A counter has 64 bits. A caller can ask for the low 32 bits. */
	if (counter) {
		Request->DATA.QUERY_INFORMATION.BytesNeeded = sizeof(value64);
		if (length < sizeof(value32)) {
			Request->DATA.QUERY_INFORMATION.BytesWritten = 0;
			return NDIS_STATUS_BUFFER_TOO_SHORT;
		}
		size = (length >= sizeof(value64)) ? sizeof(value64) :
						     sizeof(value32);
		NdisMoveMemory(buffer, &value64, size);
		Request->DATA.QUERY_INFORMATION.BytesWritten = size;
		return NDIS_STATUS_SUCCESS;
	}

	if (length < size) {
		Request->DATA.QUERY_INFORMATION.BytesNeeded = size;
		Request->DATA.QUERY_INFORMATION.BytesWritten = 0;
		return NDIS_STATUS_BUFFER_TOO_SHORT;
	}

	if (size)
		NdisMoveMemory(buffer, source, size);
	Request->DATA.QUERY_INFORMATION.BytesWritten = size;
	return NDIS_STATUS_SUCCESS;
}

/*
 * Go to a new power state. To leave D0, the driver stops the chip and
 * tells the firmware to drop the link. To come back, it starts the chip
 * as the first time. Upstream: aq_pci_func.c:379 aq_suspend_common and
 * aq_pci_func.c:400 atl_resume_common.
 */
static NDIS_STATUS AqSetPower(PAQ_ADAPTER Adapter,
			      NDIS_DEVICE_POWER_STATE State)
{
	NDIS_STATUS status = NDIS_STATUS_SUCCESS;
	BOOLEAN started = FALSE;

	AqHwLock(Adapter);
	if (State == NdisDeviceStateD0) {
		if (Adapter->PowerState != NdisDeviceStateD0) {
			Adapter->PowerState = NdisDeviceStateD0;
			if (!AqIsRemoved(Adapter)) {
				status = AqNicUp(Adapter);
				started = TRUE;
			}
		}
	} else {
		if (Adapter->PowerState == NdisDeviceStateD0)
			AqNicDown(Adapter, NDIS_STATUS_LOW_POWER_STATE, TRUE);
		Adapter->PowerState = State;
	}
	AqHwUnlock(Adapter);

	/* The service work reports the link when it is up again. */
	if (started)
		AqIndicateLinkState(Adapter);

	return status;
}

static NDIS_STATUS AqOidSet(PAQ_ADAPTER Adapter, PNDIS_OID_REQUEST Request)
{
	PVOID buffer = Request->DATA.SET_INFORMATION.InformationBuffer;
	ULONG length = Request->DATA.SET_INFORMATION.InformationBufferLength;
	PNDIS_INTERRUPT_MODERATION_PARAMETERS moderation;
	NDIS_STATUS status = NDIS_STATUS_SUCCESS;
	ULONG needed = sizeof(ULONG);
	ULONG value;

	switch (Request->DATA.SET_INFORMATION.Oid) {
	case OID_GEN_CURRENT_PACKET_FILTER:
		if (length < needed)
			goto too_short;
		value = *(PULONG)buffer;
		if (value & ~AQ_SUPPORTED_PACKET_FILTERS)
			return NDIS_STATUS_NOT_SUPPORTED;

		AqHwLock(Adapter);
		Adapter->PacketFilter = value;
		AqApplyFilters(Adapter);
		AqHwUnlock(Adapter);
		break;

	case OID_GEN_CURRENT_LOOKAHEAD:
		if (length < needed)
			goto too_short;
		value = *(PULONG)buffer;
		if (value > AqMtu(Adapter))
			return NDIS_STATUS_INVALID_DATA;
		Adapter->Lookahead = value;
		break;

	case OID_802_3_MULTICAST_LIST:
		if (length % ETH_ALEN)
			return NDIS_STATUS_INVALID_LENGTH;
		if (length / ETH_ALEN > AQ_HW_MULTICAST_ADDRESS_MAX)
			return NDIS_STATUS_MULTICAST_FULL;

		AqHwLock(Adapter);
		NdisZeroMemory(Adapter->McList, sizeof(Adapter->McList));
		if (length)
			NdisMoveMemory(Adapter->McList, buffer, length);
		Adapter->McCount = length / ETH_ALEN;
		AqApplyFilters(Adapter);
		AqHwUnlock(Adapter);
		needed = length;
		break;

	case OID_GEN_INTERRUPT_MODERATION:
		needed = NDIS_SIZEOF_INTERRUPT_MODERATION_PARAMETERS_REVISION_1;
		if (length < needed)
			goto too_short;
		moderation = buffer;
		if (moderation->InterruptModeration !=
			    NdisInterruptModerationEnabled &&
		    moderation->InterruptModeration !=
			    NdisInterruptModerationDisabled)
			return NDIS_STATUS_INVALID_DATA;

		AqHwLock(Adapter);
		Adapter->Cfg.itr = (moderation->InterruptModeration ==
				    NdisInterruptModerationEnabled) ?
			AQ_CFG_INTERRUPT_MODERATION_AUTO :
			AQ_CFG_INTERRUPT_MODERATION_OFF;
		if (Adapter->HwUp && !AqIsRemoved(Adapter))
			Adapter->HwOps->hw_interrupt_moderation_set(
				&Adapter->Hw);
		AqHwUnlock(Adapter);
		break;

	case OID_PNP_SET_POWER:
		needed = sizeof(NDIS_DEVICE_POWER_STATE);
		if (length < needed)
			goto too_short;
		status = AqSetPower(Adapter,
				    *(PNDIS_DEVICE_POWER_STATE)buffer);
		break;

	case OID_TCP_OFFLOAD_PARAMETERS:
		status = AqOidOffloadParameters(Adapter, buffer, length,
						&needed);
		if (status == NDIS_STATUS_INVALID_LENGTH)
			goto too_short;
		break;

	case OID_OFFLOAD_ENCAPSULATION:
		status = AqOidOffloadEncapsulation(Adapter, buffer, length,
						   &needed);
		if (status == NDIS_STATUS_INVALID_LENGTH)
			goto too_short;
		break;

	case OID_GEN_RECEIVE_SCALE_PARAMETERS:
		status = AqOidRssParameters(Adapter, buffer, length, &needed);
		if (status == NDIS_STATUS_INVALID_LENGTH)
			goto too_short;
		needed = length;
		break;

	default:
		return NDIS_STATUS_NOT_SUPPORTED;
	}

	if (status == NDIS_STATUS_SUCCESS)
		Request->DATA.SET_INFORMATION.BytesRead = needed;
	return status;

too_short:
	Request->DATA.SET_INFORMATION.BytesNeeded = needed;
	return NDIS_STATUS_INVALID_LENGTH;
}

NDIS_STATUS AqOidRequest(NDIS_HANDLE MiniportAdapterContext,
			 PNDIS_OID_REQUEST OidRequest)
{
	PAQ_ADAPTER adapter = MiniportAdapterContext;

	switch (OidRequest->RequestType) {
	case NdisRequestQueryInformation:
	case NdisRequestQueryStatistics:
		return AqOidQuery(adapter, OidRequest);

	case NdisRequestSetInformation:
		return AqOidSet(adapter, OidRequest);

	default:
		return NDIS_STATUS_NOT_SUPPORTED;
	}
}

/* No request waits in the driver, so there is nothing to cancel. */
VOID AqCancelOidRequest(NDIS_HANDLE MiniportAdapterContext, PVOID RequestId)
{
	UNREFERENCED_PARAMETER(MiniportAdapterContext);
	UNREFERENCED_PARAMETER(RequestId);
}
