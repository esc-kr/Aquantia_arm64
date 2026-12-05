// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: PTP, the hardware timestamps of NDIS packet
 * timestamping (NDIS 6.82 and later).
 *
 * Upstream: aq_ptp.c does the same work for Linux. The chip has one
 * send ring and one receive ring for PTP frames, with an interrupt
 * vector of their own:
 *
 *   Receive   A filter of the chip puts the frames for the UDP port
 *             319 (the PTP event messages) into the PTP receive ring.
 *             The chip adds the receive timestamp after each frame of
 *             that ring.
 *   Send      The driver puts each PTP frame into the PTP send ring.
 *             Atlantic 1 gives the send timestamps in a third ring, in
 *             the order of the sends. Atlantic 2 writes the timestamp
 *             into the descriptor of the frame.
 *
 * Windows gets the value of the clock of the chip without a change, and
 * it reads the clock together with its own counter
 * (OID_TIMESTAMP_GET_CROSSTIMESTAMP). So the driver does not set the
 * clock and does not change its speed, as aq_ptp.c does for Linux
 * (aq_ptp_adjfine, aq_ptp_adjtime, aq_ptp_settime). NDIS has no
 * interface for the pins of the chip (aq_ptp_gpio_feature_enable) and
 * none for PTP frames that are not in UDP, so these are not here.
 */

#include "miniport.h"
#include "hw_atl2.h"

/* Upstream: aq_ptp.h:23-25. The rings of the chip for PTP. */
#define AQ_PTP_RING_8TC 8U
#define AQ_PTP_RING_4TC 16U
#define AQ_PTP_RING_HWTS 31U

/* Linux include/linux/ptp_classify.h:43-44: PTP_EV_PORT, PTP_GEN_PORT. */
#define AQ_PTP_EVENT_PORT 319U
#define AQ_PTP_GENERAL_PORT 320U

/* Upstream: aq_ptp.c:31-37. The multicast addresses of PTP. */
#define AQ_PTP_IPV4_PRIMARY 0xE0000181U		/* 224.0.1.129 */
#define AQ_PTP_IPV4_PDELAY 0xE000006BU		/* 224.0.0.107 */
#define AQ_PTP_IPV6_PDELAY_HIGH 0xFF020000U	/* ff02::6b */
#define AQ_PTP_IPV6_PDELAY_LOW 0x0000006BU
#define AQ_PTP_IPV6_PRIMARY_HIGH 0xFF0E0000U	/* ff0e::181 */
#define AQ_PTP_IPV6_PRIMARY_LOW 0x00000181U

#define AQ_ETHERTYPE_IPV4 0x0800U
#define AQ_ETHERTYPE_IPV6 0x86DDU
#define AQ_IPPROTO_UDP 17U

/*
 * The clocks of the two chips count nanoseconds: hw_atl_b0_get_ptp_ts
 * makes the value from seconds and nanoseconds, and
 * hw_atl2_adj_clock_freq sets the step of the Atlantic 2 clock in
 * nanoseconds.
 */
#define AQ_PTP_CLOCK_HZ 1000000000ULL

/* PTP rings of the chip. Upstream: aq_ptp.c:842. */
bool aq_ptp_ring(struct aq_nic_s *aq_nic, struct aq_ring_s *ring)
{
	PAQ_ADAPTER adapter = (PAQ_ADAPTER)aq_nic;

	if (!adapter || !adapter->Ptp.On)
		return false;

	return ring == &adapter->Ptp.TxRing || ring == &adapter->Ptp.Rx.Ring ||
	       ring == &adapter->Ptp.HwtsRing;
}

/*
 * The tests of aq_ptp_init that need no firmware: TRUE when the driver
 * must keep an interrupt message free for PTP. A chip with the quirk
 * AQ_NIC_QUIRK_BAD_PTP gets no PTP: Upstream switches PTP off in the PHY
 * of such a chip (aq_nic.c:455), because it is "known to cause datapath
 * problems" there.
 */
BOOLEAN AqPtpWanted(PAQ_ADAPTER Adapter, const struct aq_hw_caps_s *Caps)
{
	const struct aq_hw_ops *ops = Adapter->HwOps;

	if (!Adapter->Ptp.Keyword ||
	    Adapter->InterruptType != NDIS_CONNECT_MESSAGE_BASED)
		return FALSE;

	if (Caps->quirks & AQ_NIC_QUIRK_BAD_PTP)
		return FALSE;

	return (BOOLEAN)(ops->hw_get_ptp_ts && ops->rx_extract_ts &&
			 ops->hw_filter_l3l4_set);
}

/*
 * Find if the adapter can make timestamps, and if PTP is on. The
 * firmware runs (AqHwPrepare), and HwMutex is held. Upstream:
 * aq_ptp.c:1399 aq_ptp_init.
 */
VOID AqPtpPrepare(PAQ_ADAPTER Adapter)
{
	const struct aq_hw_caps_s *caps = Adapter->Cfg.aq_hw_caps;
	const struct aq_hw_ops *ops = Adapter->HwOps;
	AQ_PTP *ptp = &Adapter->Ptp;
	struct hw_atl_utils_mbox mbox;
	struct hw_atl_ptp_offset *offset = &mbox.info.ptp_offset;

	ptp->Supported = FALSE;
	ptp->On = FALSE;

	if (!ops->hw_get_ptp_ts || !ops->rx_extract_ts ||
	    !ops->hw_filter_l3l4_set || (caps->quirks & AQ_NIC_QUIRK_BAD_PTP))
		return;

	NdisZeroMemory(&mbox, sizeof(mbox));
	if (AqIsAtlantic2(Adapter)) {
		if (!ops->enable_ptp || !ops->hw_ring_tx_ptp_get_ts)
			return;

		offset->ingress_100 = HW_ATL2_PTP_OFFSET_INGRESS_100;
		offset->egress_100 = HW_ATL2_PTP_OFFSET_EGRESS_100;
		offset->ingress_1000 = HW_ATL2_PTP_OFFSET_INGRESS_1000;
		offset->egress_1000 = HW_ATL2_PTP_OFFSET_EGRESS_1000;
		offset->ingress_2500 = HW_ATL2_PTP_OFFSET_INGRESS_2500;
		offset->egress_2500 = HW_ATL2_PTP_OFFSET_EGRESS_2500;
		offset->ingress_5000 = HW_ATL2_PTP_OFFSET_INGRESS_5000;
		offset->egress_5000 = HW_ATL2_PTP_OFFSET_EGRESS_5000;
		offset->ingress_10000 = HW_ATL2_PTP_OFFSET_INGRESS_10000;
		offset->egress_10000 = HW_ATL2_PTP_OFFSET_EGRESS_10000;
	} else {
		if (!Adapter->FwOps->enable_ptp || !ops->hw_ring_hwts_rx_fill ||
		    !ops->hw_ring_hwts_rx_receive || !ops->extract_hwts)
			return;

		/* The firmware tells if the PHY has PTP, and gives the delays. */
		hw_atl_utils_mpi_read_stats(&Adapter->Hw, &mbox);
		if (!(mbox.info.caps_ex & BIT(CAPS_EX_PHY_PTP_EN)))
			return;
	}

	ptp->Offsets = *offset;
	ptp->Supported = TRUE;

	/* "PTP requires at least 1 free irq vector for itself" */
	if (!AqPtpWanted(Adapter, caps) ||
	    Adapter->MessageCount <= Adapter->RxQueues)
		return;

	/* As aq_nic.c:472: the last vector. */
	ptp->Vector = Adapter->MessageCount - AQ_HW_PTP_IRQS;
	ptp->On = TRUE;
}

/* Upstream: aq_ptp.c:1172 aq_ptp_ring_alloc. PASSIVE_LEVEL. */
NDIS_STATUS AqPtpAllocate(PAQ_ADAPTER Adapter)
{
	const struct aq_hw_caps_s *caps = Adapter->Cfg.aq_hw_caps;
	AQ_PTP *ptp = &Adapter->Ptp;
	NDIS_STATUS status;
	ULONG index;
	ULONG chunk;
	ULONG i;

	if (!ptp->On)
		return NDIS_STATUS_SUCCESS;

	/* aq_ptp.h:30 aq_ptp_ring_idx: the first ring of the PTP traffic class. */
	index = (Adapter->Cfg.tc_mode == AQ_TC_MODE_8TCS) ? AQ_PTP_RING_8TC :
							     AQ_PTP_RING_4TC;

	status = AqAllocRing(Adapter, &ptp->TxRing, &ptp->TxDescMemory, index,
			     AQ_PTP_TX_DESC_COUNT, caps->txd_size, 0,
			     ATL_RING_TX);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

	status = AqAllocBuffers(Adapter, ptp->TxChunk, AQ_PTP_TX_CHUNKS);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

	for (chunk = 0; chunk < AQ_PTP_TX_CHUNKS; chunk++) {
		AQ_MEMORY *memory = &ptp->TxChunk[chunk];

		for (i = 0; i < AQ_CHUNK_BUFFERS; i++) {
			ULONG slot = chunk * AQ_CHUNK_BUFFERS + i;
			ULONG offset = i * AQ_BUFFER_SIZE;

			ptp->TxBufferVa[slot] = (PUCHAR)memory->Va + offset;
			ptp->TxBufferPa[slot] = (u64)memory->Pa.QuadPart + offset;
		}
	}

	ptp->Rx.Ptp = TRUE;
	status = AqRxQueueAllocate(Adapter, &ptp->Rx, index, ptp->Vector);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

	if (AqIsAtlantic2(Adapter))
		return NDIS_STATUS_SUCCESS;

	/*
	 * aq_ring.c:207 aq_ring_hwts_rx_alloc: the buffer of all descriptors
	 * is behind the descriptors (hw_atl_b0_hw_ring_hwts_rx_fill), and
	 * the ring has no frame size.
	 */
	status = AqAllocRing(Adapter, &ptp->HwtsRing, &ptp->HwtsMemory,
			     AQ_PTP_RING_HWTS, AQ_RX_DESC_COUNT, caps->rxd_size,
			     AQ_CFG_RXDS_DEF, ATL_RING_RX);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

	ptp->HwtsRing.frame_max = 0U;
	return NDIS_STATUS_SUCCESS;
}

/* Each step tolerates "not made". */
VOID AqPtpFree(PAQ_ADAPTER Adapter)
{
	AQ_PTP *ptp = &Adapter->Ptp;

	AqFreeRing(Adapter, &ptp->HwtsRing, &ptp->HwtsMemory);
	AqRxQueueFree(Adapter, &ptp->Rx);
	AqFreeBuffers(Adapter, ptp->TxChunk, AQ_PTP_TX_CHUNKS);
	AqFreeRing(Adapter, &ptp->TxRing, &ptp->TxDescMemory);
}

/*
 * What the adapter can do (Current is FALSE), or what is on. The flags
 * tell only what the code of Upstream proves:
 *
 *   Receive   The filters take the frames for the UDP port 319, which
 *             are the event messages. Atlantic 1 has a filter for IPv4
 *             only (aq_ptp.c:663).
 *   Send      Atlantic 2 gives a timestamp for each frame of the PTP
 *             ring that asks for one. For Atlantic 1, Upstream says
 *             "PTPv2 IPv4 UDP" (aq_main.c:104).
 */
static VOID AqPtpCapabilities(PAQ_ADAPTER Adapter, BOOLEAN Current,
			      NDIS_TIMESTAMP_CAPABILITIES *Capabilities)
{
	NDIS_TIMESTAMP_CAPABILITY_FLAGS *flags = &Capabilities->TimestampFlags;

	NdisZeroMemory(Capabilities, sizeof(*Capabilities));
	Capabilities->Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
	Capabilities->Header.Revision = NDIS_TIMESTAMP_CAPABILITIES_REVISION_1;
	Capabilities->Header.Size = NDIS_SIZEOF_TIMESTAMP_CAPABILITIES_REVISION_1;
	Capabilities->HardwareClockFrequencyHz = AQ_PTP_CLOCK_HZ;

	if (Current && !Adapter->Ptp.On)
		return;

	Capabilities->CrossTimestamp = TRUE;
	flags->PtpV2OverUdpIPv4EventMsgReceiveHw = TRUE;
	flags->PtpV2OverUdpIPv4EventMsgTransmitHw = TRUE;
	if (AqIsAtlantic2(Adapter)) {
		flags->PtpV2OverUdpIPv6EventMsgReceiveHw = TRUE;
		flags->PtpV2OverUdpIPv6EventMsgTransmitHw = TRUE;
	}
}

/*
 * Tell Windows what the adapter can do and what is on. Microsoft,
 * "Reporting timestamping capabilities and current configuration": the
 * driver does this in MiniportInitializeEx. An adapter that cannot make
 * timestamps reports nothing.
 */
VOID AqPtpIndicate(PAQ_ADAPTER Adapter)
{
	NDIS_TIMESTAMP_CAPABILITIES capabilities;
	NDIS_STATUS_INDICATION indication;

	if (!Adapter->Ptp.Supported)
		return;

	NdisZeroMemory(&indication, sizeof(indication));
	indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
	indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
	indication.Header.Size = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
	indication.SourceHandle = Adapter->MiniportHandle;
	indication.StatusBuffer = &capabilities;
	indication.StatusBufferSize = sizeof(capabilities);

	AqPtpCapabilities(Adapter, FALSE, &capabilities);
	indication.StatusCode = NDIS_STATUS_TIMESTAMP_CAPABILITY;
	NdisMIndicateStatusEx(Adapter->MiniportHandle, &indication);

	AqPtpCapabilities(Adapter, TRUE, &capabilities);
	indication.StatusCode = NDIS_STATUS_TIMESTAMP_CURRENT_CONFIG;
	NdisMIndicateStatusEx(Adapter->MiniportHandle, &indication);
}

static VOID AqPtpRingStart(struct aq_ring_s *Ring)
{
	Ring->hw_head = 0U;
	Ring->sw_head = 0U;
	Ring->sw_tail = 0U;
}

/*
 * Start the clock and prepare the PTP rings. The chip is reset and
 * hw_init is done. HwMutex is held. Upstream: the end of aq_ptp_init
 * ("enable ptp counter") and aq_ptp.c:1056 aq_ptp_ring_init.
 */
int AqPtpInit(PAQ_ADAPTER Adapter)
{
	const struct aq_hw_ops *ops = Adapter->HwOps;
	struct aq_hw_s *hw = &Adapter->Hw;
	AQ_PTP *ptp = &Adapter->Ptp;
	struct aq_ring_param_s *param = &ptp->Rx.RingParam;
	int err;

	if (!ptp->On)
		return 0;

	aq_utils_obj_set(&hw->flags, AQ_HW_PTP_AVAILABLE);
	if (AqIsAtlantic2(Adapter))
		ops->enable_ptp(hw, ATL_TSG_CLOCK_SEL_0, 1);
	else
		Adapter->FwOps->enable_ptp(hw, 1);

	AqPtpRingStart(&ptp->TxRing);
	err = ops->hw_ring_tx_init(hw, &ptp->TxRing, param);
	if (err < 0)
		return err;

	AqRxRingReset(&ptp->Rx);
	err = ops->hw_ring_rx_init(hw, &ptp->Rx.Ring, param);
	if (err < 0)
		return err;

	NdisAcquireSpinLock(&ptp->Rx.Lock);
	err = AqRxFill(&ptp->Rx);
	NdisReleaseSpinLock(&ptp->Rx.Lock);
	if (err < 0)
		return err;

	if (AqIsAtlantic2(Adapter))
		return 0;

	AqPtpRingStart(&ptp->HwtsRing);
	err = ops->hw_ring_rx_init(hw, &ptp->HwtsRing, param);
	if (err < 0)
		return err;

	return ops->hw_ring_hwts_rx_fill(hw, &ptp->HwtsRing);
}

/* Upstream: aq_ptp.c:1115 aq_ptp_ring_start. HwMutex is held. */
int AqPtpStart(PAQ_ADAPTER Adapter)
{
	const struct aq_hw_ops *ops = Adapter->HwOps;
	struct aq_hw_s *hw = &Adapter->Hw;
	AQ_PTP *ptp = &Adapter->Ptp;
	int err;

	if (!ptp->On)
		return 0;

	err = ops->hw_ring_tx_start(hw, &ptp->TxRing);
	if (err < 0)
		return err;

	err = ops->hw_ring_rx_start(hw, &ptp->Rx.Ring);
	if (err < 0)
		return err;

	if (!AqIsAtlantic2(Adapter))
		err = ops->hw_ring_rx_start(hw, &ptp->HwtsRing);

	return err;
}

/*
 * Upstream: aq_ptp.c:1144 aq_ptp_ring_stop. Only register writes: the
 * shutdown function calls this at a high IRQL.
 */
VOID AqPtpStop(PAQ_ADAPTER Adapter)
{
	const struct aq_hw_ops *ops = Adapter->HwOps;
	struct aq_hw_s *hw = &Adapter->Hw;
	AQ_PTP *ptp = &Adapter->Ptp;

	if (!ptp->On)
		return;

	(void)ops->hw_ring_tx_stop(hw, &ptp->TxRing);
	(void)ops->hw_ring_rx_stop(hw, &ptp->Rx.Ring);
	if (!AqIsAtlantic2(Adapter))
		(void)ops->hw_ring_rx_stop(hw, &ptp->HwtsRing);
}

/*
 * The chip is stopped (HwUp is FALSE): give the frames that wait back
 * to Windows, set the rings to their start, and stop the clock.
 * HwMutex is held. Upstream: aq_ptp.c:1540 aq_ptp_free. The next
 * hw_reset clears the filters of the chip.
 */
VOID AqPtpDown(PAQ_ADAPTER Adapter, BOOLEAN WasUp)
{
	struct aq_hw_s *hw = &Adapter->Hw;
	AQ_PTP *ptp = &Adapter->Ptp;
	ULONG i;

	if (!ptp->On)
		return;

	AqPtpTxFlush(Adapter, TRUE);
	AqRxRingReset(&ptp->Rx);

	/* No link: no delay values, as aq_ptp_tm_offset_set gives them. */
	NdisAcquireSpinLock(&ptp->Rx.Lock);
	ptp->OffsetIngress = 0;
	NdisReleaseSpinLock(&ptp->Rx.Lock);

	for (i = 0; i < AQ_PTP_FILTERS; i++)
		ptp->UdpFilter[i].cmd = 0U;

	if (WasUp && !AqIsRemoved(Adapter)) {
		if (AqIsAtlantic2(Adapter))
			Adapter->HwOps->enable_ptp(hw, ATL_TSG_CLOCK_SEL_0, 0);
		else
			Adapter->FwOps->enable_ptp(hw, 0);
	}
	aq_utils_obj_clear(&hw->flags, AQ_HW_PTP_AVAILABLE);
}

/*
 * The values of one filter for the PTP event messages in UDP, as
 * aq_filters.c:483 aq_set_data_fl3l4 makes them for the flow that
 * aq_ptp.c:589 aq_ptp_fill_udpv4_mc or aq_ptp.c:601 aq_ptp_fill_udpv6_mc
 * describes. Address is NULL for "each address".
 */
static VOID AqPtpFilterData(struct aq_rx_filter_l3l4 *Data, u8 Location,
			    ULONG Ring, BOOLEAN Ipv6, const u32 *Address)
{
	ULONG words = Ipv6 ? HW_ATL_RX_CNT_REG_ADDR_IPV6 : 1U;
	ULONG i;

	NdisZeroMemory(Data, sizeof(*Data));
	Data->is_ipv6 = Ipv6 ? 1U : 0U;
	Data->location = Location;
	Data->cmd = (u32)HW_ATL_RX_ENABLE_FLTR_L3L4 | (u32)HW_ATL_RX_UDP |
		    (u32)HW_ATL_RX_ENABLE_CMP_PROT_L4;
	if (Ipv6)
		Data->cmd |= (u32)HW_ATL_RX_ENABLE_L3_IPV6;

	for (i = 0; Address && i < words; i++) {
		Data->ip_dst[i] = Address[i];
		if (Address[i])
			Data->cmd |= (u32)HW_ATL_RX_ENABLE_CMP_DEST_ADDR_L3;
	}

	Data->p_dst = (u16)AQ_PTP_EVENT_PORT;
	Data->cmd |= (u32)HW_ATL_RX_ENABLE_CMP_DEST_PORT_L4;

	Data->cmd |= (u32)HW_ATL_RX_HOST << HW_ATL_RX_ACTION_FL3F4_SHIFT;
	Data->cmd |= (u32)Ring << HW_ATL_RX_QUEUE_FL3L4_SHIFT;
	Data->cmd |= (u32)HW_ATL_RX_ENABLE_QUEUE_L3L4;
}

/*
 * Set or clear the filters that put the PTP event messages into the PTP
 * receive ring. The chip is up, and HwMutex is held. Upstream:
 * aq_ptp.c:634 aq_ptp_dpath_enable with AQ_HW_PTP_L4_ENABLE, which is
 * the value for the Linux filter HWTSTAMP_FILTER_PTP_V2_L4_EVENT. A
 * failure of a chip function stops the work, and it has no other
 * effect: in Upstream it makes only a message (aq_ptp.c:1390).
 */
VOID AqPtpFilters(PAQ_ADAPTER Adapter, BOOLEAN Enable)
{
	static const u32 ipv4Primary[] = { AQ_PTP_IPV4_PRIMARY };
	static const u32 ipv4Pdelay[] = { AQ_PTP_IPV4_PDELAY };
	static const u32 ipv6Pdelay[] = { AQ_PTP_IPV6_PDELAY_HIGH, 0U, 0U,
					  AQ_PTP_IPV6_PDELAY_LOW };
	static const u32 ipv6Primary[] = { AQ_PTP_IPV6_PRIMARY_HIGH, 0U, 0U,
					   AQ_PTP_IPV6_PRIMARY_LOW };
	const struct aq_hw_ops *ops = Adapter->HwOps;
	struct aq_hw_s *hw = &Adapter->Hw;
	AQ_PTP *ptp = &Adapter->Ptp;
	struct aq_rx_filter_l3l4 *filter = ptp->UdpFilter;
	ULONG ring = ptp->Rx.Ring.idx;
	ULONG count = 0;
	ULONG i;

	if (!ptp->On || !Adapter->HwUp || AqIsRemoved(Adapter))
		return;

	/*
	 * "Clear all existing L4 filters before applying new config". The
	 * places are those of aq_nic.c:1553 aq_nic_reserve_filter: the last
	 * four of the eight places.
	 */
	for (i = 0; i < AQ_PTP_FILTERS; i++) {
		filter[i].location = (u8)(AQ_RX_LAST_LOC_FL3L4 -
					  AQ_RX_FIRST_LOC_FL3L4 - i);
		filter[i].cmd &= ~(u32)HW_ATL_RX_ENABLE_FLTR_L3L4;
		(void)ops->hw_filter_l3l4_set(hw, &filter[i]);
	}

	if (!Enable)
		return;

	if (AqIsAtlantic2(Adapter)) {
		AqPtpFilterData(&filter[0], filter[0].location, ring, FALSE,
				ipv4Primary);
		AqPtpFilterData(&filter[1], filter[1].location, ring, TRUE,
				ipv6Pdelay);
		AqPtpFilterData(&filter[2], filter[2].location, ring, TRUE,
				ipv6Primary);
		AqPtpFilterData(&filter[3], filter[3].location, ring, FALSE,
				ipv4Pdelay);
		count = 4;
	} else {
		AqPtpFilterData(&filter[0], filter[0].location, ring, FALSE,
				NULL);
		count = 1;
	}

	for (i = 0; i < count; i++) {
		if (ops->hw_filter_l3l4_set(hw, &filter[i]))
			break;
	}
}

/*
 * The speed of the link changed. HwMutex is held. Upstream:
 * aq_nic.c:182. Atlantic 1 gets its filter at the start of the chip and
 * keeps it. Upstream also sets the clock of Atlantic 1 to the time of
 * Linux here; Windows gets the clock value without a change.
 */
VOID AqPtpLinkChange(PAQ_ADAPTER Adapter, ULONG Mbps, BOOLEAN FullDuplex)
{
	AQ_PTP *ptp = &Adapter->Ptp;
	const struct hw_atl_ptp_offset *offset = &ptp->Offsets;
	LONG egress = 0;
	LONG ingress = 0;

	if (!ptp->On)
		return;

	/*
	 * "AQC113 TSG requires >= 100 Mbps full-duplex" (aq_nic.c:183):
	 * aq_ptp.c:1370 aq_ptp_clock_init takes the filters away for a
	 * different link.
	 */
	if (AqIsAtlantic2(Adapter))
		AqPtpFilters(Adapter, (BOOLEAN)(Mbps >= 100U && FullDuplex));

	/* aq_ptp.c:112 aq_ptp_tm_offset_set */
	switch (Mbps) {
	case 100U:
		egress = offset->egress_100;
		ingress = offset->ingress_100;
		break;
	case 1000U:
		egress = offset->egress_1000;
		ingress = offset->ingress_1000;
		break;
	case 2500U:
		egress = offset->egress_2500;
		ingress = offset->ingress_2500;
		break;
	case 5000U:
		egress = offset->egress_5000;
		ingress = offset->ingress_5000;
		break;
	case 10000U:
		egress = offset->egress_10000;
		ingress = offset->ingress_10000;
		break;
	default:
		break;
	}

	NdisAcquireSpinLock(&Adapter->TxLock);
	ptp->OffsetEgress = egress;
	NdisReleaseSpinLock(&Adapter->TxLock);

	NdisAcquireSpinLock(&ptp->Rx.Lock);
	ptp->OffsetIngress = ingress;
	NdisReleaseSpinLock(&ptp->Rx.Lock);
}

/*
 * TRUE for a frame that Upstream sends through the PTP ring (the three
 * tests at aq_main.c:110, :117 and :123): UDP to the port 319 or 320 on
 * IPv4 or on IPv6 with no extension header, or the frame type of PTP.
 * One difference: a later fragment of an IPv4 datagram has no UDP
 * header, so it is not a PTP frame here.
 */
BOOLEAN AqPtpIsPtpFrame(PNET_BUFFER Nb)
{
	UCHAR storage[AQ_ETH_HEADER + 60U + 4U];
	ULONG length = NET_BUFFER_DATA_LENGTH(Nb);
	ULONG have = min_t(ULONG, length, sizeof(storage));
	const UCHAR *frame;
	ULONG type;
	ULONG udp;
	ULONG port;

	if (length < AQ_ETH_HEADER)
		return FALSE;

	frame = NdisGetDataBuffer(Nb, have, storage, 1, 0);
	if (!frame)
		return FALSE;

	type = ((ULONG)frame[12] << 8) | frame[13];
	if (type == ETH_P_1588)
		return TRUE;

	if (type == AQ_ETHERTYPE_IPV4) {
		const UCHAR *ip = frame + AQ_ETH_HEADER;
		ULONG header;

		if (have < AQ_ETH_HEADER + 20U)
			return FALSE;

		header = (ip[0] & 0x0FU) * 4U;
		if ((ip[0] >> 4) != 4U || header < 20U ||
		    ip[9] != AQ_IPPROTO_UDP || (ip[6] & 0x1FU) || ip[7])
			return FALSE;
		udp = AQ_ETH_HEADER + header;
	} else if (type == AQ_ETHERTYPE_IPV6) {
		const UCHAR *ip = frame + AQ_ETH_HEADER;

		if (have < AQ_ETH_HEADER + 40U || (ip[0] >> 4) != 6U ||
		    ip[6] != AQ_IPPROTO_UDP)
			return FALSE;
		udp = AQ_ETH_HEADER + 40U;
	} else {
		return FALSE;
	}

	if (have < udp + 4U)
		return FALSE;

	port = ((ULONG)frame[udp + 2U] << 8) | frame[udp + 3U];
	return (BOOLEAN)(port == AQ_PTP_EVENT_PORT ||
			 port == AQ_PTP_GENERAL_PORT);
}

/* 0 is "no timestamp" (Microsoft, "Attaching timestamps to packets"). */
VOID AqPtpStamp(PNET_BUFFER_LIST Nbl, ULONG64 Timestamp)
{
	NET_BUFFER_LIST_TIMESTAMP stamp;

	stamp.Timestamp = Timestamp;
	NdisSetNblTimestampInfo(Nbl, &stamp);
}

/* TRUE when the oldest frame waited for the full time. TxLock is held. */
static BOOLEAN AqPtpWaitOld(const AQ_PTP *Ptp)
{
	if (!Ptp->WaitCount)
		return TRUE;

	return (BOOLEAN)(Ptp->Tick - Ptp->Wait[Ptp->WaitHead].Tick >=
			 AQ_PTP_WAIT_PERIODS);
}

/*
 * The wait of a list is over. A list that is also in the send queue
 * goes back to Windows from there (send.c). TxLock is held.
 */
static VOID AqPtpWaitDone(AQ_PTP_WAIT *Wait, AQ_NBL_LIST *Done)
{
	if (!Wait->Nbl)
		return;

	if (AqTxRelease(Wait->Nbl, AQ_TX_HOLD_STAMP))
		AqListAppend(Done, Wait->Nbl);
	Wait->Nbl = NULL;
}

/*
 * The oldest frame that waits is done. With Valid, Timestamp is its
 * send timestamp from the chip. TxLock is held. Upstream: aq_ptp.c:567
 * aq_ptp_tx_hwtstamp.
 */
static VOID AqPtpWaitPop(PAQ_ADAPTER Adapter, u64 Timestamp, BOOLEAN Valid,
			 AQ_NBL_LIST *Done)
{
	AQ_PTP *ptp = &Adapter->Ptp;
	AQ_PTP_WAIT *wait;

	/* "have timestamp but tx_queues empty" */
	if (!ptp->WaitCount)
		return;

	wait = &ptp->Wait[ptp->WaitHead];
	ptp->WaitHead = (ptp->WaitHead + 1U) % AQ_PTP_WAIT_COUNT;
	ptp->WaitCount--;

	if (!wait->Nbl)
		return;

	if (Valid)
		AqPtpStamp(wait->Nbl,
			   Timestamp + (ULONG64)(LONG64)ptp->OffsetEgress);
	AqPtpWaitDone(wait, Done);
}

/*
 * Take back the descriptors of the PTP send ring that the chip is done
 * with, and take the send timestamps. A list that has its timestamp
 * goes to Done. TxLock is held. Upstream: the send part of aq_ptp.c:867
 * aq_ptp_poll.
 */
static VOID AqPtpTxReclaim(PAQ_ADAPTER Adapter, AQ_NBL_LIST *Done)
{
	const struct aq_hw_ops *ops = Adapter->HwOps;
	struct aq_hw_s *hw = &Adapter->Hw;
	AQ_PTP *ptp = &Adapter->Ptp;
	struct aq_ring_s *ring = &ptp->TxRing;
	struct aq_ring_s *hwts = &ptp->HwtsRing;

	if (ops->hw_ring_tx_head_update(hw, ring) < 0)
		return;

	if (!AqIsAtlantic2(Adapter)) {
		ring->sw_head = ring->hw_head;

		/*
		 * "Processing HW_TIMESTAMP RX traffic", with aq_ring.c:905
		 * aq_ring_hwts_rx_clean: one timestamp for each frame, in
		 * the order of the sends.
		 */
		if (ops->hw_ring_hwts_rx_receive(hw, hwts) < 0 ||
		    hwts->sw_head == hwts->hw_head)
			return;

		while (hwts->sw_head != hwts->hw_head) {
			u64 ns = 0;

			(void)ops->extract_hwts(hw,
						hwts->dx_ring +
						hwts->sw_head * hwts->dx_size,
						hwts->dx_size, &ns);
			AqPtpWaitPop(Adapter, ns, TRUE, Done);
			hwts->sw_head = aq_ring_next_dx(hwts, hwts->sw_head);
		}
		(void)ops->hw_ring_hwts_rx_fill(hw, hwts);
		return;
	}

	/*
	 * aq_ring.c:285 aq_ring_tx_clean: the chip wrote the timestamp into
	 * the last descriptor of the frame. A descriptor with no timestamp
	 * stays until the frame waited for the full time.
	 */
	while (ring->sw_head != ring->hw_head) {
		struct aq_ring_buff_s *buff = &ring->buff_ring[ring->sw_head];

		if (buff->is_eop) {
			u64 ts = 0;

			if (buff->request_ts) {
				ts = ops->hw_ring_tx_ptp_get_ts(ring);
				if (!ts && !AqPtpWaitOld(ptp))
					break;
			}
			AqPtpWaitPop(Adapter, ts, (BOOLEAN)(ts != 0), Done);
		}

		buff->flags = 0U;
		ring->sw_head = aq_ring_next_dx(ring, ring->sw_head);
	}
}

/*
 * Put one PTP frame into the PTP send ring. With Nbl, the list waits
 * for the send timestamp of the frame (AQ_TX_HOLD_STAMP). TxLock is
 * held. Upstream: aq_ptp.c:959 aq_ptp_xmit, which also does not make a
 * frame wait for space in the ring: "Drop packet because it doesn't
 * make sence to delay it". One difference: with AQ_PTP_WAIT_COUNT
 * frames that wait for a timestamp, the driver drops the frame;
 * Upstream gives such a frame back to Linux for a later send
 * (NETDEV_TX_BUSY, aq_ptp.c:987).
 */
NDIS_STATUS AqPtpTxSend(PAQ_ADAPTER Adapter, PNET_BUFFER_LIST Nbl,
			PNET_BUFFER Nb, const AQ_TX_INFO *Info,
			AQ_NBL_LIST *Done)
{
	AQ_PTP *ptp = &Adapter->Ptp;
	struct aq_ring_s *ring = &ptp->TxRing;
	ULONG length = NET_BUFFER_DATA_LENGTH(Nb);
	ULONG need = (length + AQ_BUFFER_SIZE - 1U) / AQ_BUFFER_SIZE;
	AQ_TX_TARGET target;
	AQ_PTP_WAIT *wait;
	NDIS_STATUS status;

	if (aq_ring_avail_dx(ring) < need ||
	    ptp->WaitCount == AQ_PTP_WAIT_COUNT) {
		AqPtpTxReclaim(Adapter, Done);
		if (aq_ring_avail_dx(ring) < need ||
		    ptp->WaitCount == AQ_PTP_WAIT_COUNT)
			return NDIS_STATUS_RESOURCES;
	}

	target.Ring = ring;
	target.BufferVa = ptp->TxBufferVa;
	target.BufferPa = ptp->TxBufferPa;
	target.Ptp = TRUE;

	status = AqTxFrame(Adapter, &target, Nb, Info);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

	wait = &ptp->Wait[(ptp->WaitHead + ptp->WaitCount) % AQ_PTP_WAIT_COUNT];
	wait->Nbl = Nbl;
	wait->Tick = ptp->Tick;
	ptp->WaitCount++;
	if (Nbl)
		AQ_TX_HOLD(Nbl) |= AQ_TX_HOLD_STAMP;
	return NDIS_STATUS_SUCCESS;
}

/* The interrupt of the PTP vector: the chip sent PTP frames. */
VOID AqPtpTxService(PAQ_ADAPTER Adapter)
{
	BOOLEAN dispatch = AqAtDispatch();
	AQ_NBL_LIST done = { 0 };

	AqLock(&Adapter->TxLock, dispatch);
	if (Adapter->HwUp)
		AqPtpTxReclaim(Adapter, &done);
	AqUnlock(&Adapter->TxLock, dispatch);

	AqTxComplete(Adapter, &done, dispatch);
}

/*
 * The service work calls this function one time in each period. A list
 * that waited for AQ_PTP_WAIT_PERIODS periods goes back to Windows with
 * no timestamp.
 *
 * Atlantic 1: the timestamps come in the order of the sends, so a
 * timestamp that does not come puts all later ones at the wrong frame.
 * As aq_ptp.c:262 aq_ptp_tx_timeout_check ("PTP Timeout. Clearing Tx
 * Timestamp SKBs"), the driver then starts again with no frame.
 *
 * Atlantic 2: the timestamp is in the descriptor of the frame, so the
 * place of the frame stays until the chip is done with the descriptor.
 */
VOID AqPtpTxWatch(PAQ_ADAPTER Adapter)
{
	AQ_PTP *ptp = &Adapter->Ptp;
	AQ_NBL_LIST done = { 0 };
	ULONG i;

	if (!ptp->On)
		return;

	NdisAcquireSpinLock(&Adapter->TxLock);

	ptp->Tick++;
	if (Adapter->HwUp)
		AqPtpTxReclaim(Adapter, &done);

	if (ptp->WaitCount && AqPtpWaitOld(ptp)) {
		if (!AqIsAtlantic2(Adapter)) {
			while (ptp->WaitCount)
				AqPtpWaitPop(Adapter, 0, FALSE, &done);
		} else {
			for (i = 0; i < ptp->WaitCount; i++) {
				AQ_PTP_WAIT *wait = &ptp->Wait[
					(ptp->WaitHead + i) % AQ_PTP_WAIT_COUNT];

				if (ptp->Tick - wait->Tick < AQ_PTP_WAIT_PERIODS)
					break;
				AqPtpWaitDone(wait, &done);
			}
		}
	}

	NdisReleaseSpinLock(&Adapter->TxLock);

	AqTxComplete(Adapter, &done, FALSE);
}

/*
 * Give each list that waits for a timestamp back to Windows, with no
 * timestamp. With Reset, the chip is stopped, and the PTP send rings go
 * to their start. With no Reset (a pause), the places of the frames
 * stay, because their timestamps can come later.
 */
VOID AqPtpTxFlush(PAQ_ADAPTER Adapter, BOOLEAN Reset)
{
	BOOLEAN dispatch = AqAtDispatch();
	AQ_PTP *ptp = &Adapter->Ptp;
	AQ_NBL_LIST done = { 0 };
	ULONG i;

	if (!ptp->On)
		return;

	AqLock(&Adapter->TxLock, dispatch);

	for (i = 0; i < ptp->WaitCount; i++) {
		AQ_PTP_WAIT *wait =
			&ptp->Wait[(ptp->WaitHead + i) % AQ_PTP_WAIT_COUNT];

		AqPtpWaitDone(wait, &done);
	}

	if (Reset) {
		ptp->WaitHead = 0;
		ptp->WaitCount = 0;
		ptp->OffsetEgress = 0;
		AqPtpRingStart(&ptp->TxRing);
		AqPtpRingStart(&ptp->HwtsRing);
	}

	AqUnlock(&Adapter->TxLock, dispatch);

	AqTxComplete(Adapter, &done, dispatch);
}

/*
 * The timestamp that the chip put after a frame of the PTP receive
 * ring. The result is the number of bytes to cut from the end of the
 * frame. The lock of the PTP receive queue is held. Upstream:
 * aq_ptp.c:853 aq_ptp_extract_ts.
 */
ULONG AqPtpRxTimestamp(PAQ_ADAPTER Adapter, PUCHAR Frame, ULONG Length,
		       PULONG64 Timestamp)
{
	u64 ts = 0;
	u16 cut;

	cut = Adapter->HwOps->rx_extract_ts(&Adapter->Hw, Frame, Length, &ts);
	if (cut > 0)
		*Timestamp = ts - (ULONG64)(LONG64)Adapter->Ptp.OffsetIngress;

	return cut;
}

/*
 * OID_TIMESTAMP_GET_CROSSTIMESTAMP: the counter of Windows, the clock
 * of the chip, and the counter again, read as near to each other as
 * possible. The lock makes the IRQL DISPATCH_LEVEL, so no other thread
 * runs between the reads, and it keeps the two-step clock read of
 * Atlantic 1 (hw_atl_b0_get_ptp_ts) for one caller.
 */
NDIS_STATUS AqOidCrossTimestamp(PAQ_ADAPTER Adapter, PVOID Buffer,
				ULONG Length, PULONG Needed)
{
	NDIS_HARDWARE_CROSSTIMESTAMP *cross = Buffer;
	BOOLEAN dispatch = AqAtDispatch();
	AQ_PTP *ptp = &Adapter->Ptp;
	LARGE_INTEGER before;
	LARGE_INTEGER after;
	BOOLEAN up;
	u64 clock = 0;

	if (!ptp->On)
		return NDIS_STATUS_NOT_SUPPORTED;

	*Needed = NDIS_SIZEOF_HARDWARE_CROSSTIMESTAMP_REVISION_1;
	if (Length < NDIS_SIZEOF_HARDWARE_CROSSTIMESTAMP_REVISION_1)
		return NDIS_STATUS_INVALID_LENGTH;

	before.QuadPart = 0;
	after.QuadPart = 0;

	AqLock(&ptp->Rx.Lock, dispatch);
	up = (BOOLEAN)(Adapter->HwUp && !AqIsRemoved(Adapter));
	if (up) {
		before = KeQueryPerformanceCounter(NULL);
		Adapter->HwOps->hw_get_ptp_ts(&Adapter->Hw, &clock);
		after = KeQueryPerformanceCounter(NULL);
	}
	AqUnlock(&ptp->Rx.Lock, dispatch);

	/* Microsoft: no one of the three values can be zero. */
	if (!up || !clock || !before.QuadPart || !after.QuadPart)
		return NDIS_STATUS_FAILURE;

	/* The Flags member is reserved: the driver does not change it. */
	cross->Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
	cross->Header.Revision = NDIS_HARDWARE_CROSSTIMESTAMP_REVISION_1;
	cross->Header.Size = NDIS_SIZEOF_HARDWARE_CROSSTIMESTAMP_REVISION_1;
	cross->SystemTimestamp1 = (ULONG64)before.QuadPart;
	cross->HardwareClockTimestamp = clock;
	cross->SystemTimestamp2 = (ULONG64)after.QuadPart;
	return NDIS_STATUS_SUCCESS;
}
