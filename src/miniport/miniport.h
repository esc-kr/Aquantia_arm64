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
#include "hw_atl_utils.h"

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

/*
 * Frame sizes, in bytes. A frame size is the size without the FCS and
 * without a VLAN tag, which is the meaning of the INF keyword
 * *JumboPacket. The chip takes frames of up to 16352 bytes with the FCS
 * (HW_ATL_B0_MTU_JUMBO, HW_ATL2_MTU_JUMBO), so each value fits.
 */
#define AQ_ETH_HEADER 14U
#define AQ_VLAN_TAG 4U
#define AQ_MIN_FRAME 60U
#define AQ_FRAME_STANDARD 1514U
#define AQ_FRAME_JUMBO_4K 4088U
#define AQ_FRAME_JUMBO_9K 9014U

/*
 * Large send. With the largest TCP payload and the largest headers, one
 * large frame uses 17 data descriptors and the context descriptor.
 * Upstream gives the chip up to 18 data parts for one frame of Linux
 * (the linear part and MAX_SKB_FRAGS = 17 fragments), so the Port stays
 * in the range that Upstream uses.
 */
#define AQ_LSO_MAX_PAYLOAD 32768U
#define AQ_LSO_MIN_SEGMENTS 2U
#define AQ_LSO_MAX_HEADERS (AQ_ETH_HEADER + 60U + 60U)
#define AQ_LSO_MAX_FRAME (AQ_LSO_MAX_PAYLOAD + AQ_LSO_MAX_HEADERS)

/*
 * Rings and buffers. A descriptor count must be a multiple of 8
 * (AQ_HW_TXD_MULTIPLE, AQ_HW_RXD_MULTIPLE). One buffer belongs to one
 * descriptor. A frame that is longer than one buffer uses more than one
 * descriptor.
 */
#define AQ_BUFFER_SIZE AQ_CFG_RX_FRAME_MAX
#define AQ_CHUNK_BUFFERS 32U
#define AQ_CHUNK_SIZE (AQ_CHUNK_BUFFERS * AQ_BUFFER_SIZE)

#define AQ_TX_DESC_COUNT 1024U
#define AQ_TX_CHUNKS (AQ_TX_DESC_COUNT / AQ_CHUNK_BUFFERS)

#define AQ_RX_DESC_COUNT 512U
#define AQ_RX_BUFFER_COUNT 1024U
#define AQ_RX_CHUNKS (AQ_RX_BUFFER_COUNT / AQ_CHUNK_BUFFERS)

/* The same limit as Upstream: aq_cfg.h AQ_CFG_VECS_MAX. */
#define AQ_MAX_QUEUES 8U

/* The same limit as Upstream: aq_cfg.h AQ_CFG_RX_REFILL_THRES. */
#define AQ_RX_REFILL_THRESHOLD 32U

/* Below this number of free buffers, Windows must copy received frames. */
#define AQ_RX_LOW_BUFFERS 64U

/* Frames that one run of the interrupt DPC gives to Windows at most. */
#define AQ_RX_DPC_BUDGET 256U

#define AQ_SERVICE_PERIOD_MS 1000

/*
 * PTP (ptp.c). The PTP send ring is small: a PTP message is short, and
 * the chip sends it at once. A frame waits for its send timestamp for
 * at most AQ_PTP_WAIT_PERIODS service periods.
 */
#define AQ_PTP_TX_DESC_COUNT 64U
#define AQ_PTP_TX_CHUNKS (AQ_PTP_TX_DESC_COUNT / AQ_CHUNK_BUFFERS)
#define AQ_PTP_WAIT_COUNT AQ_PTP_TX_DESC_COUNT
#define AQ_PTP_WAIT_PERIODS 2U

/* The same number as Upstream: aq_ptp.c:29 PTP_UDP_FILTERS_CNT. */
#define AQ_PTP_FILTERS 4U

/* Service periods with frames in the queue and no progress of the chip. */
#define AQ_TX_STALL_LIMIT 3U

/* Failed starts of the chip in a row, after which the driver stops to try. */
#define AQ_START_TRIES 3U

#define AQ_SUPPORTED_PACKET_FILTERS \
	(NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_MULTICAST | \
	 NDIS_PACKET_TYPE_ALL_MULTICAST | NDIS_PACKET_TYPE_BROADCAST | \
	 NDIS_PACKET_TYPE_PROMISCUOUS)

/* The hash types of RSS that the driver accepts from Windows. */
#define AQ_RSS_HASH_TYPES \
	(NDIS_HASH_IPV4 | NDIS_HASH_TCP_IPV4 | NDIS_HASH_IPV6 | \
	 NDIS_HASH_TCP_IPV6)

struct _AQ_ADAPTER;
struct _AQ_RX_QUEUE;

/* A block of memory that the adapter can read and write (DMA). */
typedef struct _AQ_MEMORY {
	PVOID Va;
	NDIS_PHYSICAL_ADDRESS Pa;
	ULONG Length;
} AQ_MEMORY;

/*
 * One receive buffer with the Windows objects that describe it. Next is
 * the link in the list of free buffers, or the next buffer of the same
 * frame.
 */
typedef struct _AQ_RX_BUFFER {
	struct _AQ_RX_BUFFER *Next;
	struct _AQ_RX_QUEUE *Queue;
	PUCHAR Va;
	u64 Pa;
	PMDL Mdl;
	PNET_BUFFER_LIST Nbl;
} AQ_RX_BUFFER;

/*
 * One receive queue: one ring of the chip with its buffers. The queue
 * with the index n uses the ring n and the interrupt vector n of the
 * chip. The PTP receive queue (AQ_PTP) has a ring and a vector of its
 * own. Lock guards all members.
 */
typedef struct _AQ_RX_QUEUE {
	struct _AQ_ADAPTER *Adapter;
	NDIS_SPIN_LOCK Lock;
	struct aq_ring_s Ring;
	struct aq_ring_param_s RingParam;
	AQ_MEMORY DescMemory;
	AQ_MEMORY Chunk[AQ_RX_CHUNKS];
	AQ_RX_BUFFER *Buffers;
	AQ_RX_BUFFER *Free;
	ULONG FreeCount;
	AQ_RX_BUFFER *Slot[AQ_RX_DESC_COUNT];

	/* The frame of which the chip gave only the first buffers. */
	AQ_RX_BUFFER *FrameHead;
	AQ_RX_BUFFER *FrameTail;
	ULONG FrameLength;
	BOOLEAN FrameBad;
	struct aq_ring_buff_s FrameFirst;

	/* RSS: where the DPC of this queue must run. Interrupt lock. */
	BOOLEAN HasProcessor;
	GROUP_AFFINITY Affinity;

	/* The PTP ring: the chip puts a timestamp after each frame. */
	BOOLEAN Ptp;
} AQ_RX_QUEUE;

/* A list of NET_BUFFER_LISTs that the driver gives back to Windows. */
typedef struct _AQ_NBL_LIST {
	PNET_BUFFER_LIST Head;
	PNET_BUFFER_LIST Tail;
	ULONG Count;
} AQ_NBL_LIST;

/* What Windows asks for the frames of one NET_BUFFER_LIST. */
typedef struct _AQ_TX_INFO {
	NDIS_STATUS Status;	/* not success: do not send the frames */
	BOOLEAN Lso;
	BOOLEAN Ipv6;		/* large send: the IP version */
	ULONG Mss;
	ULONG TcpOffset;	/* large send: the start of the TCP header */
	BOOLEAN IpCso;
	BOOLEAN TcpCso;
	BOOLEAN UdpCso;
} AQ_TX_INFO;

/* A send ring with the buffers of its descriptors. */
typedef struct _AQ_TX_TARGET {
	struct aq_ring_s *Ring;
	PUCHAR *BufferVa;
	u64 *BufferPa;
	BOOLEAN Ptp;		/* the PTP send ring */
} AQ_TX_TARGET;

/*
 * A frame in the PTP send ring that has no send timestamp yet. Nbl is
 * the list that waits for the timestamp. It is NULL when the wait of
 * the list is over, or when the frame is not the first frame of its
 * list.
 */
typedef struct _AQ_PTP_WAIT {
	PNET_BUFFER_LIST Nbl;
	ULONG Tick;		/* AQ_PTP.Tick when the frame went to the ring */
} AQ_PTP_WAIT;

/*
 * PTP: the hardware timestamps of NDIS packet timestamping. The members
 * that follow On are in use only when On is set.
 */
typedef struct _AQ_PTP {
	BOOLEAN Keyword;	/* *PtpHardwareTimestamp */
	BOOLEAN Supported;	/* the adapter can make timestamps */
	BOOLEAN On;		/* Supported and Keyword; fixed after the start */
	ULONG Vector;		/* the vector of the chip for the PTP rings */

	/*
	 * Delays of the chip in ns, for each link speed and for this link.
	 * TxLock guards OffsetEgress, and Rx.Lock guards OffsetIngress.
	 */
	struct hw_atl_ptp_offset Offsets;
	LONG OffsetEgress;
	LONG OffsetIngress;

	/* Send. TxLock guards these members. */
	struct aq_ring_s TxRing;
	AQ_MEMORY TxDescMemory;
	AQ_MEMORY TxChunk[AQ_PTP_TX_CHUNKS];
	PUCHAR TxBufferVa[AQ_PTP_TX_DESC_COUNT];
	u64 TxBufferPa[AQ_PTP_TX_DESC_COUNT];
	AQ_PTP_WAIT Wait[AQ_PTP_WAIT_COUNT];	/* in the order of the sends */
	ULONG WaitHead;
	ULONG WaitCount;
	ULONG Tick;		/* counts the service periods */

	/* Atlantic 1: the ring in which the chip gives the send timestamps. */
	struct aq_ring_s HwtsRing;
	AQ_MEMORY HwtsMemory;

	/*
	 * Receive: the frames that the filters select. Rx.RingParam has
	 * the vector of all PTP rings. HwMutex guards UdpFilter.
	 */
	AQ_RX_QUEUE Rx;
	struct aq_rx_filter_l3l4 UdpFilter[AQ_PTP_FILTERS];
} AQ_PTP;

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

/* The offloads that are on. OID_TCP_OFFLOAD_PARAMETERS changes them. */
typedef struct _AQ_OFFLOAD {
	BOOLEAN TxIp4;
	BOOLEAN TxTcp4;
	BOOLEAN TxUdp4;
	BOOLEAN TxTcp6;
	BOOLEAN TxUdp6;
	BOOLEAN RxIp4;
	BOOLEAN RxTcp4;
	BOOLEAN RxUdp4;
	BOOLEAN RxTcp6;
	BOOLEAN RxUdp6;
	BOOLEAN Lso4;
	BOOLEAN Lso6;
} AQ_OFFLOAD;

typedef struct _AQ_ADAPTER {
	NDIS_HANDLE MiniportHandle;
	NDIS_HANDLE InterruptHandle;
	NDIS_HANDLE DmaHandle;
	NDIS_HANDLE NblPool;
	NDIS_HANDLE ServiceTimer;
	AQ_WORK ServiceWork;

	/* PCI */
	USHORT VendorId;
	USHORT DeviceId;
	UCHAR RevisionId;
	PUCHAR Mmio;
	ULONG MmioLength;
	NDIS_INTERRUPT_TYPE InterruptType;
	ULONG MessageCount;	/* interrupt messages in the resource list */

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
	struct aq_ring_param_s TxRingParam;

	/* Settings from the registry (the keywords of the INF) */
	ULONG MaxFrame;		/* *JumboPacket */
	BOOLEAN RssKeyword;	/* *RSS */
	ULONG RssQueuesKeyword;	/* *NumRssQueues */
	ULONG FlowControlKeyword;	/* *FlowControl, as AQ_NIC_FC_* */
	AQ_OFFLOAD OffloadDefault;

	/* State */
	BOOLEAN HwUp;		/* the chip moves frames; all locks */
	BOOLEAN IrqActive;	/* the ISR can touch the chip; interrupt lock */
	BOOLEAN Paused;		/* NDIS paused the adapter; all locks */
	BOOLEAN Removed;	/* the adapter was pulled out */
	LONG Busy;		/* what a pause waits for: see AqBusyRelease */
	NDIS_DEVICE_POWER_STATE PowerState;
	BOOLEAN StartFailed;	/* the service work must start the chip; HwMutex */
	ULONG StartTries;	/* failed starts in a row; HwMutex */
	BOOLEAN ShutDown;	/* AqShutdownEx ran: no more start of the chip */
	BOOLEAN LinkStateDirty;	/* the service work must send the link state; HwMutex */
	ULONG LinkMbps;		/* 0: no link; written with TxLock */
	BOOLEAN LinkFullDuplex;
	ULONG LinkPause;	/* AQ_NIC_FC_*, the result of the link */
	UCHAR PermanentAddress[ETH_ALEN];
	UCHAR CurrentAddress[ETH_ALEN];
	ULONG PacketFilter;	/* NDIS_PACKET_TYPE_ bits */
	ULONG Lookahead;
	/* Windows set the encapsulation: receive checksum results are on. */
	BOOLEAN EncapIp4;
	BOOLEAN EncapIp6;
	u8 McList[AQ_HW_MULTICAST_ADDRESS_MAX][ETH_ALEN];
	ULONG McCount;
	AQ_OFFLOAD Offload;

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

	/* Receive */
	ULONG RxQueues;		/* 1, 2, 4 or 8; fixed after the start */
	AQ_RX_QUEUE Rx[AQ_MAX_QUEUES];

	/* RSS, as Windows set it with OID_GEN_RECEIVE_SCALE_PARAMETERS */
	BOOLEAN RssOn;
	ULONG RssHashTypes;	/* NDIS_HASH_*, the last request of Windows */
	BOOLEAN RssHaveTable;	/* Windows gave a table */
	u8 RssTable[AQ_CFG_RSS_INDIRECTION_TABLE_MAX];
	PROCESSOR_NUMBER RssProcessors[AQ_MAX_QUEUES];
	ULONG RssUsed;		/* processors in RssProcessors */

	AQ_PTP Ptp;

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

/* The largest frame on the wire without the FCS: with a VLAN tag. */
static __inline ULONG AqMaxWireFrame(PAQ_ADAPTER Adapter)
{
	return Adapter->MaxFrame + AQ_VLAN_TAG;
}

static __inline ULONG AqMtu(PAQ_ADAPTER Adapter)
{
	return Adapter->MaxFrame - AQ_ETH_HEADER;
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

static __inline VOID AqListAppend(AQ_NBL_LIST *List, PNET_BUFFER_LIST Nbl)
{
	NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;
	if (List->Tail)
		NET_BUFFER_LIST_NEXT_NBL(List->Tail) = Nbl;
	else
		List->Head = Nbl;
	List->Tail = Nbl;
	List->Count++;
}

/*
 * Two things can keep a send list with the driver: the list is in the
 * send queue, and the list waits for the send timestamp of its first
 * frame (ptp.c). The list goes back to Windows when the two are gone.
 * TxLock guards the value.
 */
#define AQ_TX_HOLD(Nbl) \
	(*(ULONG_PTR *)&NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[1])
#define AQ_TX_HOLD_QUEUE ((ULONG_PTR)1)
#define AQ_TX_HOLD_STAMP ((ULONG_PTR)2)

/* Take one of the two away. TRUE: the list can go back to Windows. */
static __inline BOOLEAN AqTxRelease(PNET_BUFFER_LIST Nbl, ULONG_PTR Hold)
{
	AQ_TX_HOLD(Nbl) &= ~Hold;
	return (BOOLEAN)(AQ_TX_HOLD(Nbl) == 0);
}

/* adapter.c */
MINIPORT_INITIALIZE AqInitializeEx;
MINIPORT_HALT AqHaltEx;
MINIPORT_PAUSE AqPause;
MINIPORT_RESTART AqRestart;
MINIPORT_SHUTDOWN AqShutdownEx;
MINIPORT_DEVICE_PNP_EVENT_NOTIFY AqDevicePnPEventNotify;
NDIS_STATUS AqNicUp(PAQ_ADAPTER Adapter);
VOID AqStartResult(PAQ_ADAPTER Adapter, NDIS_STATUS Status);
VOID AqRestartCheck(PAQ_ADAPTER Adapter);
VOID AqNicDown(PAQ_ADAPTER Adapter, NDIS_STATUS SendStatus, BOOLEAN LinkDown);
VOID AqApplyFilters(PAQ_ADAPTER Adapter);
VOID AqBusyRelease(PAQ_ADAPTER Adapter, ULONG Count);
VOID AqLockAll(PAQ_ADAPTER Adapter);
VOID AqUnlockAll(PAQ_ADAPTER Adapter);
BOOLEAN AqWorkQueue(AQ_WORK *Work, NDIS_IO_WORKITEM_ROUTINE Routine,
		    PVOID Context);
VOID AqWorkDone(AQ_WORK *Work);
NDIS_STATUS AqAllocBuffers(PAQ_ADAPTER Adapter, AQ_MEMORY *Chunks,
			   ULONG ChunkCount);
VOID AqFreeBuffers(PAQ_ADAPTER Adapter, AQ_MEMORY *Chunks, ULONG ChunkCount);
NDIS_STATUS AqAllocRing(PAQ_ADAPTER Adapter, struct aq_ring_s *Ring,
			AQ_MEMORY *DescMemory, ULONG Index, ULONG Count,
			ULONG DescSize, ULONG ExtraBytes,
			enum atl_ring_type Type);
VOID AqFreeRing(PAQ_ADAPTER Adapter, struct aq_ring_s *Ring,
		AQ_MEMORY *DescMemory);

/* oid.c */
MINIPORT_OID_REQUEST AqOidRequest;
MINIPORT_CANCEL_OID_REQUEST AqCancelOidRequest;
extern NDIS_OID AqSupportedOids[];
extern const ULONG AqSupportedOidsLength;
VOID AqHwLock(PAQ_ADAPTER Adapter);
VOID AqHwUnlock(PAQ_ADAPTER Adapter);

/* offload.c */
VOID AqReadSettings(PAQ_ADAPTER Adapter);
NDIS_STATUS AqSetOffloadAttributes(PAQ_ADAPTER Adapter);
VOID AqOffloadToCfg(PAQ_ADAPTER Adapter);
NDIS_STATUS AqOidOffloadParameters(PAQ_ADAPTER Adapter, PVOID Buffer,
				   ULONG Length, PULONG Needed);
NDIS_STATUS AqOidOffloadEncapsulation(PAQ_ADAPTER Adapter, PVOID Buffer,
				      ULONG Length, PULONG Needed);

/* rss.c */
VOID AqRssStart(PAQ_ADAPTER Adapter);
VOID AqRssHashTypes(PAQ_ADAPTER Adapter);
BOOLEAN AqRssCapabilities(PAQ_ADAPTER Adapter,
			  NDIS_RECEIVE_SCALE_CAPABILITIES *Capabilities);
NDIS_STATUS AqOidRssParameters(PAQ_ADAPTER Adapter, PVOID Buffer, ULONG Length,
			       PULONG Needed);

/* send.c */
MINIPORT_SEND_NET_BUFFER_LISTS AqSendNetBufferLists;
MINIPORT_CANCEL_SEND AqCancelSend;
VOID AqTxService(PAQ_ADAPTER Adapter);
VOID AqTxWatch(PAQ_ADAPTER Adapter);
VOID AqTxAbort(PAQ_ADAPTER Adapter, NDIS_STATUS Status);
VOID AqTxComplete(PAQ_ADAPTER Adapter, AQ_NBL_LIST *List, BOOLEAN AtDispatch);
NDIS_STATUS AqTxFrame(PAQ_ADAPTER Adapter, const AQ_TX_TARGET *Target,
		      PNET_BUFFER Nb, const AQ_TX_INFO *Info);

/* receive.c */
MINIPORT_RETURN_NET_BUFFER_LISTS AqReturnNetBufferLists;
NDIS_STATUS AqRxAllocate(PAQ_ADAPTER Adapter);
VOID AqRxFree(PAQ_ADAPTER Adapter);
NDIS_STATUS AqRxQueueAllocate(PAQ_ADAPTER Adapter, AQ_RX_QUEUE *Queue,
			      ULONG Index, ULONG Vector);
VOID AqRxQueueFree(PAQ_ADAPTER Adapter, AQ_RX_QUEUE *Queue);
VOID AqRxRingReset(AQ_RX_QUEUE *Queue);
int AqRxFill(AQ_RX_QUEUE *Queue);
BOOLEAN AqReceive(AQ_RX_QUEUE *Queue, ULONG Budget);

/* interrupt.c */
NDIS_STATUS AqInterruptRegister(PAQ_ADAPTER Adapter);
int AqInterruptOn(PAQ_ADAPTER Adapter);
VOID AqInterruptOff(PAQ_ADAPTER Adapter);
VOID AqInterruptSetAffinity(PAQ_ADAPTER Adapter, ULONG Queue,
			    const PROCESSOR_NUMBER *Processor);

/* power.c */
VOID AqPowerCapabilities(PAQ_ADAPTER Adapter,
			 NDIS_PM_CAPABILITIES *Capabilities);
NDIS_STATUS AqOidPmParameters(PAQ_ADAPTER Adapter, PVOID Buffer, ULONG Length,
			      PULONG Needed);
NDIS_STATUS AqSetPower(PAQ_ADAPTER Adapter, NDIS_DEVICE_POWER_STATE State);

/* link.c */
NDIS_IO_WORKITEM_FUNCTION AqServiceWork;
NDIS_TIMER_FUNCTION AqServiceTimer;
VOID AqServiceTimerStart(PAQ_ADAPTER Adapter);
NDIS_SUPPORTED_PAUSE_FUNCTIONS AqPauseFunctions(ULONG FlowControl);
NDIS_STATUS AqOidLinkParameters(PAQ_ADAPTER Adapter, PVOID Buffer,
				ULONG Length, PULONG Needed);
ULONG64 AqMaxLinkSpeed(PAQ_ADAPTER Adapter);

/* ptp.c */
BOOLEAN AqPtpWanted(PAQ_ADAPTER Adapter, const struct aq_hw_caps_s *Caps);
VOID AqPtpPrepare(PAQ_ADAPTER Adapter);
NDIS_STATUS AqPtpAllocate(PAQ_ADAPTER Adapter);
VOID AqPtpFree(PAQ_ADAPTER Adapter);
VOID AqPtpIndicate(PAQ_ADAPTER Adapter);
int AqPtpInit(PAQ_ADAPTER Adapter);
int AqPtpStart(PAQ_ADAPTER Adapter);
VOID AqPtpStop(PAQ_ADAPTER Adapter);
VOID AqPtpDown(PAQ_ADAPTER Adapter, BOOLEAN WasUp);
VOID AqPtpFilters(PAQ_ADAPTER Adapter, BOOLEAN Enable);
VOID AqPtpLinkChange(PAQ_ADAPTER Adapter, ULONG Mbps, BOOLEAN FullDuplex);
BOOLEAN AqPtpIsPtpFrame(PNET_BUFFER Nb);
VOID AqPtpStamp(PNET_BUFFER_LIST Nbl, ULONG64 Timestamp);
NDIS_STATUS AqPtpTxSend(PAQ_ADAPTER Adapter, PNET_BUFFER_LIST Nbl,
			PNET_BUFFER Nb, const AQ_TX_INFO *Info,
			AQ_NBL_LIST *Done);
VOID AqPtpTxService(PAQ_ADAPTER Adapter);
VOID AqPtpTxWatch(PAQ_ADAPTER Adapter);
VOID AqPtpTxFlush(PAQ_ADAPTER Adapter, BOOLEAN Reset);
ULONG AqPtpRxTimestamp(PAQ_ADAPTER Adapter, PUCHAR Frame, ULONG Length,
		       PULONG64 Timestamp);
NDIS_STATUS AqOidCrossTimestamp(PAQ_ADAPTER Adapter, PVOID Buffer,
				ULONG Length, PULONG Needed);

#endif /* AQ_MINIPORT_H */
