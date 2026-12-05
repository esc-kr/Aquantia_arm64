// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: the receive path.
 *
 * The driver owns a fixed set of receive buffers. A buffer is in the
 * list of free buffers, in a slot of the ring, or with Windows. Windows
 * gets the buffer itself (no copy) and gives it back with
 * AqReturnNetBufferLists.
 *
 * Upstream: aq_ring.c:922 aq_ring_rx_fill and aq_ring.c:581
 * __aq_ring_rx_clean do the same work for Linux.
 */

#include "miniport.h"

#define AQ_RX_BUFFER_OF(Nbl) \
	((AQ_RX_BUFFER *)NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[0])

NDIS_STATUS AqRxAllocate(PAQ_ADAPTER Adapter)
{
	NET_BUFFER_LIST_POOL_PARAMETERS pool;
	NDIS_STATUS status;
	UINT bytes;
	ULONG i;

	status = AqAllocRing(Adapter, &Adapter->RxRing, &Adapter->RxDescMemory,
			     AQ_RX_DESC_COUNT,
			     Adapter->Cfg.aq_hw_caps->rxd_size, ATL_RING_RX);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

	status = AqAllocBuffers(Adapter, Adapter->RxChunk, AQ_RX_CHUNKS);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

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

	bytes = AQ_RX_BUFFER_COUNT * sizeof(AQ_RX_BUFFER);
	Adapter->RxBuffers = NdisAllocateMemoryWithTagPriority(
		Adapter->MiniportHandle, bytes, AQ_POOL_TAG, NormalPoolPriority);
	if (!Adapter->RxBuffers)
		return NDIS_STATUS_RESOURCES;
	NdisZeroMemory(Adapter->RxBuffers, bytes);

	for (i = 0; i < AQ_RX_BUFFER_COUNT; i++) {
		AQ_RX_BUFFER *buffer = &Adapter->RxBuffers[i];
		AQ_MEMORY *memory = &Adapter->RxChunk[i / AQ_CHUNK_BUFFERS];
		ULONG offset = (i % AQ_CHUNK_BUFFERS) * AQ_BUFFER_SIZE;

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

		buffer->Next = Adapter->RxFree;
		Adapter->RxFree = buffer;
		Adapter->RxFreeCount++;
	}
	return NDIS_STATUS_SUCCESS;
}

/* Windows holds no buffer when NDIS halts the adapter. */
VOID AqRxFree(PAQ_ADAPTER Adapter)
{
	ULONG i;

	if (Adapter->RxBuffers) {
		for (i = 0; i < AQ_RX_BUFFER_COUNT; i++) {
			AQ_RX_BUFFER *buffer = &Adapter->RxBuffers[i];

			if (buffer->Nbl)
				NdisFreeNetBufferList(buffer->Nbl);
			if (buffer->Mdl)
				NdisFreeMdl(buffer->Mdl);
		}
		NdisFreeMemory(Adapter->RxBuffers, 0, 0);
		Adapter->RxBuffers = NULL;
	}
	Adapter->RxFree = NULL;
	Adapter->RxFreeCount = 0;

	if (Adapter->NblPool) {
		NdisFreeNetBufferListPool(Adapter->NblPool);
		Adapter->NblPool = NULL;
	}

	AqFreeBuffers(Adapter, Adapter->RxChunk, AQ_RX_CHUNKS);
	AqFreeRing(Adapter, &Adapter->RxRing, &Adapter->RxDescMemory);
}

/* Put a buffer back in the list of free buffers. RxLock is held. */
static VOID AqRxRecycle(PAQ_ADAPTER Adapter, AQ_RX_BUFFER *Buffer)
{
	NdisAdjustMdlLength(Buffer->Mdl, AQ_BUFFER_SIZE);
	NET_BUFFER_LIST_NEXT_NBL(Buffer->Nbl) = NULL;

	Buffer->Next = Adapter->RxFree;
	Adapter->RxFree = Buffer;
	Adapter->RxFreeCount++;
}

/*
 * Take all buffers out of the ring and set the ring to its start. The
 * chip does not use the ring: HwUp is FALSE.
 */
VOID AqRxRingReset(PAQ_ADAPTER Adapter)
{
	struct aq_ring_s *ring = &Adapter->RxRing;
	ULONG i;

	NdisAcquireSpinLock(&Adapter->RxLock);

	for (i = 0; i < AQ_RX_DESC_COUNT; i++) {
		if (Adapter->RxSlot[i]) {
			AqRxRecycle(Adapter, Adapter->RxSlot[i]);
			Adapter->RxSlot[i] = NULL;
		}
	}
	ring->hw_head = 0U;
	ring->sw_head = 0U;
	ring->sw_tail = 0U;
	Adapter->RxDropToEop = FALSE;

	NdisReleaseSpinLock(&Adapter->RxLock);
}

/*
 * Give free buffers to the chip. The limit and the order of the steps
 * are those of aq_ring_rx_fill. The address of the buffer is written
 * each time, because the chip result (rss_hash, next) uses the same
 * bytes of aq_ring_buff_s as the address. RxLock is held.
 */
int AqRxFill(PAQ_ADAPTER Adapter)
{
	struct aq_ring_s *ring = &Adapter->RxRing;
	unsigned int sw_tail_old = ring->sw_tail;

	if (aq_ring_avail_dx(ring) <
	    min_t(unsigned int, AQ_RX_REFILL_THRESHOLD, ring->size / 2))
		return 0;

	while (Adapter->RxFree && aq_ring_avail_dx(ring)) {
		struct aq_ring_buff_s *buff = &ring->buff_ring[ring->sw_tail];
		AQ_RX_BUFFER *buffer = Adapter->RxFree;

		Adapter->RxFree = buffer->Next;
		Adapter->RxFreeCount--;
		buffer->Next = NULL;
		Adapter->RxSlot[ring->sw_tail] = buffer;

		buff->flags = 0U;
		buff->len = ring->frame_max;
		buff->pa = buffer->Pa;

		ring->sw_tail = aq_ring_next_dx(ring, ring->sw_tail);
	}

	if (ring->sw_tail == sw_tail_old)
		return 0;

	return Adapter->HwOps->hw_ring_rx_fill(&Adapter->Hw, ring, sw_tail_old);
}

/*
 * TRUE when Windows gets the frame of this descriptor. Step 1 of the
 * plan accepts only a good frame that is in one buffer. RxLock is held.
 */
static BOOLEAN AqRxAccept(PAQ_ADAPTER Adapter, const struct aq_ring_buff_s *Buff)
{
	/* The other buffers of a frame that is too long for one buffer. */
	if (Adapter->RxDropToEop) {
		if (Buff->is_eop)
			Adapter->RxDropToEop = FALSE;
		return FALSE;
	}

	if (!Buff->is_eop) {
		Adapter->RxDropToEop = TRUE;
		Adapter->Counters.RxErrors++;
		return FALSE;
	}

	if (Buff->is_error || Buff->len < AQ_ETH_HEADER ||
	    Buff->len > AQ_MAX_TAGGED_FRAME) {
		Adapter->Counters.RxErrors++;
		return FALSE;
	}

	if (Adapter->Paused) {
		Adapter->Counters.RxDropped++;
		return FALSE;
	}
	return TRUE;
}

/* Make the NET_BUFFER_LIST of the buffer describe a frame of Length bytes. */
static VOID AqRxPrepare(AQ_RX_BUFFER *Buffer, ULONG Length)
{
	PNET_BUFFER_LIST nbl = Buffer->Nbl;
	PNET_BUFFER nb = NET_BUFFER_LIST_FIRST_NB(nbl);

	NdisAdjustMdlLength(Buffer->Mdl, Length);
	NET_BUFFER_FIRST_MDL(nb) = Buffer->Mdl;
	NET_BUFFER_CURRENT_MDL(nb) = Buffer->Mdl;
	NET_BUFFER_CURRENT_MDL_OFFSET(nb) = 0;
	NET_BUFFER_DATA_OFFSET(nb) = 0;
	NET_BUFFER_DATA_LENGTH(nb) = Length;

	NET_BUFFER_LIST_NEXT_NBL(nbl) = NULL;
	NET_BUFFER_LIST_INFO(nbl, TcpIpChecksumNetBufferListInfo) = NULL;
	NET_BUFFER_LIST_INFO(nbl, Ieee8021QNetBufferListInfo) = NULL;
}

/*
 * Give the frames that the chip received to Windows, at most Budget
 * frames. The result is TRUE when more frames wait. The caller is the
 * interrupt DPC (DISPATCH_LEVEL).
 */
BOOLEAN AqReceive(PAQ_ADAPTER Adapter, ULONG Budget)
{
	struct aq_ring_s *ring = &Adapter->RxRing;
	PNET_BUFFER_LIST head = NULL;
	PNET_BUFFER_LIST tail = NULL;
	PNET_BUFFER_LIST nbl;
	PNET_BUFFER_LIST next;
	ULONG flags = NDIS_RECEIVE_FLAGS_DISPATCH_LEVEL;
	BOOLEAN more = FALSE;
	BOOLEAN low = FALSE;
	ULONG count = 0;

	NdisDprAcquireSpinLock(&Adapter->RxLock);

	if (!Adapter->HwUp) {
		NdisDprReleaseSpinLock(&Adapter->RxLock);
		return FALSE;
	}

	(void)Adapter->HwOps->hw_ring_rx_receive(&Adapter->Hw, ring);

	while (ring->sw_head != ring->hw_head) {
		unsigned int slot = ring->sw_head;
		struct aq_ring_buff_s *buff = &ring->buff_ring[slot];
		AQ_RX_BUFFER *buffer = Adapter->RxSlot[slot];

		if (count == Budget) {
			more = TRUE;
			break;
		}

		Adapter->RxSlot[slot] = NULL;
		ring->sw_head = aq_ring_next_dx(ring, slot);
		if (!buffer)
			continue;

		if (!AqRxAccept(Adapter, buff)) {
			AqRxRecycle(Adapter, buffer);
			continue;
		}

		AqRxPrepare(buffer, buff->len);
		if (tail)
			NET_BUFFER_LIST_NEXT_NBL(tail) = buffer->Nbl;
		else
			head = buffer->Nbl;
		tail = buffer->Nbl;
		count++;
	}

	if (count) {
		/*
		 * With few free buffers, Windows must copy the frames, and
		 * the buffers come back when the indication returns.
		 */
		low = (BOOLEAN)(Adapter->RxFreeCount < AQ_RX_LOW_BUFFERS);

		/*
		 * AqRxAccept takes no frame while Paused is set, so Paused
		 * is not set here. Count 1 for the indication, because a
		 * pause must wait until it returns, and 1 for each
		 * NET_BUFFER_LIST that Windows keeps.
		 */
		InterlockedExchangeAdd(&Adapter->Busy,
				       (LONG)(low ? 1U : count + 1U));
		if (!low)
			(void)AqRxFill(Adapter);
	} else {
		(void)AqRxFill(Adapter);
	}

	NdisDprReleaseSpinLock(&Adapter->RxLock);

	if (!count)
		return more;

	if (low)
		flags |= NDIS_RECEIVE_FLAGS_RESOURCES;

	NdisMIndicateReceiveNetBufferLists(Adapter->MiniportHandle, head,
					   NDIS_DEFAULT_PORT_NUMBER, count,
					   flags);

	if (low) {
		/*
		 * With NDIS_RECEIVE_FLAGS_RESOURCES, the drivers above must
		 * give the list back with its original links (Microsoft,
		 * FilterReceiveNetBufferLists and
		 * ProtocolReceiveNetBufferLists).
		 */
		NdisDprAcquireSpinLock(&Adapter->RxLock);
		for (nbl = head; nbl; nbl = next) {
			next = NET_BUFFER_LIST_NEXT_NBL(nbl);
			AqRxRecycle(Adapter, AQ_RX_BUFFER_OF(nbl));
		}
		if (Adapter->HwUp)
			(void)AqRxFill(Adapter);
		NdisDprReleaseSpinLock(&Adapter->RxLock);
	}

	/* The indication returned. */
	AqBusyRelease(Adapter, 1);
	return more;
}

VOID AqReturnNetBufferLists(NDIS_HANDLE MiniportAdapterContext,
			    PNET_BUFFER_LIST NetBufferLists, ULONG ReturnFlags)
{
	PAQ_ADAPTER adapter = MiniportAdapterContext;
	BOOLEAN dispatch =
		(BOOLEAN)(NDIS_TEST_RETURN_AT_DISPATCH_LEVEL(ReturnFlags) != 0);
	PNET_BUFFER_LIST nbl;
	PNET_BUFFER_LIST next;
	ULONG count = 0;

	AqLock(&adapter->RxLock, dispatch);

	for (nbl = NetBufferLists; nbl; nbl = next) {
		next = NET_BUFFER_LIST_NEXT_NBL(nbl);
		AqRxRecycle(adapter, AQ_RX_BUFFER_OF(nbl));
		count++;
	}

	if (adapter->HwUp && !AqIsRemoved(adapter))
		(void)AqRxFill(adapter);

	AqUnlock(&adapter->RxLock, dispatch);

	AqBusyRelease(adapter, count);
}
