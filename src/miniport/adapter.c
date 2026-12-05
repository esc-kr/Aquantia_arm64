// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: the life of one adapter, and the start and stop of the
 * chip.
 *
 * The order of the Hardware layer calls comes from Upstream:
 *   AqHwPrepare   aq_nic.c:292 aq_nic_hw_prepare, aq_nic.c:315 aq_nic_ndev_register
 *   AqCfgStart    aq_nic.c:103 aq_nic_cfg_start,
 *                 aq_nic.c:66 aq_nic_cfg_update_num_vecs
 *   AqNicUp       aq_nic.c:421 aq_nic_init, aq_vec.c:180 aq_vec_init,
 *                 aq_nic.c:495 aq_nic_start, aq_vec.c:226 aq_vec_start
 *   AqNicDown     aq_nic.c:1427 aq_nic_stop, aq_vec.c:251 aq_vec_stop,
 *                 aq_nic.c:1467 aq_nic_deinit
 *   AqApplyFilters aq_nic.c:973 aq_nic_set_multicast_list
 */

#include "miniport.h"

static MINIPORT_PROCESS_SG_LIST AqProcessSgList;

/* Work items */

BOOLEAN AqWorkQueue(AQ_WORK *Work, NDIS_IO_WORKITEM_ROUTINE Routine,
		    PVOID Context)
{
	if (InterlockedCompareExchange(&Work->State, 1, 0) != 0)
		return FALSE;

	NdisQueueIoWorkItem(Work->Item, Routine, Context);
	return TRUE;
}

/*
 * A work routine calls this function when it is done. After the call,
 * the routine must not touch the adapter: AqWorkFree can continue, and
 * the adapter memory can go away.
 */
VOID AqWorkDone(AQ_WORK *Work)
{
	InterlockedExchange(&Work->State, 0);
}

static NDIS_STATUS AqWorkInit(PAQ_ADAPTER Adapter, AQ_WORK *Work)
{
	Work->State = 0;
	Work->Item = NdisAllocateIoWorkItem(Adapter->MiniportHandle);

	return Work->Item ? NDIS_STATUS_SUCCESS : NDIS_STATUS_RESOURCES;
}

/* Wait until the work is idle, and close it in the same step. */
static VOID AqWorkFree(AQ_WORK *Work)
{
	if (!Work->Item)
		return;

	while (InterlockedCompareExchange(&Work->State, 2, 0) != 0)
		NdisMSleep(1000);

	NdisFreeIoWorkItem(Work->Item);
	Work->Item = NULL;
}

/*
 * Busy counts what a pause must wait for:
 *   1 while the adapter is not paused (AqRestart adds it, AqPause takes
 *     it away),
 *   1 for each NET_BUFFER_LIST that Windows gave the driver to send and
 *     that the driver did not give back,
 *   1 for each NET_BUFFER_LIST that the driver indicated and that
 *     Windows did not return,
 *   1 for each call of NdisMIndicateReceiveNetBufferLists that did not
 *     return.
 * Busy becomes larger only under TxLock or the lock of a receive queue
 * while Paused is not set. So after AqPause it becomes 0 exactly one time, and the code that
 * makes it 0 completes the pause.
 *
 * This function takes Count away. The caller must not touch the adapter
 * after the call: a halt can follow the pause. The interrupt DPC and the
 * work items are not in this rule, because AqAdapterFree waits for them.
 */
VOID AqBusyRelease(PAQ_ADAPTER Adapter, ULONG Count)
{
	NDIS_HANDLE handle = Adapter->MiniportHandle;

	if (!Count)
		return;

	if (InterlockedExchangeAdd(&Adapter->Busy, -(LONG)Count) == (LONG)Count)
		NdisMPauseComplete(handle);
}

/* Memory */

static NDIS_STATUS AqAllocShared(PAQ_ADAPTER Adapter, ULONG Length,
				 AQ_MEMORY *Memory)
{
	NdisMAllocateSharedMemory(Adapter->MiniportHandle, Length, TRUE,
				  &Memory->Va, &Memory->Pa);
	if (!Memory->Va)
		return NDIS_STATUS_RESOURCES;

	Memory->Length = Length;
	NdisZeroMemory(Memory->Va, Length);
	return NDIS_STATUS_SUCCESS;
}

static VOID AqFreeShared(PAQ_ADAPTER Adapter, AQ_MEMORY *Memory)
{
	if (!Memory->Va)
		return;

	NdisMFreeSharedMemory(Adapter->MiniportHandle, Memory->Length, TRUE,
			      Memory->Va, Memory->Pa);
	Memory->Va = NULL;
}

NDIS_STATUS AqAllocBuffers(PAQ_ADAPTER Adapter, AQ_MEMORY *Chunks,
			   ULONG ChunkCount)
{
	NDIS_STATUS status;
	ULONG i;

	for (i = 0; i < ChunkCount; i++) {
		status = AqAllocShared(Adapter, AQ_CHUNK_SIZE, &Chunks[i]);
		if (status != NDIS_STATUS_SUCCESS)
			return status;
	}
	return NDIS_STATUS_SUCCESS;
}

VOID AqFreeBuffers(PAQ_ADAPTER Adapter, AQ_MEMORY *Chunks, ULONG ChunkCount)
{
	ULONG i;

	for (i = 0; i < ChunkCount; i++)
		AqFreeShared(Adapter, &Chunks[i]);
}

/*
 * ExtraBytes is memory behind the descriptors, which only the ring for
 * the send timestamps of Atlantic 1 has (ptp.c).
 */
NDIS_STATUS AqAllocRing(PAQ_ADAPTER Adapter, struct aq_ring_s *Ring,
			AQ_MEMORY *DescMemory, ULONG Index, ULONG Count,
			ULONG DescSize, ULONG ExtraBytes,
			enum atl_ring_type Type)
{
	NDIS_STATUS status;
	UINT bytes = Count * sizeof(struct aq_ring_buff_s);

	status = AqAllocShared(Adapter, Count * DescSize + ExtraBytes,
			       DescMemory);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

	Ring->buff_ring = NdisAllocateMemoryWithTagPriority(
		Adapter->MiniportHandle, bytes, AQ_POOL_TAG, NormalPoolPriority);
	if (!Ring->buff_ring)
		return NDIS_STATUS_RESOURCES;
	NdisZeroMemory(Ring->buff_ring, bytes);

	/* The Hardware layer gives this value back to aq_ptp_ring (ptp.c). */
	Ring->aq_nic = (struct aq_nic_s *)Adapter;
	Ring->dx_ring = DescMemory->Va;
	Ring->dx_ring_pa = (dma_addr_t)DescMemory->Pa.QuadPart;
	Ring->idx = Index;
	Ring->size = Count;
	Ring->dx_size = DescSize;
	Ring->frame_max = (u16)AQ_BUFFER_SIZE;
	Ring->ring_type = Type;
	return NDIS_STATUS_SUCCESS;
}

VOID AqFreeRing(PAQ_ADAPTER Adapter, struct aq_ring_s *Ring,
		AQ_MEMORY *DescMemory)
{
	if (Ring->buff_ring) {
		NdisFreeMemory(Ring->buff_ring, 0, 0);
		Ring->buff_ring = NULL;
	}
	AqFreeShared(Adapter, DescMemory);
}

static NDIS_STATUS AqTxAllocate(PAQ_ADAPTER Adapter)
{
	NDIS_STATUS status;
	ULONG chunk;
	ULONG i;

	status = AqAllocRing(Adapter, &Adapter->TxRing, &Adapter->TxDescMemory,
			     0, AQ_TX_DESC_COUNT,
			     Adapter->Cfg.aq_hw_caps->txd_size, 0, ATL_RING_TX);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

	status = AqAllocBuffers(Adapter, Adapter->TxChunk, AQ_TX_CHUNKS);
	if (status != NDIS_STATUS_SUCCESS)
		return status;

	for (chunk = 0; chunk < AQ_TX_CHUNKS; chunk++) {
		AQ_MEMORY *memory = &Adapter->TxChunk[chunk];

		for (i = 0; i < AQ_CHUNK_BUFFERS; i++) {
			ULONG index = chunk * AQ_CHUNK_BUFFERS + i;
			ULONG offset = i * AQ_BUFFER_SIZE;

			Adapter->TxBufferVa[index] = (PUCHAR)memory->Va + offset;
			Adapter->TxBufferPa[index] =
				(u64)memory->Pa.QuadPart + offset;
		}
	}
	return NDIS_STATUS_SUCCESS;
}

static VOID AqTxFree(PAQ_ADAPTER Adapter)
{
	AqFreeBuffers(Adapter, Adapter->TxChunk, AQ_TX_CHUNKS);
	AqFreeRing(Adapter, &Adapter->TxRing, &Adapter->TxDescMemory);
}

/* PCI */

static NDIS_STATUS AqReadPciIds(PAQ_ADAPTER Adapter)
{
	UCHAR header[16];
	ULONG done;

	done = NdisMGetBusData(Adapter->MiniportHandle, PCI_WHICHSPACE_CONFIG,
			       0, header, sizeof(header));
	if (done != sizeof(header))
		return NDIS_STATUS_ADAPTER_NOT_FOUND;

	Adapter->VendorId = (USHORT)(header[0] | (header[1] << 8));
	Adapter->DeviceId = (USHORT)(header[2] | (header[3] << 8));
	Adapter->RevisionId = header[8];
	return NDIS_STATUS_SUCCESS;
}

/*
 * The interrupt type for the chip. The chip has a different mode for a
 * line interrupt, for MSI and for MSI-X (hw_atl_b0.c:561
 * hw_atl_b0_hw_init), and NDIS reports only "message based". So the
 * function reads the two capabilities of the adapter: the one that is
 * switched on is the type. If the two are off, MSI-X is the type when
 * the adapter has that capability.
 */
static u32 AqIrqType(PAQ_ADAPTER Adapter)
{
	NDIS_HANDLE handle = Adapter->MiniportHandle;
	BOOLEAN msixPresent = FALSE;
	USHORT status = 0;
	UCHAR offset = 0;
	ULONG guard;

	if (Adapter->InterruptType != NDIS_CONNECT_MESSAGE_BASED)
		return AQ_HW_IRQ_INTX;

	if (NdisMGetBusData(handle, PCI_WHICHSPACE_CONFIG, 0x06, &status,
			    sizeof(status)) != sizeof(status))
		return AQ_HW_IRQ_MSI;
	if (!(status & PCI_STATUS_CAPABILITIES_LIST))
		return AQ_HW_IRQ_MSI;
	if (NdisMGetBusData(handle, PCI_WHICHSPACE_CONFIG, 0x34, &offset,
			    sizeof(offset)) != sizeof(offset))
		return AQ_HW_IRQ_MSI;

	for (guard = 0; guard < 48 && offset >= 0x40; guard++) {
		UCHAR cap[4];

		offset &= 0xFC;
		if (NdisMGetBusData(handle, PCI_WHICHSPACE_CONFIG, offset, cap,
				    sizeof(cap)) != sizeof(cap))
			break;

		if (cap[0] == PCI_CAPABILITY_ID_MSIX) {
			/* Message control, bit 15: MSI-X enable. */
			if (cap[3] & 0x80)
				return AQ_HW_IRQ_MSIX;
			msixPresent = TRUE;
		} else if (cap[0] == PCI_CAPABILITY_ID_MSI) {
			/* Message control, bit 0: MSI enable. */
			if (cap[2] & 0x01)
				return AQ_HW_IRQ_MSI;
		}
		offset = cap[1];
	}
	return msixPresent ? AQ_HW_IRQ_MSIX : AQ_HW_IRQ_MSI;
}

/* Upstream maps the first memory BAR: aq_pci_func.c, aq_pci_probe. */
static NDIS_STATUS AqMapRegisters(PAQ_ADAPTER Adapter,
				  PNDIS_RESOURCE_LIST Resources)
{
	NDIS_STATUS status;
	PVOID va = NULL;
	ULONG i;

	if (!Resources)
		return NDIS_STATUS_RESOURCE_CONFLICT;

	for (i = 0; i < Resources->Count; i++) {
		PCM_PARTIAL_RESOURCE_DESCRIPTOR desc =
			&Resources->PartialDescriptors[i];

		if (desc->Type != CmResourceTypeMemory)
			continue;
		if (!desc->u.Memory.Length)
			return NDIS_STATUS_RESOURCE_CONFLICT;

		status = NdisMMapIoSpace(&va, Adapter->MiniportHandle,
					 desc->u.Memory.Start,
					 desc->u.Memory.Length);
		if (status != NDIS_STATUS_SUCCESS)
			return status;

		Adapter->Mmio = va;
		Adapter->MmioLength = desc->u.Memory.Length;
		return NDIS_STATUS_SUCCESS;
	}
	return NDIS_STATUS_RESOURCE_CONFLICT;
}

/*
 * The driver copies each frame, so NDIS never calls this function. NDIS
 * needs the registration for NdisMAllocateSharedMemory.
 */
static VOID AqProcessSgList(PDEVICE_OBJECT DeviceObject, PVOID Reserved,
			    PSCATTER_GATHER_LIST ScatterGatherList,
			    PVOID Context)
{
	UNREFERENCED_PARAMETER(DeviceObject);
	UNREFERENCED_PARAMETER(Reserved);
	UNREFERENCED_PARAMETER(ScatterGatherList);
	UNREFERENCED_PARAMETER(Context);
}

static NDIS_STATUS AqRegisterDma(PAQ_ADAPTER Adapter)
{
	NDIS_SG_DMA_DESCRIPTION dma;

	NdisZeroMemory(&dma, sizeof(dma));
	dma.Header.Type = NDIS_OBJECT_TYPE_SG_DMA_DESCRIPTION;
	dma.Header.Revision = NDIS_SG_DMA_DESCRIPTION_REVISION_1;
	dma.Header.Size = NDIS_SIZEOF_SG_DMA_DESCRIPTION_REVISION_1;
	dma.Flags = NDIS_SG_DMA_64_BIT_ADDRESS;
	dma.MaximumPhysicalMapping = AQ_BUFFER_SIZE;
	dma.ProcessSGListHandler = AqProcessSgList;

	return NdisMRegisterScatterGatherDma(Adapter->MiniportHandle, &dma,
					     &Adapter->DmaHandle);
}

/* Configuration and start of the Hardware layer */

static NDIS_STATUS AqErrToStatus(int Err)
{
	if (!Err)
		return NDIS_STATUS_SUCCESS;
	if (Err == -ENXIO)
		return NDIS_STATUS_ADAPTER_REMOVED;
	return NDIS_STATUS_HARD_ERRORS;
}

/*
 * The number of receive queues, which is the number of interrupt
 * vectors of the chip that the driver uses. The rules are those of
 * aq_nic_cfg_update_num_vecs, with these differences: the keywords
 * *RSS and *NumRSSQueues are limits, the driver keeps no interrupt
 * message for the link state (it reads the link state one time in each
 * second), and it keeps a message for PTP only when the keyword
 * *PtpHardwareTimestamp is on.
 */
static ULONG AqQueueCount(PAQ_ADAPTER Adapter, const struct aq_hw_caps_s *Caps)
{
	ULONG count = min_t(ULONG, Caps->vecs, AQ_MAX_QUEUES);
	ULONG processors = NdisGroupActiveProcessorCount(ALL_PROCESSOR_GROUPS);

	if (!Adapter->RssKeyword ||
	    Adapter->InterruptType != NDIS_CONNECT_MESSAGE_BASED)
		return 1U;

	count = min_t(ULONG, count, Adapter->RssQueuesKeyword);
	count = min_t(ULONG, count, processors);
	count = min_t(ULONG, count, Adapter->MessageCount);
	if (AqPtpWanted(Adapter, Caps) &&
	    Adapter->MessageCount > AQ_HW_PTP_IRQS)
		count = min_t(ULONG, count,
			      Adapter->MessageCount - AQ_HW_PTP_IRQS);
	if (!count)
		return 1U;

	/* A power of 2, as the table of the chip needs it. */
	while (count & (count - 1U))
		count &= count - 1U;
	return count;
}

/*
 * No LRO and no VLAN stripping. The interrupt is registered: the number
 * of interrupt messages decides the number of receive queues.
 */
static VOID AqCfgStart(PAQ_ADAPTER Adapter, const struct aq_hw_caps_s *Caps)
{
	struct aq_nic_cfg_s *cfg = &Adapter->Cfg;
	ULONG i;

	Adapter->RxQueues = AqQueueCount(Adapter, Caps);

	cfg->aq_hw_caps = Caps;
	cfg->tcs = AQ_CFG_TCS_DEF;
	cfg->is_polling = AQ_CFG_IS_POLLING_DEF;
	cfg->itr = AQ_CFG_INTERRUPT_MODERATION_AUTO;
	cfg->tx_itr = 0;
	cfg->rx_itr = 0;
	cfg->is_rss = Adapter->RxQueues > 1U;
	cfg->num_rss_queues = Adapter->RxQueues;
	cfg->fc.req = (enum aq_fc_mode)Adapter->FlowControlKeyword;
	/* OID_PM_PARAMETERS gives the wake modes before a low power state. */
	cfg->wol = 0U;
	cfg->mtu = Adapter->MaxFrame;
	cfg->link_speed_msk = AQ_CFG_SPEED_MSK & (u32)Caps->link_speed_msk;
	cfg->is_autoneg = AQ_CFG_IS_AUTONEG_DEF;
	cfg->is_lro = false;
	/*
	 * As aq_nic.c:1670: the chip keeps a part of its frame memory for
	 * the PTP traffic class, also when the driver does not use PTP.
	 */
	cfg->is_ptp = (cfg->tcs <= AQ_HW_PTP_TC);
	cfg->rxds = AQ_RX_DESC_COUNT;
	cfg->txds = AQ_TX_DESC_COUNT;
	cfg->vecs = Adapter->RxQueues;
	cfg->tc_mode = (cfg->vecs <= 4U) ? AQ_TC_MODE_8TCS : AQ_TC_MODE_4TCS;
	cfg->link_irq_vec = 0U;
	cfg->irq_type = AqIrqType(Adapter);
	cfg->features = 0U;
	cfg->is_vlan_rx_strip = 0U;
	cfg->is_vlan_tx_insert = 0U;
	cfg->is_vlan_force_promisc = true;

	for (i = 0; i < sizeof(cfg->prio_tc_map); i++)
		cfg->prio_tc_map[i] = (u8)(cfg->tcs * i / 8U);

	/* The one send ring uses the vector 0. */
	Adapter->TxRingParam.vec_idx = 0U;
	Adapter->TxRingParam.cpu = 0U;

	AqRssStart(Adapter);
	AqOffloadToCfg(Adapter);
}

/* Soft reset, firmware interface, and the MAC address. PASSIVE_LEVEL. */
static NDIS_STATUS AqHwPrepare(PAQ_ADAPTER Adapter)
{
	u8 mac[ETH_ALEN] = { 0 };
	int err;

	err = Adapter->HwOps->hw_soft_reset(&Adapter->Hw);
	if (err)
		return AqErrToStatus(err);

	err = Adapter->HwOps->hw_prepare(&Adapter->Hw, &Adapter->FwOps);
	if (err)
		return AqErrToStatus(err);

	err = Adapter->FwOps->get_mac_permanent(&Adapter->Hw, mac);
	if (err)
		return AqErrToStatus(err);

	/*
	 * A multicast address, the zero address, and an address that starts
	 * with 00:00:00 (aq_nic.c:307 aq_nic_is_valid_ether_addr) are not
	 * valid. As Upstream does, use a random local address in that case.
	 */
	if ((mac[0] & 0x01U) || (mac[0] == 0 && mac[1] == 0 && mac[2] == 0)) {
		get_random_bytes(mac, sizeof(mac));
		mac[0] &= 0xFEU;
		mac[0] |= 0x02U;
	}

	NdisMoveMemory(Adapter->PermanentAddress, mac, ETH_ALEN);
	NdisMoveMemory(Adapter->CurrentAddress, mac, ETH_ALEN);
	return NDIS_STATUS_SUCCESS;
}

static u32 AqPacketFilterToIff(ULONG PacketFilter)
{
	u32 flags = 0U;

	if (PacketFilter & NDIS_PACKET_TYPE_PROMISCUOUS)
		flags |= AQ_IFF_PROMISC;
	if (PacketFilter & NDIS_PACKET_TYPE_ALL_MULTICAST)
		flags |= AQ_IFF_ALLMULTI | AQ_IFF_MULTICAST;
	if (PacketFilter & NDIS_PACKET_TYPE_MULTICAST)
		flags |= AQ_IFF_MULTICAST;
	if (PacketFilter & NDIS_PACKET_TYPE_BROADCAST)
		flags |= AQ_IFF_BROADCAST;
	return flags;
}

/*
 * Give the multicast list and the packet filter to the chip. The call
 * with a count of 0 is necessary: only hw_multicast_list_set clears the
 * count that hw_packet_filter_set reads. HwMutex is held.
 */
VOID AqApplyFilters(PAQ_ADAPTER Adapter)
{
	u32 flags = AqPacketFilterToIff(Adapter->PacketFilter);

	if (!Adapter->HwUp || AqIsRemoved(Adapter))
		return;

	Adapter->Cfg.is_mc_list_enabled = (flags & AQ_IFF_MULTICAST) ? 1U : 0U;
	Adapter->HwOps->hw_multicast_list_set(&Adapter->Hw, Adapter->McList,
					      Adapter->McCount);
	Adapter->HwOps->hw_packet_filter_set(&Adapter->Hw, flags);
}

/*
 * Take the send lock and the lock of each receive queue, the PTP
 * receive queue also. The send path and the receive path take one lock
 * at a time, so this order makes no deadlock.
 */
VOID AqLockAll(PAQ_ADAPTER Adapter)
{
	ULONG i;

	NdisAcquireSpinLock(&Adapter->TxLock);
	for (i = 0; i < Adapter->RxQueues; i++)
		NdisDprAcquireSpinLock(&Adapter->Rx[i].Lock);
	NdisDprAcquireSpinLock(&Adapter->Ptp.Rx.Lock);
}

VOID AqUnlockAll(PAQ_ADAPTER Adapter)
{
	ULONG i;

	NdisDprReleaseSpinLock(&Adapter->Ptp.Rx.Lock);
	for (i = Adapter->RxQueues; i--;)
		NdisDprReleaseSpinLock(&Adapter->Rx[i].Lock);
	NdisReleaseSpinLock(&Adapter->TxLock);
}

static VOID AqSetHwUp(PAQ_ADAPTER Adapter, BOOLEAN Up)
{
	AqLockAll(Adapter);
	Adapter->HwUp = Up;
	AqUnlockAll(Adapter);
}

/*
 * aq_vec_stop, aq_ptp_ring_stop and hw_stop of aq_nic_stop. HwMutex is
 * held.
 */
static VOID AqChipStop(PAQ_ADAPTER Adapter)
{
	const struct aq_hw_ops *ops = Adapter->HwOps;
	struct aq_hw_s *hw = &Adapter->Hw;
	ULONG i;

	ops->hw_ring_tx_stop(hw, &Adapter->TxRing);
	for (i = 0; i < Adapter->RxQueues; i++)
		ops->hw_ring_rx_stop(hw, &Adapter->Rx[i].Ring);
	AqPtpStop(Adapter);
	ops->hw_stop(hw);
}

/* Reset the chip and start the data path. PASSIVE_LEVEL, HwMutex held. */
NDIS_STATUS AqNicUp(PAQ_ADAPTER Adapter)
{
	const struct aq_hw_ops *ops = Adapter->HwOps;
	struct aq_hw_s *hw = &Adapter->Hw;
	u32 flags = AqPacketFilterToIff(Adapter->PacketFilter);
	ULONG i;
	int err;

	if (Adapter->HwUp)
		return NDIS_STATUS_SUCCESS;

	/* aq_nic_init */
	err = ops->hw_reset(hw);
	if (err < 0)
		goto err_exit;

	/*
	 * "Restore default settings" of aq_nic_init: no downshift and no
	 * media detect. As Upstream, the results are not used.
	 */
	if (Adapter->FwOps->set_downshift)
		(void)Adapter->FwOps->set_downshift(
			hw, (u32)Adapter->Cfg.downshift_counter);
	if (Adapter->FwOps->set_media_detect)
		(void)Adapter->FwOps->set_media_detect(
			hw, Adapter->Cfg.is_media_detect);

	err = ops->hw_init(hw, Adapter->CurrentAddress);
	if (err < 0)
		goto err_exit;

	/* hw_init of Atlantic 2 sets all hash types. */
	AqRssHashTypes(Adapter);

	/* aq_vec_init, with aq_ring.c:230 aq_ring_init */
	Adapter->TxRing.hw_head = 0U;
	Adapter->TxRing.sw_head = 0U;
	Adapter->TxRing.sw_tail = 0U;
	err = ops->hw_ring_tx_init(hw, &Adapter->TxRing, &Adapter->TxRingParam);
	if (err < 0)
		goto err_exit;

	for (i = 0; i < Adapter->RxQueues; i++) {
		AQ_RX_QUEUE *queue = &Adapter->Rx[i];

		AqRxRingReset(queue);
		err = ops->hw_ring_rx_init(hw, &queue->Ring, &queue->RingParam);
		if (err < 0)
			goto err_exit;

		NdisAcquireSpinLock(&queue->Lock);
		err = AqRxFill(queue);
		NdisReleaseSpinLock(&queue->Lock);
		if (err < 0)
			goto err_exit;
	}

	/* aq_ptp_init and aq_ptp_ring_init */
	err = AqPtpInit(Adapter);
	if (err < 0)
		goto err_exit;

	/* aq_nic_start */
	Adapter->Cfg.is_mc_list_enabled = (flags & AQ_IFF_MULTICAST) ? 1U : 0U;
	err = ops->hw_multicast_list_set(hw, Adapter->McList, Adapter->McCount);
	if (err < 0)
		goto err_stop;

	err = ops->hw_packet_filter_set(hw, flags);
	if (err < 0)
		goto err_stop;

	/* aq_vec_start */
	err = ops->hw_ring_tx_start(hw, &Adapter->TxRing);
	if (err < 0)
		goto err_stop;

	for (i = 0; i < Adapter->RxQueues; i++) {
		err = ops->hw_ring_rx_start(hw, &Adapter->Rx[i].Ring);
		if (err < 0)
			goto err_stop;
	}

	/* aq_ptp_ring_start */
	err = AqPtpStart(Adapter);
	if (err < 0)
		goto err_stop;

	err = ops->hw_start(hw);
	if (err < 0)
		goto err_stop;

	err = ops->hw_interrupt_moderation_set(hw);
	if (err)
		goto err_stop;

	AqSetHwUp(Adapter, TRUE);

	/*
	 * The PTP filter of Atlantic 1. Atlantic 2 gets its filters when the
	 * link comes up (AqPtpLinkChange).
	 */
	if (!AqIsAtlantic2(Adapter))
		AqPtpFilters(Adapter, TRUE);

	err = AqInterruptOn(Adapter);
	if (err < 0)
		AqNicDown(Adapter, NDIS_STATUS_FAILURE, FALSE);
	goto err_exit;

err_stop:
	/*
	 * aq_main.c:73, aq_ndev_open: aq_nic_stop after a failed
	 * aq_nic_start. HwUp is FALSE, so AqNicDown does not stop the chip
	 * later, and a ring that stays on can write to receive buffers
	 * that the driver released.
	 */
	if (!AqIsRemoved(Adapter))
		AqChipStop(Adapter);

err_exit:
	return AqErrToStatus(err);
}

/*
 * Stop the data path. PASSIVE_LEVEL, HwMutex held. LinkDown also tells
 * the firmware to drop the link (aq_nic_deinit).
 */
VOID AqNicDown(PAQ_ADAPTER Adapter, NDIS_STATUS SendStatus, BOOLEAN LinkDown)
{
	struct aq_hw_s *hw = &Adapter->Hw;
	BOOLEAN wasUp = Adapter->HwUp;
	ULONG i;

	/*
	 * From here the send path and the DPC leave the chip alone. The DPC
	 * switches the interrupts on only with the lock of its queue and
	 * HwUp, so it cannot switch them on after AqInterruptOff.
	 */
	AqSetHwUp(Adapter, FALSE);

	/* aq_nic_stop */
	if (wasUp)
		AqInterruptOff(Adapter);

	/* Wait for an interrupt DPC that is in progress. */
	KeFlushQueuedDpcs();

	if (wasUp && !AqIsRemoved(Adapter))
		AqChipStop(Adapter);

	AqTxAbort(Adapter, SendStatus);
	for (i = 0; i < Adapter->RxQueues; i++)
		AqRxRingReset(&Adapter->Rx[i]);
	AqPtpDown(Adapter, wasUp);
	Adapter->LinkMbps = 0U;
	Adapter->TxStall = 0U;

	/* aq_nic_deinit */
	if (wasUp && LinkDown && !AqIsRemoved(Adapter) && Adapter->FwOps &&
	    Adapter->FwOps->deinit)
		Adapter->FwOps->deinit(hw);
}

/* Attributes */

ULONG64 AqMaxLinkSpeed(PAQ_ADAPTER Adapter)
{
	u32 mask = Adapter->Cfg.link_speed_msk;

	if (mask & AQ_NIC_RATE_10G)
		return 10000000000ULL;
	if (mask & AQ_NIC_RATE_5G)
		return 5000000000ULL;
	if (mask & AQ_NIC_RATE_2G5)
		return 2500000000ULL;
	if (mask & AQ_NIC_RATE_1G)
		return 1000000000ULL;
	return 100000000ULL;
}

static NDIS_STATUS AqSetRegistrationAttributes(PAQ_ADAPTER Adapter)
{
	NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES reg;

	NdisZeroMemory(&reg, sizeof(reg));
	reg.Header.Type =
		NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
	reg.Header.Revision =
		NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_2;
	reg.Header.Size =
		NDIS_SIZEOF_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_2;
	reg.MiniportAdapterContext = Adapter;
	reg.AttributeFlags = NDIS_MINIPORT_ATTRIBUTES_HARDWARE_DEVICE |
			     NDIS_MINIPORT_ATTRIBUTES_BUS_MASTER |
			     NDIS_MINIPORT_ATTRIBUTES_SURPRISE_REMOVE_OK;
	reg.CheckForHangTimeInSeconds = 0;
	reg.InterfaceType = NdisInterfacePci;

	return NdisMSetMiniportAttributes(
		Adapter->MiniportHandle,
		(PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&reg);
}

static NDIS_STATUS AqSetGeneralAttributes(PAQ_ADAPTER Adapter)
{
	NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES gen;
	NDIS_RECEIVE_SCALE_CAPABILITIES rss;
	NDIS_PM_CAPABILITIES pm;

	AqPowerCapabilities(Adapter, &pm);

	NdisZeroMemory(&gen, sizeof(gen));
	gen.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
	gen.Header.Revision = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
	gen.Header.Size = NDIS_SIZEOF_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;

	gen.MediaType = NdisMedium802_3;
	gen.PhysicalMediumType = NdisPhysicalMedium802_3;
	gen.MtuSize = AqMtu(Adapter);
	gen.MaxXmitLinkSpeed = AqMaxLinkSpeed(Adapter);
	gen.MaxRcvLinkSpeed = AqMaxLinkSpeed(Adapter);
	gen.XmitLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
	gen.RcvLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
	gen.MediaConnectState = MediaConnectStateDisconnected;
	gen.MediaDuplexState = MediaDuplexStateUnknown;
	gen.LookaheadSize = AqMtu(Adapter);
	gen.PowerManagementCapabilitiesEx = &pm;
	gen.MacOptions = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
			 NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
			 NDIS_MAC_OPTION_NO_LOOPBACK;
	gen.SupportedPacketFilters = AQ_SUPPORTED_PACKET_FILTERS;
	gen.MaxMulticastListSize = AQ_HW_MULTICAST_ADDRESS_MAX;
	gen.MacAddressLength = ETH_ALEN;
	NdisMoveMemory(gen.PermanentMacAddress, Adapter->PermanentAddress,
		       ETH_ALEN);
	NdisMoveMemory(gen.CurrentMacAddress, Adapter->CurrentAddress, ETH_ALEN);
	gen.AccessType = NET_IF_ACCESS_BROADCAST;
	gen.DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
	gen.ConnectionType = NET_IF_CONNECTION_DEDICATED;
	gen.IfType = IF_TYPE_ETHERNET_CSMACD;
	gen.IfConnectorPresent = TRUE;
	gen.SupportedStatistics =
		NDIS_STATISTICS_XMIT_OK_SUPPORTED |
		NDIS_STATISTICS_RCV_OK_SUPPORTED |
		NDIS_STATISTICS_XMIT_ERROR_SUPPORTED |
		NDIS_STATISTICS_RCV_ERROR_SUPPORTED |
		NDIS_STATISTICS_RCV_NO_BUFFER_SUPPORTED |
		NDIS_STATISTICS_DIRECTED_FRAMES_XMIT_SUPPORTED |
		NDIS_STATISTICS_MULTICAST_FRAMES_XMIT_SUPPORTED |
		NDIS_STATISTICS_BROADCAST_FRAMES_XMIT_SUPPORTED |
		NDIS_STATISTICS_DIRECTED_FRAMES_RCV_SUPPORTED |
		NDIS_STATISTICS_MULTICAST_FRAMES_RCV_SUPPORTED |
		NDIS_STATISTICS_BROADCAST_FRAMES_RCV_SUPPORTED |
		NDIS_STATISTICS_BYTES_RCV_SUPPORTED |
		NDIS_STATISTICS_BYTES_XMIT_SUPPORTED |
		NDIS_STATISTICS_RCV_DISCARDS_SUPPORTED |
		NDIS_STATISTICS_GEN_STATISTICS_SUPPORTED;
	/* See AqFillStatistics in oid.c. */
	if (!AqIsAtlantic2(Adapter))
		gen.SupportedStatistics |=
			NDIS_STATISTICS_DIRECTED_BYTES_XMIT_SUPPORTED |
			NDIS_STATISTICS_MULTICAST_BYTES_XMIT_SUPPORTED |
			NDIS_STATISTICS_BROADCAST_BYTES_XMIT_SUPPORTED |
			NDIS_STATISTICS_DIRECTED_BYTES_RCV_SUPPORTED |
			NDIS_STATISTICS_MULTICAST_BYTES_RCV_SUPPORTED |
			NDIS_STATISTICS_BROADCAST_BYTES_RCV_SUPPORTED;
	/*
	 * The firmware 1.x interface has no flow control functions, and the
	 * link then has no pause frames (link.c, AqUpdateLink).
	 */
	gen.SupportedPauseFunctions = Adapter->FwOps->get_flow_control ?
		NdisPauseFunctionsSendAndReceive :
		NdisPauseFunctionsUnsupported;
	gen.AutoNegotiationFlags =
		NDIS_LINK_STATE_XMIT_LINK_SPEED_AUTO_NEGOTIATED |
		NDIS_LINK_STATE_RCV_LINK_SPEED_AUTO_NEGOTIATED |
		NDIS_LINK_STATE_DUPLEX_AUTO_NEGOTIATED;
	gen.SupportedOidList = AqSupportedOids;
	gen.SupportedOidListLength = AqSupportedOidsLength;

	/* The OID of RSS is the last one of the list. */
	if (AqRssCapabilities(Adapter, &rss))
		gen.RecvScaleCapabilities = &rss;
	else
		gen.SupportedOidListLength -= sizeof(NDIS_OID);

	return NdisMSetMiniportAttributes(
		Adapter->MiniportHandle,
		(PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&gen);
}

/* Free all that AqInitializeEx made. Each step tolerates "not made". */
static VOID AqAdapterFree(PAQ_ADAPTER Adapter)
{
	ULONG i;

	if (Adapter->ServiceTimer) {
		NdisCancelTimerObject(Adapter->ServiceTimer);
		/* Wait for a timer function that is in progress. */
		KeFlushQueuedDpcs();
	}
	AqWorkFree(&Adapter->ServiceWork);
	if (Adapter->ServiceTimer) {
		NdisFreeTimerObject(Adapter->ServiceTimer);
		Adapter->ServiceTimer = NULL;
	}

	KeWaitForSingleObject(&Adapter->HwMutex, Executive, KernelMode, FALSE,
			      NULL);
	if (Adapter->HwOps)
		AqNicDown(Adapter, NDIS_STATUS_SEND_ABORTED, TRUE);
	KeReleaseMutex(&Adapter->HwMutex, FALSE);

	if (Adapter->InterruptHandle) {
		NdisMDeregisterInterruptEx(Adapter->InterruptHandle);
		Adapter->InterruptHandle = NULL;
	}

	AqRxFree(Adapter);
	AqTxFree(Adapter);

	if (Adapter->DmaHandle) {
		NdisMDeregisterScatterGatherDma(Adapter->DmaHandle);
		Adapter->DmaHandle = NULL;
	}
	if (Adapter->Mmio) {
		NdisMUnmapIoSpace(Adapter->MiniportHandle, Adapter->Mmio,
				  Adapter->MmioLength);
		Adapter->Mmio = NULL;
	}

	if (Adapter->Hw.priv) {
		NdisFreeMemory(Adapter->Hw.priv, 0, 0);
		Adapter->Hw.priv = NULL;
	}

	NdisFreeSpinLock(&Adapter->TxLock);
	for (i = 0; i < AQ_MAX_QUEUES; i++)
		NdisFreeSpinLock(&Adapter->Rx[i].Lock);
	NdisFreeSpinLock(&Adapter->Ptp.Rx.Lock);
	NdisFreeMemory(Adapter, 0, 0);
}

/* NDIS entry points */

NDIS_STATUS AqInitializeEx(NDIS_HANDLE NdisMiniportHandle,
			   NDIS_HANDLE MiniportDriverContext,
			   PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters)
{
	const struct aq_hw_caps_s *caps = NULL;
	NDIS_TIMER_CHARACTERISTICS timer;
	PAQ_ADAPTER adapter;
	NDIS_STATUS status;
	ULONG i;

	UNREFERENCED_PARAMETER(MiniportDriverContext);

	adapter = NdisAllocateMemoryWithTagPriority(NdisMiniportHandle,
						    sizeof(*adapter),
						    AQ_POOL_TAG,
						    NormalPoolPriority);
	if (!adapter)
		return NDIS_STATUS_RESOURCES;

	NdisZeroMemory(adapter, sizeof(*adapter));
	adapter->MiniportHandle = NdisMiniportHandle;
	adapter->Paused = TRUE;
	adapter->PowerState = NdisDeviceStateD0;
	NdisAllocateSpinLock(&adapter->TxLock);
	for (i = 0; i < AQ_MAX_QUEUES; i++) {
		adapter->Rx[i].Adapter = adapter;
		NdisAllocateSpinLock(&adapter->Rx[i].Lock);
	}
	adapter->Ptp.Rx.Adapter = adapter;
	NdisAllocateSpinLock(&adapter->Ptp.Rx.Lock);
	KeInitializeMutex(&adapter->HwMutex, 0);

	status = AqSetRegistrationAttributes(adapter);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	AqReadSettings(adapter);

	status = AqReadPciIds(adapter);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	if (aq_pci_probe_get_hw_by_id(adapter->VendorId, adapter->DeviceId,
				      adapter->RevisionId, &adapter->HwOps,
				      &caps)) {
		adapter->HwOps = NULL;
		status = NDIS_STATUS_ADAPTER_NOT_FOUND;
		goto fail;
	}

	status = AqMapRegisters(adapter,
				MiniportInitParameters->AllocatedResources);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	/*
	 * The interrupt comes before the other resources: the number of
	 * interrupt messages decides the number of receive queues. The
	 * interrupt functions do nothing while IrqActive is not set.
	 */
	status = AqInterruptRegister(adapter);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	AqCfgStart(adapter, caps);
	adapter->Hw.mmio = adapter->Mmio;
	adapter->Hw.aq_nic_cfg = &adapter->Cfg;

	/*
	 * As aq_pci_func.c:251 aq_pci_probe: no PTP clock is selected, and
	 * the Hardware layer of Atlantic 2 gets memory for its own data.
	 */
	adapter->Hw.clk_select = -1;
	if (caps->priv_data_len) {
		adapter->Hw.priv = NdisAllocateMemoryWithTagPriority(
			NdisMiniportHandle, caps->priv_data_len, AQ_POOL_TAG,
			NormalPoolPriority);
		if (!adapter->Hw.priv) {
			status = NDIS_STATUS_RESOURCES;
			goto fail;
		}
		NdisZeroMemory(adapter->Hw.priv, caps->priv_data_len);
	}

	status = AqRegisterDma(adapter);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	status = AqTxAllocate(adapter);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	status = AqRxAllocate(adapter);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	status = AqWorkInit(adapter, &adapter->ServiceWork);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	KeWaitForSingleObject(&adapter->HwMutex, Executive, KernelMode, FALSE,
			      NULL);
	status = AqHwPrepare(adapter);
	if (status == NDIS_STATUS_SUCCESS)
		AqPtpPrepare(adapter);
	KeReleaseMutex(&adapter->HwMutex, FALSE);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	status = AqPtpAllocate(adapter);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	status = AqSetGeneralAttributes(adapter);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	status = AqSetOffloadAttributes(adapter);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	/* The facts that the first test on hardware must record. */
	pr_info("atlantic: device %04x:%04x revision %02x, firmware %x, interrupt type %u, %lu interrupt messages, %lu receive queues\n",
		adapter->VendorId, adapter->DeviceId, adapter->RevisionId,
		adapter->Hw.fw_ver_actual, adapter->Cfg.irq_type,
		adapter->MessageCount, adapter->RxQueues);
	pr_info("atlantic: PTP keyword %u, adapter can %u, on %u, vector %lu\n",
		adapter->Ptp.Keyword, adapter->Ptp.Supported, adapter->Ptp.On,
		adapter->Ptp.Vector);

	KeWaitForSingleObject(&adapter->HwMutex, Executive, KernelMode, FALSE,
			      NULL);
	status = AqNicUp(adapter);
	KeReleaseMutex(&adapter->HwMutex, FALSE);
	if (status != NDIS_STATUS_SUCCESS)
		goto fail;

	AqPtpIndicate(adapter);

	NdisZeroMemory(&timer, sizeof(timer));
	timer.Header.Type = NDIS_OBJECT_TYPE_TIMER_CHARACTERISTICS;
	timer.Header.Revision = NDIS_TIMER_CHARACTERISTICS_REVISION_1;
	timer.Header.Size = NDIS_SIZEOF_TIMER_CHARACTERISTICS_REVISION_1;
	timer.AllocationTag = AQ_POOL_TAG;
	timer.TimerFunction = AqServiceTimer;
	timer.FunctionContext = adapter;
	status = NdisAllocateTimerObject(NdisMiniportHandle, &timer,
					 &adapter->ServiceTimer);
	if (status != NDIS_STATUS_SUCCESS) {
		adapter->ServiceTimer = NULL;
		goto fail;
	}

	AqServiceTimerStart(adapter);

	return NDIS_STATUS_SUCCESS;

fail:
	AqAdapterFree(adapter);
	return status;
}

VOID AqHaltEx(NDIS_HANDLE MiniportAdapterContext, NDIS_HALT_ACTION HaltAction)
{
	PAQ_ADAPTER adapter = MiniportAdapterContext;

	if (HaltAction == NdisHaltDeviceSurpriseRemoved)
		adapter->Removed = TRUE;

	AqAdapterFree(adapter);
}

/*
 * Pause and restart do not touch the chip, so the link stays up. A
 * paused adapter completes each send with NDIS_STATUS_PAUSED and drops
 * each received frame. A list that waits for a send timestamp goes back
 * to Windows with no timestamp.
 */
NDIS_STATUS AqPause(NDIS_HANDLE MiniportAdapterContext,
		    PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters)
{
	PAQ_ADAPTER adapter = MiniportAdapterContext;

	UNREFERENCED_PARAMETER(PauseParameters);

	/* With Paused set, Busy can only become smaller. */
	AqLockAll(adapter);
	adapter->Paused = TRUE;
	AqUnlockAll(adapter);

	AqTxAbort(adapter, NDIS_STATUS_PAUSED);
	AqPtpTxFlush(adapter, FALSE);

	/*
	 * Take away the 1 of an adapter that is not paused. If Busy is
	 * then 0, the pause is complete with the return value. If not,
	 * AqBusyRelease calls NdisMPauseComplete when Busy becomes 0. Do
	 * not touch the adapter after this line.
	 */
	if (InterlockedDecrement(&adapter->Busy) == 0)
		return NDIS_STATUS_SUCCESS;

	return NDIS_STATUS_PENDING;
}

NDIS_STATUS AqRestart(NDIS_HANDLE MiniportAdapterContext,
		      PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters)
{
	PAQ_ADAPTER adapter = MiniportAdapterContext;

	UNREFERENCED_PARAMETER(RestartParameters);

	/* The 1 of an adapter that is not paused: see AqBusyRelease. */
	InterlockedIncrement(&adapter->Busy);

	AqLockAll(adapter);
	adapter->Paused = FALSE;
	AqUnlockAll(adapter);

	return NDIS_STATUS_SUCCESS;
}

/*
 * Stop the interrupts and the DMA rings, so that the chip does not
 * write to memory after the shutdown. Only register reads and writes:
 * this function can run at a high IRQL.
 */
VOID AqShutdownEx(NDIS_HANDLE MiniportAdapterContext,
		  NDIS_SHUTDOWN_ACTION ShutdownAction)
{
	PAQ_ADAPTER adapter = MiniportAdapterContext;
	ULONG i;

	UNREFERENCED_PARAMETER(ShutdownAction);

	/* The service work does not start the chip after this point. */
	adapter->ShutDown = TRUE;

	if (adapter->HwUp && !AqIsRemoved(adapter)) {
		adapter->HwOps->hw_irq_disable(&adapter->Hw, AQ_CFG_IRQ_MASK);
		for (i = 0; i < adapter->RxQueues; i++)
			(void)adapter->HwOps->hw_ring_rx_stop(
				&adapter->Hw, &adapter->Rx[i].Ring);
		(void)adapter->HwOps->hw_ring_tx_stop(&adapter->Hw,
						      &adapter->TxRing);
		AqPtpStop(adapter);
	}
}

VOID AqDevicePnPEventNotify(NDIS_HANDLE MiniportAdapterContext,
			    PNET_DEVICE_PNP_EVENT NetDevicePnPEvent)
{
	PAQ_ADAPTER adapter = MiniportAdapterContext;

	if (NetDevicePnPEvent->DevicePnPEvent ==
	    NdisDevicePnPEventSurpriseRemoved) {
		adapter->Removed = TRUE;
		aq_utils_obj_set(&adapter->Hw.flags, AQ_HW_FLAG_ERR_UNPLUG);
	}
}

/*
 * The result of a start of the chip from AqSetPower or AqRestartCheck.
 * HwMutex is held.
 *
 * After a failure, the firmware drops the link, as aq_pci_func.c:428
 * (aq_nic_deinit with link_down after a failed start), and the service
 * work starts the chip again in its next period. After AQ_START_TRIES
 * failures in a row the driver stops to try: the adapter stays down
 * until the next low power state or the next start of the driver.
 */
VOID AqStartResult(PAQ_ADAPTER Adapter, NDIS_STATUS Status)
{
	if (Status == NDIS_STATUS_SUCCESS) {
		Adapter->StartFailed = FALSE;
		Adapter->StartTries = 0U;
		return;
	}

	if (!AqIsRemoved(Adapter) && Adapter->FwOps->deinit)
		Adapter->FwOps->deinit(&Adapter->Hw);

	Adapter->StartTries++;
	Adapter->StartFailed = (BOOLEAN)(Adapter->StartTries < AQ_START_TRIES);
	pr_err("atlantic: the chip did not start, status 0x%x, try %lu of %u\n",
	       (unsigned int)Status, Adapter->StartTries, AQ_START_TRIES);
}

/*
 * TRUE when the chip must start again: the send ring did not move for
 * AQ_TX_STALL_LIMIT service periods (AqTxWatch), or a start failed
 * (AqStartResult). HwMutex is held.
 *
 * The driver has no MiniportCheckForHangEx and no MiniportResetEx:
 * Microsoft tells a new driver for NDIS 6.83 or later not to have them
 * ("Check-for-Hang and Reset operations in NDIS 6.83 and later"). The
 * service work makes the check, and it starts the chip again.
 */
static BOOLEAN AqRestartWanted(PAQ_ADAPTER Adapter)
{
	if (AqIsRemoved(Adapter) || Adapter->ShutDown ||
	    Adapter->PowerState != NdisDeviceStateD0)
		return FALSE;

	return (BOOLEAN)(Adapter->StartFailed ||
			 Adapter->TxStall >= AQ_TX_STALL_LIMIT);
}

/*
 * The service work calls this function one time in each period, at
 * PASSIVE_LEVEL with HwMutex held. It stops the chip and starts it
 * again when that is necessary. The link is then down until the service
 * work reads a new speed, so the service work sends the link state.
 */
VOID AqRestartCheck(PAQ_ADAPTER Adapter)
{
	if (!AqRestartWanted(Adapter))
		return;

	AqNicDown(Adapter, NDIS_STATUS_RESET_IN_PROGRESS, FALSE);
	AqStartResult(Adapter, AqNicUp(Adapter));
	Adapter->LinkStateDirty = TRUE;
}
