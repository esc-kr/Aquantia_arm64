/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Miniport layer of the Port: the NDIS 6.86 miniport driver.
 *
 * This layer knows Windows. It calls the Hardware layer (src/hw) only
 * through the tables aq_hw_ops and aq_fw_ops of aq_hw.h.
 */

#ifndef AQ_MINIPORT_H
#define AQ_MINIPORT_H

#include <ndis.h>

#include "aq_hw.h"
#include "hw_atl_b0.h"

/*
 * aq_compat.h switches off three warnings for the Upstream code. The
 * Miniport layer is compiled with all warnings of level 4.
 */
#pragma warning(default: 4100)
#pragma warning(default: 4201)
#pragma warning(default: 4214)

#define AQ_POOL_TAG 'ltqA'

#define AQ_DRIVER_VERSION_MAJOR 0
#define AQ_DRIVER_VERSION_MINOR 1
#define AQ_VENDOR_DESCRIPTION "AQtion network adapter (atlantic port)"

/* Frame sizes, in bytes. Step 1 of the plan has no jumbo frames. */
#define AQ_MTU 1500U
#define AQ_ETH_HEADER 14U
#define AQ_VLAN_TAG 4U
#define AQ_MAX_FRAME (AQ_MTU + AQ_ETH_HEADER)
#define AQ_MAX_TAGGED_FRAME (AQ_MAX_FRAME + AQ_VLAN_TAG)
#define AQ_MIN_FRAME 60U

/*
 * Rings and buffers. A descriptor count must be a multiple of 8
 * (AQ_HW_TXD_MULTIPLE, AQ_HW_RXD_MULTIPLE). One buffer holds one frame.
 */
#define AQ_BUFFER_SIZE AQ_CFG_RX_FRAME_MAX
#define AQ_CHUNK_BUFFERS 32U
#define AQ_CHUNK_SIZE (AQ_CHUNK_BUFFERS * AQ_BUFFER_SIZE)

#define AQ_TX_DESC_COUNT 1024U
#define AQ_TX_CHUNKS (AQ_TX_DESC_COUNT / AQ_CHUNK_BUFFERS)

#define AQ_RX_DESC_COUNT 512U
#define AQ_RX_BUFFER_COUNT 1024U
#define AQ_RX_CHUNKS (AQ_RX_BUFFER_COUNT / AQ_CHUNK_BUFFERS)

/* The same limit as Upstream: aq_cfg.h AQ_CFG_RX_REFILL_THRES. */
#define AQ_RX_REFILL_THRESHOLD 32U

/* Below this number of free buffers, Windows must copy received frames. */
#define AQ_RX_LOW_BUFFERS 64U

/* Frames that one run of the interrupt DPC gives to Windows at most. */
#define AQ_RX_DPC_BUDGET 256U

#define AQ_SERVICE_PERIOD_MS 1000

/* Service periods with frames in the queue and no progress of the chip. */
#define AQ_TX_STALL_LIMIT 3U

#define AQ_SUPPORTED_PACKET_FILTERS \
	(NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_MULTICAST | \
	 NDIS_PACKET_TYPE_ALL_MULTICAST | NDIS_PACKET_TYPE_BROADCAST | \
	 NDIS_PACKET_TYPE_PROMISCUOUS)

/* A block of memory that the adapter can read and write (DMA). */
typedef struct _AQ_MEMORY {
	PVOID Va;
	NDIS_PHYSICAL_ADDRESS Pa;
	ULONG Length;
} AQ_MEMORY;

/* One receive buffer with the Windows objects that describe it. */
typedef struct _AQ_RX_BUFFER {
	struct _AQ_RX_BUFFER *Next;
	PUCHAR Va;
	u64 Pa;
	PMDL Mdl;
	PNET_BUFFER_LIST Nbl;
} AQ_RX_BUFFER;

/*
 * Work that runs at PASSIVE_LEVEL, at most one time in the queue.
 * State: 0 = idle, 1 = in the queue or in progress, 2 = closed.
 */
typedef struct _AQ_WORK {
	NDIS_HANDLE Item;
	LONG State;
} AQ_WORK;

/* What the driver counts. All other numbers come from the firmware. */
typedef struct _AQ_COUNTERS {
	ULONG64 RxErrors;	/* bad frames, and frames that are too long */
	ULONG64 RxDropped;	/* good frames that Windows did not get */
	ULONG64 TxDropped;	/* frames that the chip did not get */
} AQ_COUNTERS;

typedef struct _AQ_ADAPTER {
	NDIS_HANDLE MiniportHandle;
	NDIS_HANDLE InterruptHandle;
	NDIS_HANDLE DmaHandle;
	NDIS_HANDLE NblPool;
	NDIS_HANDLE ServiceTimer;
	AQ_WORK ServiceWork;
	AQ_WORK ResetWork;

	/* PCI */
	USHORT VendorId;
	USHORT DeviceId;
	UCHAR RevisionId;
	PUCHAR Mmio;
	ULONG MmioLength;
	NDIS_INTERRUPT_TYPE InterruptType;

	/*
	 * Hardware layer. HwMutex is held for each sequence of calls that
	 * starts or stops the chip or talks to its firmware.
	 */
	KMUTEX HwMutex;
	struct aq_hw_s Hw;
	struct aq_nic_cfg_s Cfg;
	const struct aq_hw_ops *HwOps;
	const struct aq_fw_ops *FwOps;
	struct aq_ring_s TxRing;
	struct aq_ring_s RxRing;
	struct aq_ring_param_s RingParam;

	/* State */
	BOOLEAN HwUp;		/* the chip moves frames; RxLock + TxLock */
	BOOLEAN IrqActive;	/* the ISR can touch the chip; interrupt lock */
	BOOLEAN Paused;		/* NDIS paused the adapter; RxLock + TxLock */
	BOOLEAN Removed;	/* the adapter was pulled out */
	LONG Busy;		/* what a pause waits for: see AqBusyRelease */
	NDIS_DEVICE_POWER_STATE PowerState;
	ULONG LinkMbps;		/* 0: no link; written with TxLock */
	BOOLEAN LinkFullDuplex;
	UCHAR PermanentAddress[ETH_ALEN];
	UCHAR CurrentAddress[ETH_ALEN];
	ULONG PacketFilter;	/* NDIS_PACKET_TYPE_ bits */
	ULONG Lookahead;
	u8 McList[AQ_HW_MULTICAST_ADDRESS_MAX][ETH_ALEN];
	ULONG McCount;

	/* Send. TxLock guards the ring and the queue. */
	NDIS_SPIN_LOCK TxLock;
	AQ_MEMORY TxDescMemory;
	AQ_MEMORY TxChunk[AQ_TX_CHUNKS];
	PUCHAR TxBufferVa[AQ_TX_DESC_COUNT];
	u64 TxBufferPa[AQ_TX_DESC_COUNT];
	PNET_BUFFER_LIST TxQueueHead;
	PNET_BUFFER_LIST TxQueueTail;
	unsigned int TxLastHead;
	ULONG TxStall;

	/* Receive. RxLock guards the ring and the buffers. */
	NDIS_SPIN_LOCK RxLock;
	AQ_MEMORY RxDescMemory;
	AQ_MEMORY RxChunk[AQ_RX_CHUNKS];
	AQ_RX_BUFFER *RxBuffers;
	AQ_RX_BUFFER *RxFree;
	ULONG RxFreeCount;
	AQ_RX_BUFFER *RxSlot[AQ_RX_DESC_COUNT];
	BOOLEAN RxDropToEop;

	AQ_COUNTERS Counters;
} AQ_ADAPTER, *PAQ_ADAPTER;

extern NDIS_HANDLE AqDriverHandle;

/* A removed adapter gets no register access. */
static __inline BOOLEAN AqIsRemoved(PAQ_ADAPTER Adapter)
{
	return (BOOLEAN)(Adapter->Removed ||
		aq_utils_obj_test(&Adapter->Hw.flags, AQ_HW_FLAG_ERR_UNPLUG));
}

/* Valid after the Hardware layer started the firmware (AqHwPrepare). */
static __inline BOOLEAN AqIsAtlantic2(PAQ_ADAPTER Adapter)
{
	return (BOOLEAN)ATL_HW_IS_CHIP_FEATURE(&Adapter->Hw, ANTIGUA);
}

static __inline VOID AqLock(PNDIS_SPIN_LOCK Lock, BOOLEAN AtDispatch)
{
	if (AtDispatch) {
		NdisDprAcquireSpinLock(Lock);
	} else {
		NdisAcquireSpinLock(Lock);
	}
}

static __inline VOID AqUnlock(PNDIS_SPIN_LOCK Lock, BOOLEAN AtDispatch)
{
	if (AtDispatch) {
		NdisDprReleaseSpinLock(Lock);
	} else {
		NdisReleaseSpinLock(Lock);
	}
}

static __inline BOOLEAN AqAtDispatch(VOID)
{
	return (BOOLEAN)(KeGetCurrentIrql() >= DISPATCH_LEVEL);
}

/* adapter.c */
MINIPORT_INITIALIZE AqInitializeEx;
MINIPORT_HALT AqHaltEx;
MINIPORT_PAUSE AqPause;
MINIPORT_RESTART AqRestart;
MINIPORT_SHUTDOWN AqShutdownEx;
MINIPORT_DEVICE_PNP_EVENT_NOTIFY AqDevicePnPEventNotify;
MINIPORT_CHECK_FOR_HANG AqCheckForHangEx;
MINIPORT_RESET AqResetEx;
NDIS_STATUS AqNicUp(PAQ_ADAPTER Adapter);
VOID AqNicDown(PAQ_ADAPTER Adapter, NDIS_STATUS SendStatus, BOOLEAN LinkDown);
VOID AqApplyFilters(PAQ_ADAPTER Adapter);
VOID AqBusyRelease(PAQ_ADAPTER Adapter, ULONG Count);
BOOLEAN AqWorkQueue(AQ_WORK *Work, NDIS_IO_WORKITEM_ROUTINE Routine,
		    PVOID Context);
VOID AqWorkDone(AQ_WORK *Work);
NDIS_STATUS AqAllocBuffers(PAQ_ADAPTER Adapter, AQ_MEMORY *Chunks,
			   ULONG ChunkCount);
VOID AqFreeBuffers(PAQ_ADAPTER Adapter, AQ_MEMORY *Chunks, ULONG ChunkCount);
NDIS_STATUS AqAllocRing(PAQ_ADAPTER Adapter, struct aq_ring_s *Ring,
			AQ_MEMORY *DescMemory, ULONG Count, ULONG DescSize,
			enum atl_ring_type Type);
VOID AqFreeRing(PAQ_ADAPTER Adapter, struct aq_ring_s *Ring,
		AQ_MEMORY *DescMemory);

/* oid.c */
MINIPORT_OID_REQUEST AqOidRequest;
MINIPORT_CANCEL_OID_REQUEST AqCancelOidRequest;
extern NDIS_OID AqSupportedOids[];
extern const ULONG AqSupportedOidsLength;

/* send.c */
MINIPORT_SEND_NET_BUFFER_LISTS AqSendNetBufferLists;
MINIPORT_CANCEL_SEND AqCancelSend;
VOID AqTxService(PAQ_ADAPTER Adapter);
VOID AqTxWatch(PAQ_ADAPTER Adapter);
VOID AqTxAbort(PAQ_ADAPTER Adapter, NDIS_STATUS Status);

/* receive.c */
MINIPORT_RETURN_NET_BUFFER_LISTS AqReturnNetBufferLists;
NDIS_STATUS AqRxAllocate(PAQ_ADAPTER Adapter);
VOID AqRxFree(PAQ_ADAPTER Adapter);
VOID AqRxRingReset(PAQ_ADAPTER Adapter);
int AqRxFill(PAQ_ADAPTER Adapter);
BOOLEAN AqReceive(PAQ_ADAPTER Adapter, ULONG Budget);

/* interrupt.c */
NDIS_STATUS AqInterruptRegister(PAQ_ADAPTER Adapter);
int AqInterruptOn(PAQ_ADAPTER Adapter);
VOID AqInterruptOff(PAQ_ADAPTER Adapter);

/* link.c */
NDIS_IO_WORKITEM_FUNCTION AqServiceWork;
NDIS_TIMER_FUNCTION AqServiceTimer;
VOID AqIndicateLinkState(PAQ_ADAPTER Adapter);
ULONG64 AqMaxLinkSpeed(PAQ_ADAPTER Adapter);

#endif /* AQ_MINIPORT_H */
