// SPDX-License-Identifier: GPL-2.0-only
/*
 * Miniport layer: receive side scaling (RSS).
 *
 * The chip calculates a hash value for each received frame, and a table
 * with 64 entries gives the receive ring for the low 6 bits of the hash
 * (hw_atl_b0.c, hw_atl_b0_hw_rss_set and hw_atl_b0_hw_rss_hash_set).
 * Each receive ring has its own interrupt vector, and the driver runs
 * the DPC of a ring on the processor that Windows gave for its entries.
 *
 * Upstream: aq_nic.c:45 aq_nic_rss_init makes the default settings, and
 * aq_nic.c:66 aq_nic_cfg_update_num_vecs makes the number of rings.
 *
 * Differences from Upstream:
 *   - Before Windows sets the RSS parameters, and after Windows switches
 *     RSS off, all entries of the table are ring 0. Upstream spreads the
 *     frames on all rings from the start.
 *   - The driver does not give the hash value of the chip to Windows.
 *     Upstream gives it to Linux, and Linux does not compare it with a
 *     hash that it calculates. Windows uses the value as the hash of the
 *     Microsoft definition, and no source proves that the chip makes
 *     that value. docs/PLAN.md has the check that is missing.
 */

#include "miniport.h"

/* The default key of Upstream: aq_nic.c:47. */
static const u8 AqRssDefaultKey[AQ_CFG_RSS_HASHKEY_SIZE] = {
	0x1e, 0xad, 0x71, 0x87, 0x65, 0xfc, 0x26, 0x7d,
	0x0d, 0x45, 0x67, 0x74, 0xcd, 0x06, 0x1a, 0x18,
	0xb6, 0xc1, 0xf0, 0xc7, 0xbb, 0x18, 0xbe, 0xf8,
	0x19, 0x13, 0x4b, 0xa9, 0xd0, 0x3e, 0xfe, 0x70,
	0x25, 0x03, 0xab, 0x50, 0x6a, 0x8b, 0x82, 0x0c
};

C_ASSERT(sizeof(((struct aq_rss_parameters *)0)->hash_secret_key) ==
	 AQ_CFG_RSS_HASHKEY_SIZE);

/* The settings of the Hardware layer before the first start. */
VOID AqRssStart(PAQ_ADAPTER Adapter)
{
	struct aq_rss_parameters *rss = &Adapter->Cfg.aq_rss;

	rss->base_cpu_number = AQ_CFG_RSS_BASE_CPU_NUM_DEF;
	rss->hash_secret_key_size = sizeof(AqRssDefaultKey);
	NdisMoveMemory(rss->hash_secret_key, AqRssDefaultKey,
		       sizeof(AqRssDefaultKey));
	rss->indirection_table_size = AQ_CFG_RSS_INDIRECTION_TABLE_MAX;
	NdisZeroMemory(rss->indirection_table, sizeof(rss->indirection_table));
}

/* The result is FALSE when the adapter has one receive ring: no RSS. */
BOOLEAN AqRssCapabilities(PAQ_ADAPTER Adapter,
			  NDIS_RECEIVE_SCALE_CAPABILITIES *Capabilities)
{
	if (Adapter->RxQueues < 2U)
		return FALSE;

	NdisZeroMemory(Capabilities, sizeof(*Capabilities));
	Capabilities->Header.Type = NDIS_OBJECT_TYPE_RSS_CAPABILITIES;
	Capabilities->Header.Revision = NDIS_RECEIVE_SCALE_CAPABILITIES_REVISION_3;
	Capabilities->Header.Size =
		NDIS_SIZEOF_RECEIVE_SCALE_CAPABILITIES_REVISION_3;
	Capabilities->CapabilitiesFlags =
		NDIS_RSS_CAPS_MESSAGE_SIGNALED_INTERRUPTS |
		NDIS_RSS_CAPS_CLASSIFICATION_AT_ISR |
		NDIS_RSS_CAPS_HASH_TYPE_TCP_IPV4 |
		NDIS_RSS_CAPS_HASH_TYPE_TCP_IPV6 |
		NdisHashFunctionToeplitz;
	if (Adapter->Cfg.irq_type == AQ_HW_IRQ_MSIX)
		Capabilities->CapabilitiesFlags |= NDIS_RSS_CAPS_USING_MSI_X |
						   NDIS_RSS_CAPS_SUPPORTS_MSI_X;
	Capabilities->NumberOfInterruptMessages = Adapter->MessageCount;
	Capabilities->NumberOfReceiveQueues = Adapter->RxQueues;
	Capabilities->NumberOfIndirectionTableEntries =
		AQ_CFG_RSS_INDIRECTION_TABLE_MAX;
	return TRUE;
}

static BOOLEAN AqSameProcessor(const PROCESSOR_NUMBER *A,
			       const PROCESSOR_NUMBER *B)
{
	return (BOOLEAN)(A->Group == B->Group && A->Number == B->Number);
}

/*
 * Give the table and the key to the chip, and the processors to the
 * interrupt code. HwMutex is held. Processors is NULL when RSS is off.
 */
static NDIS_STATUS AqRssApply(PAQ_ADAPTER Adapter,
			      const PROCESSOR_NUMBER *Processors, ULONG Used)
{
	struct aq_rss_parameters *rss = &Adapter->Cfg.aq_rss;
	int err = 0;
	ULONG q;

	for (q = 0; q < Adapter->RxQueues; q++)
		AqInterruptSetAffinity(Adapter, q,
				       (Processors && q < Used) ?
				       &Processors[q] : NULL);

	if (!Adapter->HwUp || AqIsRemoved(Adapter))
		return NDIS_STATUS_SUCCESS;

	/* hw_init gives the same values to the chip at each start. */
	err = Adapter->HwOps->hw_rss_hash_set(&Adapter->Hw, rss);
	if (err >= 0)
		err = Adapter->HwOps->hw_rss_set(&Adapter->Hw, rss);

	return (err < 0) ? NDIS_STATUS_HARD_ERRORS : NDIS_STATUS_SUCCESS;
}

/*
 * OID_GEN_RECEIVE_SCALE_PARAMETERS.
 *
 * Windows gives a table of processors. The driver gives a receive ring
 * to each different processor of the table, in the order in which they
 * come. If the table has more processors than the adapter has rings,
 * the other processors share the rings (Microsoft,
 * NDIS_RECEIVE_SCALE_PARAMETERS: the driver uses a subset of the
 * processors). A table with fewer than 64 entries is repeated, which
 * gives the same ring for each hash value: the number of entries is a
 * power of 2.
 */
NDIS_STATUS AqOidRssParameters(PAQ_ADAPTER Adapter, PVOID Buffer, ULONG Length,
			       PULONG Needed)
{
	const NDIS_RECEIVE_SCALE_PARAMETERS *parameters = Buffer;
	struct aq_rss_parameters *rss = &Adapter->Cfg.aq_rss;
	PROCESSOR_NUMBER processors[AQ_MAX_QUEUES];
	u8 table[AQ_CFG_RSS_INDIRECTION_TABLE_MAX];
	const PROCESSOR_NUMBER *entry;
	BOOLEAN newTable = FALSE;
	BOOLEAN newKey = FALSE;
	NDIS_STATUS status;
	ULONG hashInfo;
	ULONG entries;
	ULONG extra = 0;
	ULONG used = 0;
	ULONG i;
	ULONG q;

	*Needed = NDIS_SIZEOF_RECEIVE_SCALE_PARAMETERS_REVISION_1;
	if (Adapter->RxQueues < 2U)
		return NDIS_STATUS_NOT_SUPPORTED;
	if (Length < *Needed)
		return NDIS_STATUS_INVALID_LENGTH;

	hashInfo = parameters->HashInformation;

	if ((parameters->Flags & NDIS_RSS_PARAM_FLAG_DISABLE_RSS) ||
	    !NDIS_RSS_HASH_FUNC_FROM_HASH_INFO(hashInfo)) {
		AqHwLock(Adapter);
		Adapter->RssOn = FALSE;
		NdisZeroMemory(rss->indirection_table,
			       sizeof(rss->indirection_table));
		status = AqRssApply(Adapter, NULL, 0);
		AqHwUnlock(Adapter);
		return status;
	}

	if (NDIS_RSS_HASH_FUNC_FROM_HASH_INFO(hashInfo) !=
		    NdisHashFunctionToeplitz ||
	    !NDIS_RSS_HASH_TYPE_FROM_HASH_INFO(hashInfo) ||
	    (NDIS_RSS_HASH_TYPE_FROM_HASH_INFO(hashInfo) & ~AQ_RSS_HASH_TYPES))
		return NDIS_STATUS_INVALID_PARAMETER;

	if (!(parameters->Flags & NDIS_RSS_PARAM_FLAG_ITABLE_UNCHANGED)) {
		ULONG size = parameters->IndirectionTableSize;
		ULONG offset = parameters->IndirectionTableOffset;

		entries = size / sizeof(PROCESSOR_NUMBER);
		if (offset > Length || size > Length - offset ||
		    size % sizeof(PROCESSOR_NUMBER) || !entries ||
		    entries > AQ_CFG_RSS_INDIRECTION_TABLE_MAX ||
		    (entries & (entries - 1U)))
			return NDIS_STATUS_INVALID_PARAMETER;

		entry = (const PROCESSOR_NUMBER *)((const UCHAR *)Buffer +
						   offset);
		for (i = 0; i < entries; i++) {
			for (q = 0; q < used; q++) {
				if (AqSameProcessor(&processors[q], &entry[i]))
					break;
			}
			if (q == used) {
				if (used < Adapter->RxQueues) {
					processors[used] = entry[i];
					used++;
				} else {
					q = extra % Adapter->RxQueues;
					extra++;
				}
			}
			table[i] = (u8)q;
		}
		for (i = entries; i < AQ_CFG_RSS_INDIRECTION_TABLE_MAX; i++)
			table[i] = table[i % entries];
		newTable = TRUE;
	}

	if (!(parameters->Flags & NDIS_RSS_PARAM_FLAG_HASH_KEY_UNCHANGED) &&
	    parameters->HashSecretKeySize) {
		ULONG size = parameters->HashSecretKeySize;
		ULONG offset = parameters->HashSecretKeyOffset;

		if (offset > Length || size > Length - offset ||
		    size > AQ_CFG_RSS_HASHKEY_SIZE)
			return NDIS_STATUS_INVALID_PARAMETER;
		newKey = TRUE;
	}

	AqHwLock(Adapter);

	/* RSS comes on, and Windows gave no table. */
	if (!newTable && !Adapter->RssOn) {
		AqHwUnlock(Adapter);
		return NDIS_STATUS_INVALID_PARAMETER;
	}

	if (newKey) {
		/*
		 * The Hardware layer keeps the key as bytes in the order of
		 * Upstream (aq_nic.c:47), which is the order of Windows.
		 */
		NdisZeroMemory(rss->hash_secret_key,
			       sizeof(rss->hash_secret_key));
		NdisMoveMemory(rss->hash_secret_key,
			       (const UCHAR *)Buffer +
				       parameters->HashSecretKeyOffset,
			       parameters->HashSecretKeySize);
	}

	if (newTable) {
		NdisMoveMemory(rss->indirection_table, table, sizeof(table));
		status = AqRssApply(Adapter, processors, used);
	} else {
		/* The processors of the rings stay as they are. */
		status = NDIS_STATUS_SUCCESS;
		if (newKey && Adapter->HwUp && !AqIsRemoved(Adapter) &&
		    Adapter->HwOps->hw_rss_hash_set(&Adapter->Hw, rss) < 0)
			status = NDIS_STATUS_HARD_ERRORS;
	}

	if (status == NDIS_STATUS_SUCCESS)
		Adapter->RssOn = TRUE;

	AqHwUnlock(Adapter);
	return status;
}
