// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: the interrupt and its DPC.
 *
 * Upstream: aq_vec.c:334 aq_vec_isr_legacy is the line interrupt,
 * aq_vec.c:319 aq_vec_isr is the message interrupt, and aq_vec.c:28
 * aq_vec_poll is the work of the DPC.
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

/* All interrupts use vector 0 of the chip in step 1 of the plan. */
#define AQ_VEC_MASK(Adapter) (1ULL << (Adapter)->RingParam.vec_idx)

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

	adapter->HwOps->hw_irq_disable(&adapter->Hw, AQ_VEC_MASK(adapter));
	*QueueDefaultInterruptDpc = TRUE;
	return TRUE;
}

static BOOLEAN AqMessageIsr(NDIS_HANDLE MiniportInterruptContext,
			    ULONG MessageId, PBOOLEAN QueueDefaultInterruptDpc,
			    PULONG TargetProcessors)
{
	PAQ_ADAPTER adapter = MiniportInterruptContext;

	UNREFERENCED_PARAMETER(MessageId);

	*QueueDefaultInterruptDpc = adapter->IrqActive;
	*TargetProcessors = 0;
	return TRUE;
}

static VOID AqDpc(PAQ_ADAPTER Adapter,
		  PNDIS_RECEIVE_THROTTLE_PARAMETERS Throttle)
{
	ULONG budget = AQ_RX_DPC_BUDGET;
	BOOLEAN more;

	if (Throttle && Throttle->MaxNblsToIndicate < budget)
		budget = Throttle->MaxNblsToIndicate;
	if (!budget)
		budget = 1;

	AqTxService(Adapter);

	do {
		more = AqReceive(Adapter, budget);
	} while (more && !Throttle);

	/* NDIS calls the DPC again. The interrupt stays off until then. */
	if (more) {
		Throttle->MoreNblsPending = TRUE;
		return;
	}

	/*
	 * AqNicDown clears HwUp with RxLock, and switches the interrupts
	 * off after that. So this cannot switch them on for a chip that
	 * goes down.
	 */
	NdisDprAcquireSpinLock(&Adapter->RxLock);
	if (Adapter->HwUp && !AqIsRemoved(Adapter))
		Adapter->HwOps->hw_irq_enable(&Adapter->Hw,
					      AQ_VEC_MASK(Adapter));
	NdisDprReleaseSpinLock(&Adapter->RxLock);
}

static VOID AqInterruptDpc(NDIS_HANDLE MiniportInterruptContext,
			   PVOID MiniportDpcContext,
			   PVOID ReceiveThrottleParameters, PVOID NdisReserved2)
{
	UNREFERENCED_PARAMETER(MiniportDpcContext);
	UNREFERENCED_PARAMETER(NdisReserved2);

	AqDpc(MiniportInterruptContext, ReceiveThrottleParameters);
}

static VOID AqMessageDpc(NDIS_HANDLE MiniportInterruptContext, ULONG MessageId,
			 PVOID MiniportDpcContext,
			 PVOID ReceiveThrottleParameters, PVOID NdisReserved2)
{
	UNREFERENCED_PARAMETER(MessageId);
	UNREFERENCED_PARAMETER(MiniportDpcContext);
	UNREFERENCED_PARAMETER(NdisReserved2);

	AqDpc(MiniportInterruptContext, ReceiveThrottleParameters);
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
	return NDIS_STATUS_SUCCESS;
}

/*
 * The two functions below run with the interrupt lock, so the ISR sees
 * IrqActive and the interrupt mask of the chip change in one step.
 */

typedef struct _AQ_SYNC {
	PAQ_ADAPTER Adapter;
	int Err;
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
	AQ_SYNC sync = { Adapter, 0 };

	NdisMSynchronizeWithInterruptEx(Adapter->InterruptHandle, 0, AqSyncOn,
					&sync);
	return sync.Err;
}

VOID AqInterruptOff(PAQ_ADAPTER Adapter)
{
	AQ_SYNC sync = { Adapter, 0 };

	if (!Adapter->InterruptHandle) {
		Adapter->IrqActive = FALSE;
		return;
	}

	NdisMSynchronizeWithInterruptEx(Adapter->InterruptHandle, 0, AqSyncOff,
					&sync);
}
