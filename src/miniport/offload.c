// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: the settings of the registry, and the checksum and
 * large send offloads as Windows sees them.
 *
 * Upstream gives the same functions to Linux with the feature bits of
 * hw_atl_b0_internal.h (NETIF_F_RXCSUM, NETIF_F_HW_CSUM, NETIF_F_TSO,
 * NETIF_F_TSO6). The send path and the receive path do the work: see
 * send.c and receive.c.
 *
 * What the driver tells Windows that it cannot do:
 *   - a checksum for an IPv4 frame with IP options, or for an IPv6 frame
 *     with extension headers,
 *   - a large send for an IPv6 frame with extension headers (Upstream
 *     sends a large frame only when TCP follows the IPv6 header),
 *   - large send version 1, receive segment coalescing, and all other
 *     offloads of NDIS_OFFLOAD.
 */

#include "miniport.h"

static NDIS_STRING AqKeyJumbo = NDIS_STRING_CONST("*JumboPacket");
static NDIS_STRING AqKeyIp4 = NDIS_STRING_CONST("*IPChecksumOffloadIPv4");
static NDIS_STRING AqKeyTcp4 = NDIS_STRING_CONST("*TCPChecksumOffloadIPv4");
static NDIS_STRING AqKeyUdp4 = NDIS_STRING_CONST("*UDPChecksumOffloadIPv4");
static NDIS_STRING AqKeyTcp6 = NDIS_STRING_CONST("*TCPChecksumOffloadIPv6");
static NDIS_STRING AqKeyUdp6 = NDIS_STRING_CONST("*UDPChecksumOffloadIPv6");
static NDIS_STRING AqKeyLso4 = NDIS_STRING_CONST("*LsoV2IPv4");
static NDIS_STRING AqKeyLso6 = NDIS_STRING_CONST("*LsoV2IPv6");
static NDIS_STRING AqKeyRss = NDIS_STRING_CONST("*RSS");
static NDIS_STRING AqKeyRssQueues = NDIS_STRING_CONST("*NumRSSQueues");
static NDIS_STRING AqKeyFlowControl = NDIS_STRING_CONST("*FlowControl");
static NDIS_STRING AqKeyPtp = NDIS_STRING_CONST("*PtpHardwareTimestamp");

/* The values of a checksum keyword: bit 0 is send, bit 1 is receive. */
#define AQ_KEY_TX 1U
#define AQ_KEY_RX 2U

/* A value that is not in the range gives the default value. */
static ULONG AqReadKeyword(NDIS_HANDLE Config, PNDIS_STRING Name, ULONG Default,
			   ULONG Min, ULONG Max)
{
	PNDIS_CONFIGURATION_PARAMETER parameter = NULL;
	NDIS_STATUS status = NDIS_STATUS_FAILURE;
	ULONG value;

	if (!Config)
		return Default;

	NdisReadConfiguration(&status, &parameter, Config, Name,
			      NdisParameterInteger);
	if (status != NDIS_STATUS_SUCCESS || !parameter ||
	    parameter->ParameterType != NdisParameterInteger)
		return Default;

	value = parameter->ParameterData.IntegerData;
	if (value < Min || value > Max)
		return Default;
	return value;
}

/*
 * Read the keywords of atlantic.inx. The default values are the default
 * values of the INF, so an adapter with no keyword in the registry gets
 * the same settings.
 */
VOID AqReadSettings(PAQ_ADAPTER Adapter)
{
	AQ_OFFLOAD *offload = &Adapter->OffloadDefault;
	NDIS_CONFIGURATION_OBJECT object;
	NDIS_HANDLE config = NULL;
	ULONG value;

	NdisZeroMemory(&object, sizeof(object));
	object.Header.Type = NDIS_OBJECT_TYPE_CONFIGURATION_OBJECT;
	object.Header.Revision = NDIS_CONFIGURATION_OBJECT_REVISION_1;
	object.Header.Size = NDIS_SIZEOF_CONFIGURATION_OBJECT_REVISION_1;
	object.NdisHandle = Adapter->MiniportHandle;
	if (NdisOpenConfigurationEx(&object, &config) != NDIS_STATUS_SUCCESS)
		config = NULL;

	Adapter->MaxFrame = AqReadKeyword(config, &AqKeyJumbo, AQ_FRAME_STANDARD,
					  AQ_FRAME_STANDARD, AQ_FRAME_JUMBO_9K);

	value = AqReadKeyword(config, &AqKeyIp4, 3, 0, 3);
	offload->TxIp4 = (BOOLEAN)((value & AQ_KEY_TX) != 0);
	offload->RxIp4 = (BOOLEAN)((value & AQ_KEY_RX) != 0);
	value = AqReadKeyword(config, &AqKeyTcp4, 3, 0, 3);
	offload->TxTcp4 = (BOOLEAN)((value & AQ_KEY_TX) != 0);
	offload->RxTcp4 = (BOOLEAN)((value & AQ_KEY_RX) != 0);
	value = AqReadKeyword(config, &AqKeyUdp4, 3, 0, 3);
	offload->TxUdp4 = (BOOLEAN)((value & AQ_KEY_TX) != 0);
	offload->RxUdp4 = (BOOLEAN)((value & AQ_KEY_RX) != 0);
	value = AqReadKeyword(config, &AqKeyTcp6, 3, 0, 3);
	offload->TxTcp6 = (BOOLEAN)((value & AQ_KEY_TX) != 0);
	offload->RxTcp6 = (BOOLEAN)((value & AQ_KEY_RX) != 0);
	value = AqReadKeyword(config, &AqKeyUdp6, 3, 0, 3);
	offload->TxUdp6 = (BOOLEAN)((value & AQ_KEY_TX) != 0);
	offload->RxUdp6 = (BOOLEAN)((value & AQ_KEY_RX) != 0);

	offload->Lso4 = (BOOLEAN)AqReadKeyword(config, &AqKeyLso4, 1, 0, 1);
	offload->Lso6 = (BOOLEAN)AqReadKeyword(config, &AqKeyLso6, 1, 0, 1);

	Adapter->RssKeyword = (BOOLEAN)AqReadKeyword(config, &AqKeyRss, 1, 0, 1);
	Adapter->RssQueuesKeyword = AqReadKeyword(config, &AqKeyRssQueues,
						  AQ_MAX_QUEUES, 1,
						  AQ_MAX_QUEUES);

	/*
	 * 0: off, 1: send, 2: receive, 3: the two directions. These are
	 * the values of AQ_NIC_FC_OFF, _TX, _RX and _FULL (link.c has the
	 * check). The default is AQ_CFG_FC_MODE of Upstream. The value 4
	 * of Microsoft, "Auto Negotiation", is not in the INF: with each
	 * value the firmware negotiates the result with the link partner.
	 */
	Adapter->FlowControlKeyword = AqReadKeyword(config, &AqKeyFlowControl,
						    AQ_CFG_FC_MODE,
						    AQ_NIC_FC_OFF,
						    AQ_NIC_FC_FULL);

	/*
	 * Microsoft, "Standardized INF keywords for NDIS packet
	 * timestamping": the default is "off".
	 */
	Adapter->Ptp.Keyword = (BOOLEAN)AqReadKeyword(config, &AqKeyPtp, 0, 0, 1);

	if (config)
		NdisCloseConfiguration(config);

	Adapter->Offload = *offload;
	Adapter->Lookahead = AqMtu(Adapter);
}

static BOOLEAN AqAnyRxChecksum(const AQ_OFFLOAD *State)
{
	return (BOOLEAN)(State->RxIp4 || State->RxTcp4 || State->RxUdp4 ||
			 State->RxTcp6 || State->RxUdp6);
}

/*
 * Give the receive checksum setting to the configuration of the
 * Hardware layer. hw_atl_b0_hw_offload_set switches the send checksum
 * and the large send of the chip on in all cases, and the receive
 * checksum when NETIF_F_RXCSUM is set. HwMutex is held, or the adapter
 * did not start.
 */
VOID AqOffloadToCfg(PAQ_ADAPTER Adapter)
{
	if (AqAnyRxChecksum(&Adapter->Offload))
		Adapter->Cfg.features |= NETIF_F_RXCSUM;
	else
		Adapter->Cfg.features &= ~NETIF_F_RXCSUM;
}

static VOID AqFillOffload(const AQ_OFFLOAD *State, NDIS_OFFLOAD *Offload)
{
	NDIS_TCP_IP_CHECKSUM_OFFLOAD *checksum = &Offload->Checksum;
	NDIS_TCP_LARGE_SEND_OFFLOAD_V2 *lso = &Offload->LsoV2;

	/* 0 is NDIS_OFFLOAD_NOT_SUPPORTED and "no encapsulation". */
	NdisZeroMemory(Offload, sizeof(*Offload));
	Offload->Header.Type = NDIS_OBJECT_TYPE_OFFLOAD;
	Offload->Header.Revision = NDIS_OFFLOAD_REVISION_6;
	Offload->Header.Size = NDIS_SIZEOF_NDIS_OFFLOAD_REVISION_6;

	if (State->TxIp4 || State->TxTcp4 || State->TxUdp4) {
		checksum->IPv4Transmit.Encapsulation =
			NDIS_ENCAPSULATION_IEEE_802_3;
		checksum->IPv4Transmit.TcpOptionsSupported = State->TxTcp4;
		checksum->IPv4Transmit.TcpChecksum = State->TxTcp4;
		checksum->IPv4Transmit.UdpChecksum = State->TxUdp4;
		checksum->IPv4Transmit.IpChecksum = State->TxIp4;
	}
	if (State->RxIp4 || State->RxTcp4 || State->RxUdp4) {
		checksum->IPv4Receive.Encapsulation =
			NDIS_ENCAPSULATION_IEEE_802_3;
		checksum->IPv4Receive.TcpOptionsSupported = State->RxTcp4;
		checksum->IPv4Receive.TcpChecksum = State->RxTcp4;
		checksum->IPv4Receive.UdpChecksum = State->RxUdp4;
		checksum->IPv4Receive.IpChecksum = State->RxIp4;
	}
	if (State->TxTcp6 || State->TxUdp6) {
		checksum->IPv6Transmit.Encapsulation =
			NDIS_ENCAPSULATION_IEEE_802_3;
		checksum->IPv6Transmit.TcpOptionsSupported = State->TxTcp6;
		checksum->IPv6Transmit.TcpChecksum = State->TxTcp6;
		checksum->IPv6Transmit.UdpChecksum = State->TxUdp6;
	}
	if (State->RxTcp6 || State->RxUdp6) {
		checksum->IPv6Receive.Encapsulation =
			NDIS_ENCAPSULATION_IEEE_802_3;
		checksum->IPv6Receive.TcpOptionsSupported = State->RxTcp6;
		checksum->IPv6Receive.TcpChecksum = State->RxTcp6;
		checksum->IPv6Receive.UdpChecksum = State->RxUdp6;
	}

	if (State->Lso4) {
		lso->IPv4.Encapsulation = NDIS_ENCAPSULATION_IEEE_802_3;
		lso->IPv4.MaxOffLoadSize = AQ_LSO_MAX_PAYLOAD;
		lso->IPv4.MinSegmentCount = AQ_LSO_MIN_SEGMENTS;
	}
	if (State->Lso6) {
		lso->IPv6.Encapsulation = NDIS_ENCAPSULATION_IEEE_802_3;
		lso->IPv6.MaxOffLoadSize = AQ_LSO_MAX_PAYLOAD;
		lso->IPv6.MinSegmentCount = AQ_LSO_MIN_SEGMENTS;
		lso->IPv6.TcpOptionsSupported = NDIS_OFFLOAD_SUPPORTED;
	}
}

static VOID AqAllOffloads(AQ_OFFLOAD *State)
{
	State->TxIp4 = TRUE;
	State->TxTcp4 = TRUE;
	State->TxUdp4 = TRUE;
	State->TxTcp6 = TRUE;
	State->TxUdp6 = TRUE;
	State->RxIp4 = TRUE;
	State->RxTcp4 = TRUE;
	State->RxUdp4 = TRUE;
	State->RxTcp6 = TRUE;
	State->RxUdp6 = TRUE;
	State->Lso4 = TRUE;
	State->Lso6 = TRUE;
}

/*
 * Tell NDIS what the hardware can do, and what is on after the start.
 * NDIS answers OID_TCP_OFFLOAD_HARDWARE_CAPABILITIES and
 * OID_TCP_OFFLOAD_CURRENT_CONFIG from these values.
 */
NDIS_STATUS AqSetOffloadAttributes(PAQ_ADAPTER Adapter)
{
	NDIS_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES attributes;
	NDIS_OFFLOAD hardware;
	NDIS_OFFLOAD current;
	AQ_OFFLOAD all;

	AqAllOffloads(&all);
	AqFillOffload(&all, &hardware);
	AqFillOffload(&Adapter->OffloadDefault, &current);

	NdisZeroMemory(&attributes, sizeof(attributes));
	attributes.Header.Type =
		NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES;
	attributes.Header.Revision =
		NDIS_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES_REVISION_1;
	attributes.Header.Size =
		NDIS_SIZEOF_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES_REVISION_1;
	attributes.DefaultOffloadConfiguration = &current;
	attributes.HardwareOffloadCapabilities = &hardware;

	return NdisMSetMiniportAttributes(
		Adapter->MiniportHandle,
		(PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&attributes);
}

/* Tell Windows which offloads are on now. */
static VOID AqOffloadIndicate(PAQ_ADAPTER Adapter)
{
	NDIS_STATUS_INDICATION indication;
	NDIS_OFFLOAD current;

	AqFillOffload(&Adapter->Offload, &current);

	NdisZeroMemory(&indication, sizeof(indication));
	indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
	indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
	indication.Header.Size = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
	indication.SourceHandle = Adapter->MiniportHandle;
	indication.StatusCode = NDIS_STATUS_TASK_OFFLOAD_CURRENT_CONFIG;
	indication.StatusBuffer = &current;
	indication.StatusBufferSize = current.Header.Size;

	NdisMIndicateStatusEx(Adapter->MiniportHandle, &indication);
}

/* The result is FALSE for a value that Microsoft did not define. */
static BOOLEAN AqChecksumParameter(UCHAR Value, BOOLEAN *Tx, BOOLEAN *Rx)
{
	switch (Value) {
	case NDIS_OFFLOAD_PARAMETERS_NO_CHANGE:
		return TRUE;
	case NDIS_OFFLOAD_PARAMETERS_TX_RX_DISABLED:
		*Tx = FALSE;
		*Rx = FALSE;
		return TRUE;
	case NDIS_OFFLOAD_PARAMETERS_TX_ENABLED_RX_DISABLED:
		*Tx = TRUE;
		*Rx = FALSE;
		return TRUE;
	case NDIS_OFFLOAD_PARAMETERS_RX_ENABLED_TX_DISABLED:
		*Tx = FALSE;
		*Rx = TRUE;
		return TRUE;
	case NDIS_OFFLOAD_PARAMETERS_TX_RX_ENABLED:
		*Tx = TRUE;
		*Rx = TRUE;
		return TRUE;
	default:
		return FALSE;
	}
}

static BOOLEAN AqLsoParameter(UCHAR Value, BOOLEAN *On)
{
	switch (Value) {
	case NDIS_OFFLOAD_PARAMETERS_NO_CHANGE:
		return TRUE;
	case NDIS_OFFLOAD_PARAMETERS_LSOV2_DISABLED:
		*On = FALSE;
		return TRUE;
	case NDIS_OFFLOAD_PARAMETERS_LSOV2_ENABLED:
		*On = TRUE;
		return TRUE;
	default:
		return FALSE;
	}
}

/*
 * OID_TCP_OFFLOAD_PARAMETERS. The driver uses the members for the
 * checksums and for large send version 2. A request for an offload that
 * the driver does not have changes nothing, and the indication tells
 * Windows that the offload is not on.
 */
NDIS_STATUS AqOidOffloadParameters(PAQ_ADAPTER Adapter, PVOID Buffer,
				   ULONG Length, PULONG Needed)
{
	const NDIS_OFFLOAD_PARAMETERS *parameters = Buffer;
	AQ_OFFLOAD next;

	*Needed = NDIS_SIZEOF_OFFLOAD_PARAMETERS_REVISION_1;
	if (Length < *Needed)
		return NDIS_STATUS_INVALID_LENGTH;

	AqHwLock(Adapter);
	next = Adapter->Offload;

	if (!AqChecksumParameter(parameters->IPv4Checksum, &next.TxIp4,
				 &next.RxIp4) ||
	    !AqChecksumParameter(parameters->TCPIPv4Checksum, &next.TxTcp4,
				 &next.RxTcp4) ||
	    !AqChecksumParameter(parameters->UDPIPv4Checksum, &next.TxUdp4,
				 &next.RxUdp4) ||
	    !AqChecksumParameter(parameters->TCPIPv6Checksum, &next.TxTcp6,
				 &next.RxTcp6) ||
	    !AqChecksumParameter(parameters->UDPIPv6Checksum, &next.TxUdp6,
				 &next.RxUdp6) ||
	    !AqLsoParameter(parameters->LsoV2IPv4, &next.Lso4) ||
	    !AqLsoParameter(parameters->LsoV2IPv6, &next.Lso6)) {
		AqHwUnlock(Adapter);
		return NDIS_STATUS_INVALID_DATA;
	}

	AqLockAll(Adapter);
	Adapter->Offload = next;
	AqUnlockAll(Adapter);

	AqOffloadToCfg(Adapter);
	if (Adapter->HwUp && !AqIsRemoved(Adapter))
		(void)Adapter->HwOps->hw_set_offload(&Adapter->Hw,
						     &Adapter->Cfg);
	AqHwUnlock(Adapter);

	AqOffloadIndicate(Adapter);
	return NDIS_STATUS_SUCCESS;
}

/*
 * OID_OFFLOAD_ENCAPSULATION: Windows tells the driver that it uses the
 * offloads with Ethernet frames. The driver has no other frame type.
 */
NDIS_STATUS AqOidOffloadEncapsulation(PAQ_ADAPTER Adapter, PVOID Buffer,
				      ULONG Length, PULONG Needed)
{
	const NDIS_OFFLOAD_ENCAPSULATION *encapsulation = Buffer;

	*Needed = NDIS_SIZEOF_OFFLOAD_ENCAPSULATION_REVISION_1;
	if (Length < *Needed)
		return NDIS_STATUS_INVALID_LENGTH;

	if ((encapsulation->IPv4.Enabled == NDIS_OFFLOAD_SET_ON &&
	     encapsulation->IPv4.EncapsulationType !=
		     NDIS_ENCAPSULATION_IEEE_802_3) ||
	    (encapsulation->IPv6.Enabled == NDIS_OFFLOAD_SET_ON &&
	     encapsulation->IPv6.EncapsulationType !=
		     NDIS_ENCAPSULATION_IEEE_802_3))
		return NDIS_STATUS_INVALID_PARAMETER;

	AqLockAll(Adapter);
	if (encapsulation->IPv4.Enabled == NDIS_OFFLOAD_SET_ON)
		Adapter->EncapIp4 = TRUE;
	else if (encapsulation->IPv4.Enabled == NDIS_OFFLOAD_SET_OFF)
		Adapter->EncapIp4 = FALSE;
	if (encapsulation->IPv6.Enabled == NDIS_OFFLOAD_SET_ON)
		Adapter->EncapIp6 = TRUE;
	else if (encapsulation->IPv6.Enabled == NDIS_OFFLOAD_SET_OFF)
		Adapter->EncapIp6 = FALSE;
	AqUnlockAll(Adapter);

	AqOffloadIndicate(Adapter);
	return NDIS_STATUS_SUCCESS;
}
