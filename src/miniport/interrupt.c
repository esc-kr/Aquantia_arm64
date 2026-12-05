// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: the interrupt and its DPC.
 *
 * Upstream: aq_vec.c:334 aq_vec_isr_legacy is the line interrupt,
 * aq_vec.c:319 aq_vec_isr is the message interrupt, and aq_vec.c:28
 * aq_vec_poll is the work of the DPC.
 *
 * The receive queue n uses the interrupt vector n of the chip, and the
 * driver handles the interrupt message n of Windows as that vector. The
 * one send ring uses the vector 0. With one receive queue, all work is
 * on the vector 0, as it is with a line interrupt. The PTP rings use
 * the last vector (ptp.c); aq_ptp.c:867 aq_ptp_poll is their work.
 */

#include "miniport.h"

static MINIPORT_ISR AqIsr;
static MINIPORT_INTERRUPT_DPC AqInterruptDpc;
static MINIPORT_DISABLE_INTERRUPT AqDisableInterrupt;
static MINIPORT_ENABLE_INTERRUPT AqEnableInterrupt;
static MINIPORT_MESSAGE_INTERRUPT AqMessageIsr;
static MINIPORT_MESSAGE_INTERRUPT_DPC AqMessageDpc;
static MINIPORT_DISABLE_MESSAGE_INTERRUPT AqDisableMessageInterrupt;
static MINIPORT_ENABLE_MESSAGE_INTERRUPT AqEnableMessageInterrupt;
static MINIPORT_SYNCHRONIZE_INTERRUPT AqSyncOn;
static MINIPORT_SYNCHRONIZE_INTERRUPT AqSyncOff;
static MINIPORT_SYNCHRONIZE_INTERRUPT AqSyncAffinity;

#define AQ_VEC_MASK(Index) (1ULL << (Index))

static BOOLEAN AqIsr(NDIS_HANDLE MiniportInterruptContext,
		     PBOOLEAN QueueDefaultInterruptDpc, PULONG TargetProcessors)
{
	PAQ_ADAPTER adapter = MiniportInterruptContext;
	u64 mask = 0U;

	*QueueDefaultInterruptDpc = FALSE;
	*TargetProcessors = 0;

	/* The line can be shared: do not touch a chip that is not in use. */
	if (!adapter->IrqActive)
		return FALSE;

	if (adapter->HwOps->hw_irq_read(&adapter->Hw, &mask) < 0)
		return FALSE;

	if (!mask) {
		adapter->HwOps->hw_irq_enable(&adapter->Hw, 1U);
		return FALSE;
	}

	adapter->HwOps->hw_irq_disable(&adapter->Hw, AQ_VEC_MASK(0));
	*QueueDefaultInterruptDpc = TRUE;
	return TRUE;
}

static BOOLEAN AqMessageIsr(NDIS_HANDLE MiniportInterruptContext,
			    ULONG MessageId, PBOOLEAN QueueDefaultInterruptDpc,
			    PULONG TargetProcessors)
{
	PAQ_ADAPTER adapter = MiniportInterruptContext;

	*QueueDefaultInterruptDpc = FALSE;
	*TargetProcessors = 0;

	if (!adapter->IrqActive)
		return TRUE;

	/*
	 * RSS: the frames of a queue go to Windows on the processor that
	 * Windows gave for the queue. The chip switched the vector off
	 * (hw_atl_b0_hw_init, the automatic mask), and the DPC switches it
	 * on again.
	 */
	if (MessageId < adapter->RxQueues &&
	    adapter->Rx[MessageId].HasProcessor) {
		NdisMQueueDpcEx(adapter->InterruptHandle, MessageId,
				&adapter->Rx[MessageId].Affinity, NULL);
		return TRUE;
	}

	*QueueDefaultInterruptDpc = TRUE;
	return TRUE;
}

/* The work for one vector of the chip. */
static BOOLEAN AqDpcQueue(PAQ_ADAPTER Adapter, ULONG Index, ULONG Budget,
			  BOOLEAN Repeat)
{
	AQ_RX_QUEUE *queue = &Adapter->Rx[Index];
	BOOLEAN more;

	if (!Index)
		AqTxService(Adapter);

	do {
		more = AqReceive(queue, Budget);
	} while (more && Repeat);

	/* NDIS calls the DPC again. The interrupt stays off until then. */
	if (more)
		return TRUE;

	/*
	 * AqNicDown clears HwUp with the lock of the queue, and switches
	 * the interrupts off after that. So this cannot switch them on for
	 * a chip that goes down.
	 */
	NdisDprAcquireSpinLock(&queue->Lock);
	if (Adapter->HwUp && !AqIsRemoved(Adapter))
		Adapter->HwOps->hw_irq_enable(&Adapter->Hw, AQ_VEC_MASK(Index));
	NdisDprReleaseSpinLock(&queue->Lock);
	return FALSE;
}

/* The work for the vector of the PTP rings. */
static BOOLEAN AqDpcPtp(PAQ_ADAPTER Adapter, ULONG Budget, BOOLEAN Repeat)
{
	AQ_RX_QUEUE *queue = &Adapter->Ptp.Rx;
	BOOLEAN more;

	AqPtpTxService(Adapter);

	do {
		more = AqReceive(queue, Budget);
	} while (more && Repeat);

	if (more)
		return TRUE;

	/* The same rule as in AqDpcQueue. */
	NdisDprAcquireSpinLock(&queue->Lock);
	if (Adapter->HwUp && !AqIsRemoved(Adapter))
		Adapter->HwOps->hw_irq_enable(&Adapter->Hw,
					      AQ_VEC_MASK(Adapter->Ptp.Vector));
	NdisDprReleaseSpinLock(&queue->Lock);
	return FALSE;
}

/*
 * Message is the interrupt message, or 0 for the line interrupt. A
 * message that is not the vector of a queue or of PTP gets all the
 * work, so that no vector stays off.
 */
static VOID AqDpc(PAQ_ADAPTER Adapter, ULONG Message,
		  PNDIS_RECEIVE_THROTTLE_PARAMETERS Throttle)
{
	ULONG budget = AQ_RX_DPC_BUDGET;
	BOOLEAN more = FALSE;
	BOOLEAN repeat;
	ULONG i;

	/*
	 * With no limit from NDIS, the DPC gives all frames to Windows, and
	 * MoreNblsPending stays FALSE (Microsoft,
	 * NDIS_RECEIVE_THROTTLE_PARAMETERS, the note for
	 * NDIS_INDICATE_ALL_NBLS).
	 */
	repeat = (BOOLEAN)(!Throttle || Throttle->MaxNblsToIndicate ==
						NDIS_INDICATE_ALL_NBLS);

	if (Throttle && Throttle->MaxNblsToIndicate < budget)
		budget = Throttle->MaxNblsToIndicate;
	if (!budget)
		budget = 1;

	if (Message < Adapter->RxQueues) {
		more = AqDpcQueue(Adapter, Message, budget, repeat);
	} else if (Adapter->Ptp.On && Message == Adapter->Ptp.Vector) {
		more = AqDpcPtp(Adapter, budget, repeat);
	} else {
		for (i = 0; i < Adapter->RxQueues; i++) {
			if (AqDpcQueue(Adapter, i, budget, repeat))
				more = TRUE;
		}
		if (Adapter->Ptp.On && AqDpcPtp(Adapter, budget, repeat))
			more = TRUE;
	}

	if (Throttle)
		Throttle->MoreNblsPending = more;
}

static VOID AqInterruptDpc(NDIS_HANDLE MiniportInterruptContext,
			   PVOID MiniportDpcContext,
			   PVOID ReceiveThrottleParameters, PVOID NdisReserved2)
{
	UNREFERENCED_PARAMETER(MiniportDpcContext);
	UNREFERENCED_PARAMETER(NdisReserved2);

	AqDpc(MiniportInterruptContext, 0, ReceiveThrottleParameters);
}

static VOID AqMessageDpc(NDIS_HANDLE MiniportInterruptContext, ULONG MessageId,
			 PVOID MiniportDpcContext,
			 PVOID ReceiveThrottleParameters, PVOID NdisReserved2)
{
	UNREFERENCED_PARAMETER(MiniportDpcContext);
	UNREFERENCED_PARAMETER(NdisReserved2);

	AqDpc(MiniportInterruptContext, MessageId, ReceiveThrottleParameters);
}

/* NDIS can call the four functions below while the chip is not in use. */

static VOID AqDisableInterrupt(NDIS_HANDLE MiniportInterruptContext)
{
	PAQ_ADAPTER adapter = MiniportInterruptContext;

	if (adapter->IrqActive && !AqIsRemoved(adapter))
		adapter->HwOps->hw_irq_disable(&adapter->Hw, AQ_CFG_IRQ_MASK);
}

static VOID AqEnableInterrupt(NDIS_HANDLE MiniportInterruptContext)
{
	PAQ_ADAPTER adapter = MiniportInterruptContext;

	if (adapter->IrqActive && !AqIsRemoved(adapter))
		adapter->HwOps->hw_irq_enable(&adapter->Hw, AQ_CFG_IRQ_MASK);
}

static VOID AqDisableMessageInterrupt(NDIS_HANDLE MiniportInterruptContext,
				      ULONG MessageId)
{
	UNREFERENCED_PARAMETER(MessageId);

	AqDisableInterrupt(MiniportInterruptContext);
}

static VOID AqEnableMessageInterrupt(NDIS_HANDLE MiniportInterruptContext,
				     ULONG MessageId)
{
	UNREFERENCED_PARAMETER(MessageId);

	AqEnableInterrupt(MiniportInterruptContext);
}

NDIS_STATUS AqInterruptRegister(PAQ_ADAPTER Adapter)
{
	NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS intr;
	NDIS_STATUS status;

	NdisZeroMemory(&intr, sizeof(intr));
	intr.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_INTERRUPT;
	intr.Header.Revision = NDIS_MINIPORT_INTERRUPT_REVISION_1;
	intr.Header.Size = NDIS_SIZEOF_MINIPORT_INTERRUPT_CHARACTERISTICS_REVISION_1;
	intr.InterruptHandler = AqIsr;
	intr.InterruptDpcHandler = AqInterruptDpc;
	intr.DisableInterruptHandler = AqDisableInterrupt;
	intr.EnableInterruptHandler = AqEnableInterrupt;
	intr.MsiSupported = TRUE;
	intr.MsiSyncWithAllMessages = TRUE;
	intr.MessageInterruptHandler = AqMessageIsr;
	intr.MessageInterruptDpcHandler = AqMessageDpc;
	intr.DisableMessageInterruptHandler = AqDisableMessageInterrupt;
	intr.EnableMessageInterruptHandler = AqEnableMessageInterrupt;

	status = NdisMRegisterInterruptEx(Adapter->MiniportHandle, Adapter,
					  &intr, &Adapter->InterruptHandle);
	if (status != NDIS_STATUS_SUCCESS) {
		Adapter->InterruptHandle = NULL;
		return status;
	}

	Adapter->InterruptType = intr.InterruptType;
	Adapter->MessageCount = 0;
	if (intr.InterruptType == NDIS_CONNECT_MESSAGE_BASED &&
	    intr.MessageInfoTable)
		Adapter->MessageCount = intr.MessageInfoTable->MessageCount;
	return NDIS_STATUS_SUCCESS;
}

/*
 * The two functions below run with the interrupt lock, so the ISR sees
 * IrqActive and the interrupt mask of the chip change in one step.
 */

typedef struct _AQ_SYNC {
	PAQ_ADAPTER Adapter;
	int Err;
	ULONG Queue;
	const PROCESSOR_NUMBER *Processor;
} AQ_SYNC;

static BOOLEAN AqSyncOn(NDIS_HANDLE SynchronizeContext)
{
	AQ_SYNC *sync = SynchronizeContext;
	PAQ_ADAPTER adapter = sync->Adapter;

	adapter->IrqActive = TRUE;
	sync->Err = adapter->HwOps->hw_irq_enable(&adapter->Hw,
						  AQ_CFG_IRQ_MASK);
	return TRUE;
}

static BOOLEAN AqSyncOff(NDIS_HANDLE SynchronizeContext)
{
	AQ_SYNC *sync = SynchronizeContext;
	PAQ_ADAPTER adapter = sync->Adapter;

	adapter->IrqActive = FALSE;
	if (!AqIsRemoved(adapter))
		adapter->HwOps->hw_irq_disable(&adapter->Hw, AQ_CFG_IRQ_MASK);
	return TRUE;
}

/* The result is 0 or a negative error number of the Hardware layer. */
int AqInterruptOn(PAQ_ADAPTER Adapter)
{
	AQ_SYNC sync = { Adapter, 0, 0, NULL };

	NdisMSynchronizeWithInterruptEx(Adapter->InterruptHandle, 0, AqSyncOn,
					&sync);
	return sync.Err;
}

VOID AqInterruptOff(PAQ_ADAPTER Adapter)
{
	AQ_SYNC sync = { Adapter, 0, 0, NULL };

	if (!Adapter->InterruptHandle) {
		Adapter->IrqActive = FALSE;
		return;
	}

	NdisMSynchronizeWithInterruptEx(Adapter->InterruptHandle, 0, AqSyncOff,
					&sync);
}

static BOOLEAN AqSyncAffinity(NDIS_HANDLE SynchronizeContext)
{
	AQ_SYNC *sync = SynchronizeContext;
	AQ_RX_QUEUE *queue = &sync->Adapter->Rx[sync->Queue];

	if (sync->Processor) {
		NdisZeroMemory(&queue->Affinity, sizeof(queue->Affinity));
		queue->Affinity.Group = sync->Processor->Group;
		queue->Affinity.Mask = (KAFFINITY)1 << sync->Processor->Number;
		queue->HasProcessor = TRUE;
	} else {
		queue->HasProcessor = FALSE;
	}
	return TRUE;
}

/*
 * RSS: the processor on which the DPC of a queue must run. NULL: the
 * DPC runs on the processor that got the interrupt. The interrupt
 * function reads these values, so the change is made with the interrupt
 * lock (one lock for all messages: MsiSyncWithAllMessages).
 */
VOID AqInterruptSetAffinity(PAQ_ADAPTER Adapter, ULONG Queue,
			    const PROCESSOR_NUMBER *Processor)
{
	AQ_SYNC sync = { Adapter, 0, Queue, Processor };

	if (!Adapter->InterruptHandle) {
		(void)AqSyncAffinity(&sync);
		return;
	}

	NdisMSynchronizeWithInterruptEx(Adapter->InterruptHandle, 0,
					AqSyncAffinity, &sync);
}
