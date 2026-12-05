// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: the receive path.
 *
 * Each receive queue owns a fixed set of receive buffers. A buffer is in
 * the list of free buffers, in a slot of the ring, in the frame that the
 * queue puts together, or with Windows. Windows gets the buffers
 * themselves (no copy) and gives them back with AqReturnNetBufferLists.
 *
 * A frame that is longer than one buffer comes in the descriptors that
 * follow each other, and the last one has the end-of-frame mark
 * (hw_atl_b0.c, hw_atl_b0_hw_ring_rx_receive: "jumbo"). The driver does
 * not switch on LRO, so a frame never continues at a different place of
 * the ring.
 *
 * Upstream: aq_ring.c:922 aq_ring_rx_fill and aq_ring.c:581
 * __aq_ring_rx_clean do the same work for Linux.
 */

#include "miniport.h"

#define AQ_RX_BUFFER_OF(Nbl) \
	((AQ_RX_BUFFER *)NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[0])

#define AQ_ETHERTYPE_IPV4 0x0800U
#define AQ_ETHERTYPE_IPV6 0x86DDU

/* Index is the ring of the chip, and Vector is its interrupt vector. */
NDIS_STATUS AqRxQueueAllocate(PAQ_ADAPTER Adapter, AQ_RX_QUEUE *Queue,
			      ULONG Index, ULONG Vector)
{
	NDIS_STATUS status;
	UINT bytes;
	ULONG i;

	Queue->RingParam.vec_idx = Vector;
	Queue->RingParam.cpu = 0U;

	status = AqAllocRing(Adapter, &Queue->Ring, &Queue->DescMemory, Index,
			     AQ_RX_DESC_COUNT, Adapter->Cfg.aq_hw_caps->rxd_size,
			     0, ATL_RING_RX);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

	status = AqAllocBuffers(Adapter, Queue->Chunk, AQ_RX_CHUNKS);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

	bytes = AQ_RX_BUFFER_COUNT * sizeof(AQ_RX_BUFFER);
	Queue->Buffers = NdisAllocateMemoryWithTagPriority(
		Adapter->MiniportHandle, bytes, AQ_POOL_TAG, NormalPoolPriority);
	if (!Queue->Buffers)
		return NDIS_STATUS_RESOURCES;
	NdisZeroMemory(Queue->Buffers, bytes);

	for (i = 0; i < AQ_RX_BUFFER_COUNT; i++) {
		AQ_RX_BUFFER *buffer = &Queue->Buffers[i];
		AQ_MEMORY *memory = &Queue->Chunk[i / AQ_CHUNK_BUFFERS];
		ULONG offset = (i % AQ_CHUNK_BUFFERS) * AQ_BUFFER_SIZE;

		buffer->Queue = Queue;
		buffer->Va = (PUCHAR)memory->Va + offset;
		buffer->Pa = (u64)memory->Pa.QuadPart + offset;

		buffer->Mdl = NdisAllocateMdl(Adapter->MiniportHandle,
					      buffer->Va, AQ_BUFFER_SIZE);
		if (!buffer->Mdl)
			return NDIS_STATUS_RESOURCES;

		buffer->Nbl = NdisAllocateNetBufferAndNetBufferList(
			Adapter->NblPool, 0, 0, buffer->Mdl, 0, 0);
		if (!buffer->Nbl)
			return NDIS_STATUS_RESOURCES;

		buffer->Nbl->SourceHandle = Adapter->MiniportHandle;
		NET_BUFFER_LIST_MINIPORT_RESERVED(buffer->Nbl)[0] = buffer;

		buffer->Next = Queue->Free;
		Queue->Free = buffer;
		Queue->FreeCount++;
	}
	return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS AqRxAllocate(PAQ_ADAPTER Adapter)
{
	NET_BUFFER_LIST_POOL_PARAMETERS pool;
	NDIS_STATUS status;
	ULONG i;

	NdisZeroMemory(&pool, sizeof(pool));
	pool.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
	pool.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
	pool.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
	pool.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
	pool.fAllocateNetBuffer = TRUE;
	pool.PoolTag = AQ_POOL_TAG;
	Adapter->NblPool = NdisAllocateNetBufferListPool(Adapter->MiniportHandle,
							 &pool);
	if (!Adapter->NblPool)
		return NDIS_STATUS_RESOURCES;

	/*
	 * With one traffic class, the ring of the vector n is the ring n
	 * (aq_nic.h, AQ_NIC_CFG_TCVEC2RING).
	 */
	for (i = 0; i < Adapter->RxQueues; i++) {
		status = AqRxQueueAllocate(Adapter, &Adapter->Rx[i], i, i);
		if (status != NDIS_STATUS_SUCCESS)
			return status;
	}
	return NDIS_STATUS_SUCCESS;
}

VOID AqRxQueueFree(PAQ_ADAPTER Adapter, AQ_RX_QUEUE *Queue)
{
	ULONG i;

	if (Queue->Buffers) {
		for (i = 0; i < AQ_RX_BUFFER_COUNT; i++) {
			AQ_RX_BUFFER *buffer = &Queue->Buffers[i];

			if (buffer->Nbl)
				NdisFreeNetBufferList(buffer->Nbl);
			if (buffer->Mdl)
				NdisFreeMdl(buffer->Mdl);
		}
		NdisFreeMemory(Queue->Buffers, 0, 0);
		Queue->Buffers = NULL;
	}
	Queue->Free = NULL;
	Queue->FreeCount = 0;
	Queue->FrameHead = NULL;
	Queue->FrameTail = NULL;

	AqFreeBuffers(Adapter, Queue->Chunk, AQ_RX_CHUNKS);
	AqFreeRing(Adapter, &Queue->Ring, &Queue->DescMemory);
}

/* Windows holds no buffer when NDIS halts the adapter. */
VOID AqRxFree(PAQ_ADAPTER Adapter)
{
	ULONG q;

	for (q = 0; q < AQ_MAX_QUEUES; q++)
		AqRxQueueFree(Adapter, &Adapter->Rx[q]);
	AqPtpFree(Adapter);

	if (Adapter->NblPool) {
		NdisFreeNetBufferListPool(Adapter->NblPool);
		Adapter->NblPool = NULL;
	}
}

/* Put a buffer back in the list of free buffers. The queue lock is held. */
static VOID AqRxRecycle(AQ_RX_QUEUE *Queue, AQ_RX_BUFFER *Buffer)
{
	NdisAdjustMdlLength(Buffer->Mdl, AQ_BUFFER_SIZE);
	NDIS_MDL_LINKAGE(Buffer->Mdl) = NULL;
	NET_BUFFER_LIST_NEXT_NBL(Buffer->Nbl) = NULL;

	Buffer->Next = Queue->Free;
	Queue->Free = Buffer;
	Queue->FreeCount++;
}

/* The same, for all buffers of one frame. The queue lock is held. */
static VOID AqRxRecycleFrame(AQ_RX_QUEUE *Queue, AQ_RX_BUFFER *Head)
{
	AQ_RX_BUFFER *next;

	for (; Head; Head = next) {
		next = Head->Next;
		AqRxRecycle(Queue, Head);
	}
}

/*
 * Take all buffers out of the ring and set the ring to its start. The
 * chip does not use the ring: HwUp is FALSE.
 */
VOID AqRxRingReset(AQ_RX_QUEUE *Queue)
{
	struct aq_ring_s *ring = &Queue->Ring;
	ULONG i;

	NdisAcquireSpinLock(&Queue->Lock);

	for (i = 0; i < AQ_RX_DESC_COUNT; i++) {
		if (Queue->Slot[i]) {
			AqRxRecycle(Queue, Queue->Slot[i]);
			Queue->Slot[i] = NULL;
		}
	}
	AqRxRecycleFrame(Queue, Queue->FrameHead);
	Queue->FrameHead = NULL;
	Queue->FrameTail = NULL;
	Queue->FrameBad = FALSE;

	ring->hw_head = 0U;
	ring->sw_head = 0U;
	ring->sw_tail = 0U;

	NdisReleaseSpinLock(&Queue->Lock);
}

/*
 * Give free buffers to the chip. The limit and the order of the steps
 * are those of aq_ring_rx_fill. The address of the buffer is written
 * each time, because the chip result (rss_hash, next) uses the same
 * bytes of aq_ring_buff_s as the address. The queue lock is held.
 */
int AqRxFill(AQ_RX_QUEUE *Queue)
{
	PAQ_ADAPTER adapter = Queue->Adapter;
	struct aq_ring_s *ring = &Queue->Ring;
	unsigned int sw_tail_old = ring->sw_tail;

	if (aq_ring_avail_dx(ring) <
	    min_t(unsigned int, AQ_RX_REFILL_THRESHOLD, ring->size / 2))
		return 0;

	while (Queue->Free && aq_ring_avail_dx(ring)) {
		struct aq_ring_buff_s *buff = &ring->buff_ring[ring->sw_tail];
		AQ_RX_BUFFER *buffer = Queue->Free;

		Queue->Free = buffer->Next;
		Queue->FreeCount--;
		buffer->Next = NULL;
		Queue->Slot[ring->sw_tail] = buffer;

		buff->flags = 0U;
		buff->len = ring->frame_max;
		buff->pa = buffer->Pa;

		ring->sw_tail = aq_ring_next_dx(ring, ring->sw_tail);
	}

	if (ring->sw_tail == sw_tail_old)
		return 0;

	return adapter->HwOps->hw_ring_rx_fill(&adapter->Hw, ring, sw_tail_old);
}

/*
 * What the chip found for the checksums of a frame that is in one
 * buffer. The driver reports only "good": for each other result, Windows
 * calculates the checksum itself. This is the rule of aq_ring.c:392
 * aq_rx_checksum, which makes no statement after a checksum error.
 * The results are on after Windows set the encapsulation (Microsoft,
 * OID_TCP_OFFLOAD_PARAMETERS).
 *
 * For a frame in more than one buffer, the driver makes no statement:
 * no source says which descriptor of the frame has the result.
 */
static PVOID AqRxChecksumInfo(PAQ_ADAPTER Adapter, const UCHAR *Frame,
			      ULONG Length, const struct aq_ring_buff_s *Buff)
{
	const AQ_OFFLOAD *offload = &Adapter->Offload;
	NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO info;
	ULONG type;

	info.Value = NULL;
	if (Buff->is_cso_err || Length < AQ_ETH_HEADER)
		return NULL;

	type = ((ULONG)Frame[12] << 8) | Frame[13];
	if (type == AQ_ETHERTYPE_IPV4 && Adapter->EncapIp4) {
		if (Buff->is_ip_cso && offload->RxIp4)
			info.Receive.IpChecksumSucceeded = 1;
		if (Buff->is_tcp_cso && offload->RxTcp4)
			info.Receive.TcpChecksumSucceeded = 1;
		if (Buff->is_udp_cso && offload->RxUdp4)
			info.Receive.UdpChecksumSucceeded = 1;
	} else if (type == AQ_ETHERTYPE_IPV6 && Adapter->EncapIp6) {
		if (Buff->is_tcp_cso && offload->RxTcp6)
			info.Receive.TcpChecksumSucceeded = 1;
		if (Buff->is_udp_cso && offload->RxUdp6)
			info.Receive.UdpChecksumSucceeded = 1;
	}
	return info.Value;
}

/* Make the NET_BUFFER_LIST of the first buffer describe the frame. */
static VOID AqRxPrepare(PAQ_ADAPTER Adapter, AQ_RX_BUFFER *Head, ULONG Length,
			const struct aq_ring_buff_s *First, ULONG64 Timestamp)
{
	PNET_BUFFER_LIST nbl = Head->Nbl;
	PNET_BUFFER nb = NET_BUFFER_LIST_FIRST_NB(nbl);
	BOOLEAN oneBuffer = (BOOLEAN)(Head->Next == NULL);

	NET_BUFFER_FIRST_MDL(nb) = Head->Mdl;
	NET_BUFFER_CURRENT_MDL(nb) = Head->Mdl;
	NET_BUFFER_CURRENT_MDL_OFFSET(nb) = 0;
	NET_BUFFER_DATA_OFFSET(nb) = 0;
	NET_BUFFER_DATA_LENGTH(nb) = Length;

	NET_BUFFER_LIST_NEXT_NBL(nbl) = NULL;
	NET_BUFFER_LIST_INFO(nbl, Ieee8021QNetBufferListInfo) = NULL;
	NET_BUFFER_LIST_INFO(nbl, TcpIpChecksumNetBufferListInfo) =
		oneBuffer ? AqRxChecksumInfo(Adapter, Head->Va, Length, First) :
			    NULL;
	/*
	 * The driver does not give the hash value of the chip to Windows:
	 * see rss.c.
	 */
	NET_BUFFER_LIST_INFO(nbl, NetBufferListHashValue) = NULL;
	NET_BUFFER_LIST_INFO(nbl, NetBufferListHashInfo) = NULL;

	/* 0 is "no timestamp": each frame of a ring that is not for PTP. */
	if (Adapter->Ptp.On)
		AqPtpStamp(nbl, Timestamp);
}

/*
 * Add the buffer of one descriptor to the frame that the queue puts
 * together. The result is the NET_BUFFER_LIST of a complete frame that
 * Windows gets, or NULL. The queue lock is held.
 */
static PNET_BUFFER_LIST AqRxAdd(AQ_RX_QUEUE *Queue, AQ_RX_BUFFER *Buffer,
				const struct aq_ring_buff_s *Buff)
{
	PAQ_ADAPTER adapter = Queue->Adapter;
	AQ_RX_BUFFER *head;
	ULONG64 timestamp = 0;
	ULONG length;

	Buffer->Next = NULL;

	/* The other buffers of a frame that the driver does not accept. */
	if (Queue->FrameBad) {
		AqRxRecycle(Queue, Buffer);
		if (Buff->is_eop)
			Queue->FrameBad = FALSE;
		return NULL;
	}

	if (!Queue->FrameHead) {
		Queue->FrameHead = Buffer;
		Queue->FrameFirst = *Buff;
		Queue->FrameLength = 0;
	} else {
		Queue->FrameTail->Next = Buffer;
		NDIS_MDL_LINKAGE(Queue->FrameTail->Mdl) = Buffer->Mdl;
		/* As Upstream: an error in one buffer is for the frame. */
		if (Buff->is_cso_err)
			Queue->FrameFirst.is_cso_err = 1U;
	}
	Queue->FrameTail = Buffer;
	Queue->FrameLength += Buff->len;
	if (Buff->len)
		NdisAdjustMdlLength(Buffer->Mdl, Buff->len);

	head = Queue->FrameHead;
	length = Queue->FrameLength;

	if (Buff->is_error || !Buff->len || length > AqMaxWireFrame(adapter) ||
	    (Buff->is_eop && length < AQ_ETH_HEADER)) {
		InterlockedIncrement64((LONG64 *)&adapter->Counters.RxErrors);
		AqRxRecycleFrame(Queue, head);
		Queue->FrameHead = NULL;
		Queue->FrameTail = NULL;
		Queue->FrameBad = (BOOLEAN)!Buff->is_eop;
		return NULL;
	}

	if (!Buff->is_eop)
		return NULL;

	Queue->FrameHead = NULL;
	Queue->FrameTail = NULL;

	if (adapter->Paused) {
		InterlockedIncrement64((LONG64 *)&adapter->Counters.RxDropped);
		AqRxRecycleFrame(Queue, head);
		return NULL;
	}

	/*
	 * The PTP ring: the chip put the receive timestamp after the frame
	 * (aq_ring.c:679, __aq_ring_rx_clean). Upstream reads it only from
	 * the first buffer, and a PTP message is much shorter than one
	 * buffer. So a frame of this ring in more than one buffer is an
	 * error.
	 */
	if (Queue->Ptp) {
		ULONG cut = 0;

		if (!head->Next)
			cut = AqPtpRxTimestamp(adapter, head->Va, length,
					       &timestamp);
		if (head->Next || cut > length ||
		    length - cut < AQ_ETH_HEADER) {
			InterlockedIncrement64((LONG64 *)&adapter->Counters.RxErrors);
			AqRxRecycleFrame(Queue, head);
			return NULL;
		}
		if (cut) {
			length -= cut;
			NdisAdjustMdlLength(head->Mdl, length);
		}
	}

	AqRxPrepare(adapter, head, length, &Queue->FrameFirst, timestamp);
	return head->Nbl;
}

/*
 * Give the frames that the chip received in this queue to Windows, at
 * most Budget frames. The result is TRUE when more frames wait. The
 * caller is the interrupt DPC (DISPATCH_LEVEL).
 */
BOOLEAN AqReceive(AQ_RX_QUEUE *Queue, ULONG Budget)
{
	PAQ_ADAPTER adapter = Queue->Adapter;
	struct aq_ring_s *ring = &Queue->Ring;
	PNET_BUFFER_LIST head = NULL;
	PNET_BUFFER_LIST tail = NULL;
	PNET_BUFFER_LIST nbl;
	PNET_BUFFER_LIST next;
	ULONG flags = NDIS_RECEIVE_FLAGS_DISPATCH_LEVEL;
	BOOLEAN more = FALSE;
	BOOLEAN low = FALSE;
	ULONG count = 0;

	NdisDprAcquireSpinLock(&Queue->Lock);

	if (!adapter->HwUp) {
		NdisDprReleaseSpinLock(&Queue->Lock);
		return FALSE;
	}

	(void)adapter->HwOps->hw_ring_rx_receive(&adapter->Hw, ring);

	while (ring->sw_head != ring->hw_head) {
		unsigned int slot = ring->sw_head;
		struct aq_ring_buff_s *buff = &ring->buff_ring[slot];
		AQ_RX_BUFFER *buffer = Queue->Slot[slot];

		if (count == Budget) {
			more = TRUE;
			break;
		}

		Queue->Slot[slot] = NULL;
		ring->sw_head = aq_ring_next_dx(ring, slot);
		if (!buffer)
			continue;

		nbl = AqRxAdd(Queue, buffer, buff);
		if (!nbl)
			continue;

		if (tail)
			NET_BUFFER_LIST_NEXT_NBL(tail) = nbl;
		else
			head = nbl;
		tail = nbl;
		count++;
	}

	if (count) {
		/*
		 * With few free buffers, Windows must copy the frames, and
		 * the buffers come back when the indication returns.
		 */
		low = (BOOLEAN)(Queue->FreeCount < AQ_RX_LOW_BUFFERS);

		/*
		 * AqRxAdd takes no frame while Paused is set, so Paused is
		 * not set here. Count 1 for the indication, because a pause
		 * must wait until it returns, and 1 for each
		 * NET_BUFFER_LIST that Windows keeps.
		 */
		InterlockedExchangeAdd(&adapter->Busy,
				       (LONG)(low ? 1U : count + 1U));
		if (!low)
			(void)AqRxFill(Queue);
	} else {
		(void)AqRxFill(Queue);
	}

	NdisDprReleaseSpinLock(&Queue->Lock);

	if (!count)
		return more;

	if (low)
		flags |= NDIS_RECEIVE_FLAGS_RESOURCES;

	NdisMIndicateReceiveNetBufferLists(adapter->MiniportHandle, head,
					   NDIS_DEFAULT_PORT_NUMBER, count,
					   flags);

	if (low) {
		/*
		 * With NDIS_RECEIVE_FLAGS_RESOURCES, the drivers above must
		 * give the list back with its original links (Microsoft,
		 * FilterReceiveNetBufferLists and
		 * ProtocolReceiveNetBufferLists).
		 */
		NdisDprAcquireSpinLock(&Queue->Lock);
		for (nbl = head; nbl; nbl = next) {
			next = NET_BUFFER_LIST_NEXT_NBL(nbl);
			AqRxRecycleFrame(Queue, AQ_RX_BUFFER_OF(nbl));
		}
		if (adapter->HwUp)
			(void)AqRxFill(Queue);
		NdisDprReleaseSpinLock(&Queue->Lock);
	}

	/* The indication returned. */
	AqBusyRelease(adapter, 1);
	return more;
}

VOID AqReturnNetBufferLists(NDIS_HANDLE MiniportAdapterContext,
			    PNET_BUFFER_LIST NetBufferLists, ULONG ReturnFlags)
{
	PAQ_ADAPTER adapter = MiniportAdapterContext;
	BOOLEAN dispatch =
		(BOOLEAN)(NDIS_TEST_RETURN_AT_DISPATCH_LEVEL(ReturnFlags) != 0);
	AQ_RX_QUEUE *locked = NULL;
	PNET_BUFFER_LIST nbl;
	PNET_BUFFER_LIST next;
	ULONG count = 0;

	/* The frames of one list can come from different queues. */
	for (nbl = NetBufferLists; nbl; nbl = next) {
		AQ_RX_BUFFER *head = AQ_RX_BUFFER_OF(nbl);
		AQ_RX_QUEUE *queue = head->Queue;

		next = NET_BUFFER_LIST_NEXT_NBL(nbl);

		if (queue != locked) {
			if (locked) {
				if (adapter->HwUp && !AqIsRemoved(adapter))
					(void)AqRxFill(locked);
				AqUnlock(&locked->Lock, dispatch);
			}
			AqLock(&queue->Lock, dispatch);
			locked = queue;
		}

		AqRxRecycleFrame(queue, head);
		count++;
	}

	if (locked) {
		if (adapter->HwUp && !AqIsRemoved(adapter))
			(void)AqRxFill(locked);
		AqUnlock(&locked->Lock, dispatch);
	}

	AqBusyRelease(adapter, count);
}
