// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: the send path.
 *
 * Each frame is copied to a buffer that belongs to its descriptor, so
 * the driver gives a NET_BUFFER_LIST back to Windows when the last frame
 * of the list is in the ring. Frames wait in a queue while the ring is
 * full.
 *
 * Upstream: aq_nic.c:907 aq_nic_xmit and aq_ring.c:285 aq_ring_tx_clean
 * do the same work for Linux, with a mapped buffer in place of the copy.
 */

#include "miniport.h"

/* The next frame of a queued NET_BUFFER_LIST that is not in the ring. */
#define AQ_TX_NEXT_NB(Nbl) (NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[0])

typedef struct _AQ_NBL_LIST {
	PNET_BUFFER_LIST Head;
	PNET_BUFFER_LIST Tail;
	ULONG Count;
} AQ_NBL_LIST;

static VOID AqListAppend(AQ_NBL_LIST *List, PNET_BUFFER_LIST Nbl)
{
	NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;
	if (List->Tail)
		NET_BUFFER_LIST_NEXT_NBL(List->Tail) = Nbl;
	else
		List->Head = Nbl;
	List->Tail = Nbl;
	List->Count++;
}

/* Give the lists back to Windows. No lock is held. */
static VOID AqTxComplete(PAQ_ADAPTER Adapter, AQ_NBL_LIST *List,
			 BOOLEAN AtDispatch)
{
	if (!List->Head)
		return;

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

/* Put one frame into the ring. TxLock is held, and the ring has space. */
static NDIS_STATUS AqTxFrame(PAQ_ADAPTER Adapter, PNET_BUFFER Nb)
{
	struct aq_ring_s *ring = &Adapter->TxRing;
	struct aq_ring_buff_s *buff = &ring->buff_ring[ring->sw_tail];
	PUCHAR dst = Adapter->TxBufferVa[ring->sw_tail];
	ULONG length = NET_BUFFER_DATA_LENGTH(Nb);
	PUCHAR src;

	if (length < AQ_ETH_HEADER || length > AQ_MAX_TAGGED_FRAME)
		return NDIS_STATUS_INVALID_LENGTH;

	/* The result is the data of the frame, or dst with a copy of it. */
	src = NdisGetDataBuffer(Nb, length, dst, 1, 0);
	if (!src)
		return NDIS_STATUS_RESOURCES;
	if (src != dst)
		NdisMoveMemory(dst, src, length);

	if (length < AQ_MIN_FRAME) {
		NdisZeroMemory(dst + length, AQ_MIN_FRAME - length);
		length = AQ_MIN_FRAME;
	}

	buff->flags = 0U;
	buff->pa = Adapter->TxBufferPa[ring->sw_tail];
	buff->len = length;
	buff->is_sop = 1U;
	buff->is_eop = 1U;

	/*
	 * The result is only the error state of the adapter. The frame is
	 * in the ring in all cases.
	 */
	(void)Adapter->HwOps->hw_ring_tx_xmit(&Adapter->Hw, ring, 1U);
	return NDIS_STATUS_SUCCESS;
}

/*
 * Move frames from the queue to the ring while the ring has space. A
 * list with all its frames in the ring goes to Done. TxLock is held.
 */
static VOID AqTxDrain(PAQ_ADAPTER Adapter, AQ_NBL_LIST *Done)
{
	struct aq_ring_s *ring = &Adapter->TxRing;
	PNET_BUFFER_LIST nbl;

	while ((nbl = Adapter->TxQueueHead) != NULL) {
		PNET_BUFFER nb = AQ_TX_NEXT_NB(nbl);

		while (nb) {
			NDIS_STATUS status;

			if (!aq_ring_avail_dx(ring)) {
				AqTxReclaim(Adapter);
				if (!aq_ring_avail_dx(ring))
					return;
			}

			status = AqTxFrame(Adapter, nb);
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
		AqListAppend(Done, nbl);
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
			AqListAppend(&done, nbl);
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

	AqLock(&Adapter->TxLock, dispatch);

	done.Head = Adapter->TxQueueHead;
	done.Tail = Adapter->TxQueueTail;
	Adapter->TxQueueHead = NULL;
	Adapter->TxQueueTail = NULL;
	for (nbl = done.Head; nbl; nbl = NET_BUFFER_LIST_NEXT_NBL(nbl)) {
		NET_BUFFER_LIST_STATUS(nbl) = Status;
		done.Count++;
	}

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
 * that wait while the chip makes no progress are a hang, which
 * AqCheckForHangEx reports to NDIS.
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
