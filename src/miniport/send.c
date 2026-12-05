// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: the send path.
 *
 * Each frame is copied to the buffers that belong to its descriptors, so
 * the driver gives a NET_BUFFER_LIST back to Windows when the last frame
 * of the list is in the ring. The one exception is a list with a PTP
 * frame as its first frame, which also waits for the send timestamp of
 * that frame (ptp.c, AQ_TX_HOLD in miniport.h). Frames wait in a queue
 * while the ring is full. A frame that is longer than
 * one buffer uses more than one descriptor, and a large send frame has
 * a context descriptor before its data.
 *
 * Upstream: aq_nic.c:703 aq_nic_map_skb, aq_nic.c:907 aq_nic_xmit and
 * aq_ring.c:285 aq_ring_tx_clean do the same work for Linux, with mapped
 * buffers in place of the copy.
 */

#include "miniport.h"

/* The next frame of a queued NET_BUFFER_LIST that is not in the ring. */
#define AQ_TX_NEXT_NB(Nbl) (NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[0])

#define AQ_ETHERTYPE_IPV4 0x0800U
#define AQ_ETHERTYPE_IPV6 0x86DDU
#define AQ_IPPROTO_TCP 6U

/*
 * Microsoft, "Offloading the segmentation of large TCP packets": when a
 * send of a large send (version 2) frame is complete, the Reserved member
 * is 0 and the Type member is the version 2 type.
 */
static VOID AqTxLsoComplete(PNET_BUFFER_LIST Nbl)
{
	NDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO lso;

	lso.Value = NET_BUFFER_LIST_INFO(Nbl, TcpLargeSendNetBufferListInfo);
	if (!lso.Value ||
	    lso.Transmit.Type != NDIS_TCP_LARGE_SEND_OFFLOAD_V2_TYPE)
		return;

	lso.LsoV2TransmitComplete.Reserved = 0;
	lso.LsoV2TransmitComplete.Type = NDIS_TCP_LARGE_SEND_OFFLOAD_V2_TYPE;
	NET_BUFFER_LIST_INFO(Nbl, TcpLargeSendNetBufferListInfo) = lso.Value;
}

/* Give the lists back to Windows. No lock is held. */
VOID AqTxComplete(PAQ_ADAPTER Adapter, AQ_NBL_LIST *List, BOOLEAN AtDispatch)
{
	PNET_BUFFER_LIST nbl;

	if (!List->Head)
		return;

	for (nbl = List->Head; nbl; nbl = NET_BUFFER_LIST_NEXT_NBL(nbl))
		AqTxLsoComplete(nbl);

	NdisMSendNetBufferListsComplete(
		Adapter->MiniportHandle, List->Head,
		AtDispatch ? NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0);
	AqBusyRelease(Adapter, List->Count);
}

/* Take back the descriptors that the chip is done with. TxLock is held. */
static VOID AqTxReclaim(PAQ_ADAPTER Adapter)
{
	struct aq_ring_s *ring = &Adapter->TxRing;

	if (Adapter->HwOps->hw_ring_tx_head_update(&Adapter->Hw, ring) >= 0)
		ring->sw_head = ring->hw_head;
}

/* Read what Windows asks for the frames of the list. */
static VOID AqTxGetInfo(PAQ_ADAPTER Adapter, PNET_BUFFER_LIST Nbl,
			AQ_TX_INFO *Info)
{
	NDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO lso;
	NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO csum;

	NdisZeroMemory(Info, sizeof(*Info));
	Info->Status = NDIS_STATUS_SUCCESS;

	lso.Value = NET_BUFFER_LIST_INFO(Nbl, TcpLargeSendNetBufferListInfo);
	if (lso.Value) {
		/* The driver offers only version 2 of large send. */
		if (lso.Transmit.Type != NDIS_TCP_LARGE_SEND_OFFLOAD_V2_TYPE) {
			Info->Status = NDIS_STATUS_NOT_SUPPORTED;
			return;
		}

		Info->Lso = TRUE;
		Info->Ipv6 = (BOOLEAN)(lso.LsoV2Transmit.IPVersion ==
				       NDIS_TCP_LARGE_SEND_OFFLOAD_IPv6);
		Info->Mss = lso.LsoV2Transmit.MSS;
		Info->TcpOffset = lso.LsoV2Transmit.TcpHeaderOffset;

		/*
		 * Microsoft, the same page: after large send was switched
		 * off, the driver drops each frame that asks for it.
		 */
		if (!(Info->Ipv6 ? Adapter->Offload.Lso6 : Adapter->Offload.Lso4))
			Info->Status = NDIS_STATUS_NOT_SUPPORTED;
		return;
	}

	csum.Value = NET_BUFFER_LIST_INFO(Nbl, TcpIpChecksumNetBufferListInfo);
	if (csum.Transmit.IsIPv4) {
		Info->TcpCso = (BOOLEAN)csum.Transmit.TcpChecksum;
		Info->UdpCso = (BOOLEAN)csum.Transmit.UdpChecksum;
		/*
		 * Upstream asks the chip for the IP header checksum of each
		 * IPv4 frame for which it asks for the TCP or UDP checksum
		 * (aq_nic_map_skb, is_ip_cso).
		 */
		Info->IpCso = (BOOLEAN)(csum.Transmit.IpHeaderChecksum ||
					Info->TcpCso || Info->UdpCso);
	} else if (csum.Transmit.IsIPv6) {
		Info->TcpCso = (BOOLEAN)csum.Transmit.TcpChecksum;
		Info->UdpCso = (BOOLEAN)csum.Transmit.UdpChecksum;
	}
}

/* The descriptors that a frame of Length bytes uses. */
static ULONG AqTxNeed(ULONG Length, const AQ_TX_INFO *Info)
{
	return (Length + AQ_BUFFER_SIZE - 1U) / AQ_BUFFER_SIZE +
	       (Info->Lso ? 1U : 0U);
}

/*
 * Copy the frame to the buffers of the descriptors that start at Slot.
 * The result is FALSE when Windows cannot give an address for a part of
 * the frame.
 */
static BOOLEAN AqTxCopy(const AQ_TX_TARGET *Target, PNET_BUFFER Nb,
			unsigned int Slot, ULONG Length)
{
	struct aq_ring_s *ring = Target->Ring;
	PMDL mdl = NET_BUFFER_CURRENT_MDL(Nb);
	ULONG skip = NET_BUFFER_CURRENT_MDL_OFFSET(Nb);
	PUCHAR dst = Target->BufferVa[Slot];
	ULONG room = AQ_BUFFER_SIZE;
	ULONG left = Length;

	while (left) {
		PUCHAR src = NULL;
		ULONG bytes = 0;

		if (!mdl)
			return FALSE;

		NdisQueryMdl(mdl, &src, &bytes,
			     NormalPagePriority | MdlMappingNoExecute);
		if (!src)
			return FALSE;

		if (skip >= bytes) {
			skip -= bytes;
			mdl = NDIS_MDL_LINKAGE(mdl);
			continue;
		}
		src += skip;
		bytes -= skip;
		skip = 0;
		if (bytes > left)
			bytes = left;
		left -= bytes;

		while (bytes) {
			ULONG part = (bytes < room) ? bytes : room;

			NdisMoveMemory(dst, src, part);
			src += part;
			dst += part;
			bytes -= part;
			room -= part;

			if (!room) {
				Slot = aq_ring_next_dx(ring, Slot);
				dst = Target->BufferVa[Slot];
				room = AQ_BUFFER_SIZE;
			}
		}
		mdl = NDIS_MDL_LINKAGE(mdl);
	}
	return TRUE;
}

/* The Internet checksum of Length bytes; Length is an even number. */
static USHORT AqChecksum(const UCHAR *Data, ULONG Length)
{
	ULONG sum = 0;
	ULONG i;

	for (i = 0; i + 1U < Length; i += 2U)
		sum += ((ULONG)Data[i] << 8) | Data[i + 1U];
	sum = (sum & 0xFFFFU) + (sum >> 16);
	sum = (sum & 0xFFFFU) + (sum >> 16);
	return (USHORT)~sum;
}

/* Write a valid header checksum to the IPv4 header of Length bytes. */
static VOID AqIpv4HeaderChecksum(PUCHAR Ip, ULONG Length)
{
	USHORT sum;

	Ip[10] = 0;
	Ip[11] = 0;
	sum = AqChecksum(Ip, Length);
	Ip[10] = (UCHAR)(sum >> 8);
	Ip[11] = (UCHAR)sum;
}

/*
 * Upstream asks the chip for the IPv4 header checksum of a frame that
 * has a valid checksum from the Linux network stack
 * (net/ipv4/ip_output.c, ip_send_check). Windows gives no checksum. So
 * the driver writes one: the chip then gets the frame that it gets from
 * Upstream.
 */
static VOID AqTxIpv4Header(PUCHAR Frame, ULONG Length)
{
	PUCHAR ip = Frame + AQ_ETH_HEADER;
	ULONG header;

	if (Length < AQ_ETH_HEADER + 20U)
		return;
	if ((((ULONG)Frame[12] << 8) | Frame[13]) != AQ_ETHERTYPE_IPV4)
		return;

	header = (ip[0] & 0x0FU) * 4U;
	if ((ip[0] >> 4) != 4U || header < 20U ||
	    AQ_ETH_HEADER + header > Length || header > 60U)
		return;

	AqIpv4HeaderChecksum(ip, header);
}

/*
 * Make the headers of a large send frame equal to those that the Linux
 * network stack gives Upstream, because the chip was proven only with
 * those:
 *
 *   Field                  Windows (large send 2)   Linux
 *   IPv4 total length      0                        the length
 *   IPv4 header checksum   not set                  valid
 *   IPv6 payload length    0                        the length
 *   TCP checksum           sum of the addresses     the same sum, with
 *                          and the protocol         the TCP length
 *
 * Sources: Microsoft, "Offloading the segmentation of large TCP
 * packets"; Linux include/net/tcp.h __tcp_v4_send_check,
 * include/net/ip6_checksum.h __tcp_v6_send_check,
 * net/ipv4/ip_output.c __ip_local_out, net/ipv6/ip6_output.c ip6_xmit.
 *
 * Frame is the start of the frame in the first buffer. The result is
 * the header lengths for the context descriptor.
 */
static NDIS_STATUS AqTxLsoHeaders(PUCHAR Frame, ULONG Length,
				  const AQ_TX_INFO *Info, PULONG L3, PULONG L4)
{
	PUCHAR ip = Frame + AQ_ETH_HEADER;
	ULONG type = ((ULONG)Frame[12] << 8) | Frame[13];
	ULONG tcp = Info->TcpOffset;
	ULONG ipLength = Length - AQ_ETH_HEADER;
	ULONG tcpLength;
	ULONG l3;
	ULONG l4;
	ULONG sum;

	/*
	 * An IP header has 20 to 60 bytes, so all headers are in Frame. The
	 * descriptor has 16 bits for the segment size.
	 */
	if (!Info->Mss || Info->Mss > 0xFFFFU || Length < AQ_MIN_FRAME ||
	    tcp < AQ_ETH_HEADER + 20U || tcp > AQ_ETH_HEADER + 60U ||
	    tcp + 20U > Length)
		return NDIS_STATUS_INVALID_PACKET;

	l3 = tcp - AQ_ETH_HEADER;
	l4 = (Frame[tcp + 12U] >> 4) * 4U;
	if (l4 < 20U || tcp + l4 >= Length)
		return NDIS_STATUS_INVALID_PACKET;

	if (!Info->Ipv6) {
		if (type != AQ_ETHERTYPE_IPV4 || (ip[0] >> 4) != 4U ||
		    (ip[0] & 0x0FU) * 4U != l3 || ip[9] != AQ_IPPROTO_TCP ||
		    ipLength > 0xFFFFU)
			return NDIS_STATUS_INVALID_PACKET;

		ip[2] = (UCHAR)(ipLength >> 8);
		ip[3] = (UCHAR)ipLength;
		AqIpv4HeaderChecksum(ip, l3);
	} else {
		/*
		 * Upstream sends a large frame only when the header after
		 * the IPv6 header is TCP (aq_nic_map_skb, "Bad GSO mode").
		 */
		if (type != AQ_ETHERTYPE_IPV6 || (ip[0] >> 4) != 6U ||
		    l3 != 40U || ip[6] != AQ_IPPROTO_TCP ||
		    ipLength - 40U > 0xFFFFU)
			return NDIS_STATUS_INVALID_PACKET;

		ip[4] = (UCHAR)((ipLength - 40U) >> 8);
		ip[5] = (UCHAR)(ipLength - 40U);
	}

	tcpLength = Length - tcp;
	sum = (((ULONG)Frame[tcp + 16U] << 8) | Frame[tcp + 17U]) + tcpLength;
	sum = (sum & 0xFFFFU) + (sum >> 16);
	sum = (sum & 0xFFFFU) + (sum >> 16);
	Frame[tcp + 16U] = (UCHAR)(sum >> 8);
	Frame[tcp + 17U] = (UCHAR)sum;

	*L3 = l3;
	*L4 = l4;
	return NDIS_STATUS_SUCCESS;
}

/*
 * Put one frame into the ring of Target. TxLock is held, and the ring
 * has the descriptors that AqTxNeed counts. The descriptors get the
 * values that aq_nic_map_skb gives them.
 */
NDIS_STATUS AqTxFrame(PAQ_ADAPTER Adapter, const AQ_TX_TARGET *Target,
		      PNET_BUFFER Nb, const AQ_TX_INFO *Info)
{
	struct aq_ring_s *ring = Target->Ring;
	struct aq_ring_buff_s *buff;
	ULONG length = NET_BUFFER_DATA_LENGTH(Nb);
	unsigned int first = ring->sw_tail;
	unsigned int data = Info->Lso ? aq_ring_next_dx(ring, first) : first;
	unsigned int slot = data;
	PUCHAR frame = Target->BufferVa[data];
	NDIS_STATUS status;
	ULONG frags = 0;
	ULONG left;
	ULONG l3 = 0;
	ULONG l4 = 0;

	/* Nothing is in the ring when the copy fails. */
	if (!AqTxCopy(Target, Nb, data, length))
		return NDIS_STATUS_RESOURCES;

	if (Info->Lso) {
		status = AqTxLsoHeaders(frame, length, Info, &l3, &l4);
		if (status != NDIS_STATUS_SUCCESS)
			return status;

		/* The context descriptor */
		buff = &ring->buff_ring[first];
		buff->flags = 0U;
		buff->mss = Info->Mss;
		buff->is_gso_tcp = 1U;
		buff->len_l4 = (u8)l4;
		buff->len_pkt = length;
		buff->len_l2 = (u8)AQ_ETH_HEADER;
		buff->len_l3 = (u8)l3;
		buff->eop_index = 0xffffU;
		buff->is_ipv6 = Info->Ipv6 ? 1U : 0U;
		frags++;
	} else {
		if (Info->IpCso)
			AqTxIpv4Header(frame, length);

		if (length < AQ_MIN_FRAME) {
			NdisZeroMemory(frame + length, AQ_MIN_FRAME - length);
			length = AQ_MIN_FRAME;
		}
	}

	left = length;
	for (;;) {
		ULONG part = (left < AQ_BUFFER_SIZE) ? left : AQ_BUFFER_SIZE;

		buff = &ring->buff_ring[slot];
		buff->flags = 0U;
		buff->len = part;
		buff->pa = Target->BufferPa[slot];
		if (slot == data) {
			buff->len_pkt = length;
			buff->is_sop = 1U;
			/* As Upstream: a large frame also has these. */
			if ((Info->Lso && !Info->Ipv6) || Info->IpCso)
				buff->is_ip_cso = 1U;
			if (Info->Lso || Info->TcpCso)
				buff->is_tcp_cso = 1U;
			if (Info->UdpCso)
				buff->is_udp_cso = 1U;
		} else {
			buff->eop_index = 0xffffU;
		}
		frags++;

		left -= part;
		if (!left) {
			buff->is_eop = 1U;
			break;
		}
		slot = aq_ring_next_dx(ring, slot);
	}

	/*
	 * Atlantic 2 gives the send timestamp in the descriptor of a frame
	 * that asks for it: aq_nic.c:830, aq_nic_map_skb.
	 */
	if (Target->Ptp && Adapter->HwOps->enable_ptp &&
	    Adapter->HwOps->hw_get_clk_sel) {
		s32 clk_sel = (s32)Adapter->HwOps->hw_get_clk_sel(&Adapter->Hw);

		if (clk_sel >= 0) {
			buff->request_ts = 1U;
			buff->clk_sel = (u32)clk_sel;
		}
	}

	/*
	 * The result is only the error state of the adapter. The frame is
	 * in the ring in all cases.
	 */
	(void)Adapter->HwOps->hw_ring_tx_xmit(&Adapter->Hw, ring, frags);
	return NDIS_STATUS_SUCCESS;
}

/* The status of a frame that the driver cannot send, from its length. */
static NDIS_STATUS AqTxCheckLength(PAQ_ADAPTER Adapter, ULONG Length,
				   const AQ_TX_INFO *Info)
{
	if (Info->Status != NDIS_STATUS_SUCCESS)
		return Info->Status;

	if (Length < AQ_ETH_HEADER)
		return NDIS_STATUS_INVALID_LENGTH;
	if (Info->Lso)
		return (Length > AQ_LSO_MAX_FRAME) ?
			NDIS_STATUS_INVALID_LENGTH : NDIS_STATUS_SUCCESS;
	return (Length > AqMaxWireFrame(Adapter)) ?
		NDIS_STATUS_INVALID_LENGTH : NDIS_STATUS_SUCCESS;
}

/*
 * Move frames from the queue to the ring while the ring has space. A
 * list with all its frames in the ring goes to Done. TxLock is held.
 *
 * With PTP on, the PTP frames go to the PTP send ring, as aq_main.c:97
 * aq_ndev_start_xmit sends them: "We have to push even general 320 port
 * messages to the ptp queue explicitly. This is a limitation of current
 * firmware and hardware PTP design of the chip. Otherwise ptp stream
 * will fail to sync".
 */
static VOID AqTxDrain(PAQ_ADAPTER Adapter, AQ_NBL_LIST *Done)
{
	struct aq_ring_s *ring = &Adapter->TxRing;
	AQ_TX_TARGET target;
	PNET_BUFFER_LIST nbl;

	target.Ring = ring;
	target.BufferVa = Adapter->TxBufferVa;
	target.BufferPa = Adapter->TxBufferPa;
	target.Ptp = FALSE;

	while ((nbl = Adapter->TxQueueHead) != NULL) {
		PNET_BUFFER nb = AQ_TX_NEXT_NB(nbl);
		AQ_TX_INFO info;

		AqTxGetInfo(Adapter, nbl, &info);

		while (nb) {
			ULONG length = NET_BUFFER_DATA_LENGTH(nb);
			NDIS_STATUS status;

			status = AqTxCheckLength(Adapter, length, &info);
			if (status == NDIS_STATUS_SUCCESS && Adapter->Ptp.On &&
			    !info.Lso && AqPtpIsPtpFrame(nb)) {
				/*
				 * A PTP frame goes to the PTP send ring
				 * (ptp.c). The list waits for the send
				 * timestamp of its first frame: "the hardware
				 * timestamp corresponding to the first
				 * NET_BUFFER in the NBL should be attached to
				 * the NBL" (Microsoft, "Attaching timestamps
				 * to packets").
				 */
				BOOLEAN first = (BOOLEAN)(
					nb == NET_BUFFER_LIST_FIRST_NB(nbl));

				status = AqPtpTxSend(Adapter, first ? nbl : NULL,
						     nb, &info, Done);
			} else if (status == NDIS_STATUS_SUCCESS) {
				ULONG need = AqTxNeed(length, &info);

				if (aq_ring_avail_dx(ring) < need) {
					AqTxReclaim(Adapter);
					if (aq_ring_avail_dx(ring) < need)
						return;
				}
				status = AqTxFrame(Adapter, &target, nb, &info);
			}

			if (status != NDIS_STATUS_SUCCESS) {
				Adapter->Counters.TxDropped++;
				NET_BUFFER_LIST_STATUS(nbl) = status;
			}

			nb = NET_BUFFER_NEXT_NB(nb);
			AQ_TX_NEXT_NB(nbl) = nb;
		}

		Adapter->TxQueueHead = NET_BUFFER_LIST_NEXT_NBL(nbl);
		if (!Adapter->TxQueueHead)
			Adapter->TxQueueTail = NULL;

		/* A list that waits for its timestamp stays with ptp.c. */
		if (AqTxRelease(nbl, AQ_TX_HOLD_QUEUE))
			AqListAppend(Done, nbl);
		else
			NET_BUFFER_LIST_NEXT_NBL(nbl) = NULL;
	}
}

VOID AqSendNetBufferLists(NDIS_HANDLE MiniportAdapterContext,
			  PNET_BUFFER_LIST NetBufferList,
			  NDIS_PORT_NUMBER PortNumber, ULONG SendFlags)
{
	PAQ_ADAPTER adapter = MiniportAdapterContext;
	NDIS_HANDLE handle = adapter->MiniportHandle;
	BOOLEAN dispatch =
		(BOOLEAN)(NDIS_TEST_SEND_AT_DISPATCH_LEVEL(SendFlags) != 0);
	NDIS_STATUS reject = NDIS_STATUS_SUCCESS;
	AQ_NBL_LIST done = { 0 };
	PNET_BUFFER_LIST nbl;
	PNET_BUFFER_LIST last = NULL;
	ULONG count = 0;

	UNREFERENCED_PARAMETER(PortNumber);

	AqLock(&adapter->TxLock, dispatch);

	if (AqIsRemoved(adapter))
		reject = NDIS_STATUS_ADAPTER_REMOVED;
	else if (adapter->Paused)
		reject = NDIS_STATUS_PAUSED;
	else if (adapter->PowerState != NdisDeviceStateD0)
		reject = NDIS_STATUS_LOW_POWER_STATE;
	else if (!adapter->HwUp)
		reject = NDIS_STATUS_RESET_IN_PROGRESS;
	else if (!adapter->LinkMbps)
		reject = NDIS_STATUS_MEDIA_DISCONNECTED;

	if (reject == NDIS_STATUS_SUCCESS) {
		for (nbl = NetBufferList; nbl;
		     nbl = NET_BUFFER_LIST_NEXT_NBL(nbl)) {
			NET_BUFFER_LIST_STATUS(nbl) = NDIS_STATUS_SUCCESS;
			AQ_TX_NEXT_NB(nbl) = NET_BUFFER_LIST_FIRST_NB(nbl);
			AQ_TX_HOLD(nbl) = AQ_TX_HOLD_QUEUE;
			/*
			 * 0 is "no timestamp": "the miniport should set
			 * the timestamp it attaches to the NBL to zero"
			 * (Microsoft, "Attaching timestamps to packets").
			 * ptp.c writes the timestamp when the chip gives
			 * one.
			 */
			if (adapter->Ptp.On)
				AqPtpStamp(nbl, 0);
			last = nbl;
			count++;
		}

		if (adapter->TxQueueTail)
			NET_BUFFER_LIST_NEXT_NBL(adapter->TxQueueTail) =
				NetBufferList;
		else
			adapter->TxQueueHead = NetBufferList;
		adapter->TxQueueTail = last;
		InterlockedExchangeAdd(&adapter->Busy, (LONG)count);

		AqTxDrain(adapter, &done);
	}

	AqUnlock(&adapter->TxLock, dispatch);

	/*
	 * These lists are not in Busy, so a pause does not wait for them:
	 * do not touch the adapter after the lock.
	 */
	if (reject != NDIS_STATUS_SUCCESS) {
		for (nbl = NetBufferList; nbl;
		     nbl = NET_BUFFER_LIST_NEXT_NBL(nbl))
			NET_BUFFER_LIST_STATUS(nbl) = reject;

		NdisMSendNetBufferListsComplete(
			handle, NetBufferList,
			dispatch ? NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0);
		return;
	}

	AqTxComplete(adapter, &done, dispatch);
}

/* Take the frames out of the queue that have the cancel identifier. */
VOID AqCancelSend(NDIS_HANDLE MiniportAdapterContext, PVOID CancelId)
{
	PAQ_ADAPTER adapter = MiniportAdapterContext;
	BOOLEAN dispatch = AqAtDispatch();
	AQ_NBL_LIST keep = { 0 };
	AQ_NBL_LIST done = { 0 };
	PNET_BUFFER_LIST nbl;
	PNET_BUFFER_LIST next;

	AqLock(&adapter->TxLock, dispatch);

	for (nbl = adapter->TxQueueHead; nbl; nbl = next) {
		next = NET_BUFFER_LIST_NEXT_NBL(nbl);

		if (NDIS_GET_NET_BUFFER_LIST_CANCEL_ID(nbl) == CancelId) {
			NET_BUFFER_LIST_STATUS(nbl) = NDIS_STATUS_SEND_ABORTED;
			/* A list that waits for its timestamp stays with ptp.c. */
			if (AqTxRelease(nbl, AQ_TX_HOLD_QUEUE))
				AqListAppend(&done, nbl);
			else
				NET_BUFFER_LIST_NEXT_NBL(nbl) = NULL;
		} else {
			AqListAppend(&keep, nbl);
		}
	}
	adapter->TxQueueHead = keep.Head;
	adapter->TxQueueTail = keep.Tail;

	AqUnlock(&adapter->TxLock, dispatch);

	AqTxComplete(adapter, &done, dispatch);
}

/* Give all frames of the queue back to Windows with the status. */
VOID AqTxAbort(PAQ_ADAPTER Adapter, NDIS_STATUS Status)
{
	BOOLEAN dispatch = AqAtDispatch();
	AQ_NBL_LIST done = { 0 };
	PNET_BUFFER_LIST nbl;
	PNET_BUFFER_LIST next;

	AqLock(&Adapter->TxLock, dispatch);

	for (nbl = Adapter->TxQueueHead; nbl; nbl = next) {
		next = NET_BUFFER_LIST_NEXT_NBL(nbl);

		NET_BUFFER_LIST_STATUS(nbl) = Status;
		/* A list that waits for its timestamp stays with ptp.c. */
		if (AqTxRelease(nbl, AQ_TX_HOLD_QUEUE))
			AqListAppend(&done, nbl);
		else
			NET_BUFFER_LIST_NEXT_NBL(nbl) = NULL;
	}
	Adapter->TxQueueHead = NULL;
	Adapter->TxQueueTail = NULL;

	AqUnlock(&Adapter->TxLock, dispatch);

	AqTxComplete(Adapter, &done, dispatch);
}

/* The chip sent frames: take the descriptors back and use them. */
VOID AqTxService(PAQ_ADAPTER Adapter)
{
	BOOLEAN dispatch = AqAtDispatch();
	AQ_NBL_LIST done = { 0 };

	AqLock(&Adapter->TxLock, dispatch);

	if (Adapter->HwUp) {
		AqTxReclaim(Adapter);
		AqTxDrain(Adapter, &done);
	}

	AqUnlock(&Adapter->TxLock, dispatch);

	AqTxComplete(Adapter, &done, dispatch);
}

/*
 * The service work calls this function one time in each period. Frames
 * that wait while the chip makes no progress are a stall. After
 * AQ_TX_STALL_LIMIT periods, the service work starts the chip again
 * (AqRestartCheck).
 */
VOID AqTxWatch(PAQ_ADAPTER Adapter)
{
	AQ_NBL_LIST done = { 0 };

	NdisAcquireSpinLock(&Adapter->TxLock);

	if (Adapter->HwUp) {
		AqTxReclaim(Adapter);
		AqTxDrain(Adapter, &done);

		if (Adapter->TxQueueHead &&
		    Adapter->TxRing.hw_head == Adapter->TxLastHead)
			Adapter->TxStall++;
		else
			Adapter->TxStall = 0U;
		Adapter->TxLastHead = Adapter->TxRing.hw_head;
	}

	NdisReleaseSpinLock(&Adapter->TxLock);

	AqTxComplete(Adapter, &done, FALSE);
}
