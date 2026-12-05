/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * What the Hardware layer needs from the operating system, and the names
 * from the Linux kernel that the Upstream code uses.
 *
 * This is the only file of src/hw that tools/port.py does not make, and
 * the only file of the Hardware layer that includes a Windows header.
 * It includes no NDIS header.
 */

#ifndef AQ_COMPAT_H
#define AQ_COMPAT_H

#include <stddef.h>
#include <wdm.h>

/*
 * ws2def.h gives IPPROTO_ICMP, IPPROTO_TCP, IPPROTO_UDP and IPPROTO_SCTP
 * with the values of Linux (include/uapi/linux/in.h). NDIS includes the
 * same header, so the names cannot be macros here.
 */
#include <ws2def.h>

/*
 * Three warnings of level 4 are off in the Hardware layer, because they
 * report the style of the Upstream code and not an error:
 *   C4100  a function does not use one of its parameters
 *   C4201  a struct or union has no name
 *   C4214  a bit field has a type other than int
 * The Windows headers switch off C4201 and C4214 for their own structures.
 */
#pragma warning(disable: 4100)
#pragma warning(disable: 4201)
#pragma warning(disable: 4214)

/* Types */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned __int64 u64;
typedef signed char s8;
typedef short s16;
typedef int s32;
typedef __int64 s64;
typedef unsigned __int64 uint64_t;

typedef u16 __le16;
typedef u32 __le32;
typedef u64 __le64;
typedef u16 __be16;
typedef u32 __be32;
typedef u64 __be64;
typedef u64 dma_addr_t;

typedef _Bool bool;
#define true 1
#define false 0

#define __iomem

#define U32_MAX 0xFFFFFFFFU
#define U64_MAX 0xFFFFFFFFFFFFFFFFULL

#define ETH_ALEN 6
#define ETH_P_8021Q 0x8100
#define ETH_P_8021AD 0x88A8
#define ETH_P_1588 0x88F7

/* The Ethernet header, as in the Linux file include/uapi/linux/if_ether.h. */
#pragma pack(push, 1)
struct ethhdr {
	unsigned char h_dest[ETH_ALEN];
	unsigned char h_source[ETH_ALEN];
	__be16 h_proto;
};
#pragma pack(pop)

/* Nanoseconds in one second. Linux gives it the type long, which has 64 bits. */
#define NSEC_PER_SEC 1000000000LL

/*
 * Build checks. The Linux macro BUILD_BUG_ON_MSG stops the build when the
 * condition is true. Here an array with a negative size does that. The
 * second macro has the value 0, for use in an expression.
 */

#define BUILD_BUG_ON_MSG(cond, msg) ((void)sizeof(char[(cond) ? -1 : 1]))
#define AQ_BUILD_BUG_ON_ZERO(cond) (sizeof(char[(cond) ? -1 : 1]) - 1U)

/* A check outside of a function: the build stops when cond is false. */
#define AQ_STATIC_ASSERT(cond) C_ASSERT(cond)

/* Small helpers */

#define BIT(nr) (1U << (nr))
#define ALIGN(x, a) (((x) + ((a) - 1U)) & ~((a) - 1U))
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#define min_t(type, x, y) (((type)(x) < (type)(y)) ? (type)(x) : (type)(y))
#define max_t(type, x, y) (((type)(x) > (type)(y)) ? (type)(x) : (type)(y))
#define likely(x) (x)
#define unlikely(x) (x)
#define le16_to_cpu(x) (x)
#define __swab32(x) RtlUlongByteSwap(x)

/*
 * Byte order. Windows runs little-endian on x64 and on ARM64, so a
 * little-endian value needs no change and a big-endian value is swapped.
 */
#define le32_to_cpu(x) (x)
#define le64_to_cpu(x) (x)
#define be32_to_cpu(x) RtlUlongByteSwap(x)
#define be64_to_cpu(x) RtlUlonglongByteSwap(x)
#define htons(x) RtlUshortByteSwap(x)

/*
 * One read or one write that the compiler does not remove, join or move,
 * as the Linux macros in include/asm-generic/rwonce.h do.
 */
#define READ_ONCE(x) (*(const volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, val) \
	do { \
		*(volatile __typeof__(x) *)&(x) = (val); \
	} while (0)

/*
 * Memory barriers for memory that the adapter reads and writes. Linux
 * wmb orders writes before a register write that starts the adapter, and
 * dma_rmb orders reads of a descriptor. KeMemoryBarrier orders all reads
 * and writes, which also gives the two orders.
 */
#define wmb() KeMemoryBarrier()
#define dma_rmb() KeMemoryBarrier()

/* 64-bit division, as in the Linux file include/linux/math64.h. */
static __inline u64 div_u64_rem(u64 dividend, u32 divisor, u32 *remainder)
{
	*remainder = (u32)(dividend % divisor);
	return dividend / divisor;
}

static __inline u64 div_u64(u64 dividend, u32 divisor)
{
	return dividend / divisor;
}

static __inline u64 div64_u64(u64 dividend, u64 divisor)
{
	return dividend / divisor;
}

static __inline u64 mul_u32_u32(u32 a, u32 b)
{
	return (u64)a * b;
}

/* The number of bits that are set in a byte. */
static __inline unsigned int hweight8(u8 value)
{
	unsigned int count = 0U;

	for (; value; value >>= 1)
		count += value & 1U;
	return count;
}

static __inline void ether_addr_copy(u8 *dst, const u8 *src)
{
	RtlCopyMemory(dst, src, ETH_ALEN);
}

/* Error numbers. The Hardware layer returns 0 or a negative error number. */

#ifndef EIO
#define EIO 5
#endif
#ifndef ENXIO
#define ENXIO 6
#endif
#ifndef ENOMEM
#define ENOMEM 12
#endif
#ifndef EBUSY
#define EBUSY 16
#endif
#ifndef ENODEV
#define ENODEV 19
#endif
#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef ENOSPC
#define ENOSPC 28
#endif
#ifndef EBADRQC
#define EBADRQC 56
#endif
#ifndef ETIME
#define ETIME 62
#endif
#ifndef EOPNOTSUPP
#define EOPNOTSUPP 95
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif
#ifndef ENOTSUPP
#define ENOTSUPP 524
#endif

/*
 * Linux network device flags that the Upstream code names (IFF_PROMISC
 * and the others), with their Linux values. The Miniport layer changes
 * the Windows packet filter bits to these. The names have the prefix
 * AQ_ because the Windows header ws2ipdef.h gives IFF_BROADCAST and
 * IFF_MULTICAST other values.
 */

#define AQ_IFF_BROADCAST 0x0002U
#define AQ_IFF_PROMISC 0x0100U
#define AQ_IFF_ALLMULTI 0x0200U
#define AQ_IFF_MULTICAST 0x1000U
#define AQ_IFF_UNICAST_FLT 0x20000U

/*
 * Linux feature bits that the Upstream capability tables name. The values
 * are only for this driver; the Hardware layer compares them with
 * aq_nic_cfg_s.features, which the Miniport layer sets.
 */

#define NETIF_F_SG (1ULL << 0)
#define NETIF_F_HW_CSUM (1ULL << 1)
#define NETIF_F_RXCSUM (1ULL << 2)
#define NETIF_F_RXHASH (1ULL << 3)
#define NETIF_F_TSO (1ULL << 4)
#define NETIF_F_TSO6 (1ULL << 5)
#define NETIF_F_LRO (1ULL << 6)
#define NETIF_F_NTUPLE (1ULL << 7)
#define NETIF_F_HW_VLAN_CTAG_FILTER (1ULL << 8)
#define NETIF_F_HW_VLAN_CTAG_RX (1ULL << 9)
#define NETIF_F_HW_VLAN_CTAG_TX (1ULL << 10)
#define NETIF_F_GSO_UDP_L4 (1ULL << 11)
#define NETIF_F_GSO_PARTIAL (1ULL << 12)
#define NETIF_F_HW_TC (1ULL << 13)

/*
 * The wake modes of Linux that Upstream uses, with the Linux values
 * (include/uapi/linux/ethtool.h). The Miniport layer sets them in
 * aq_nic_cfg_s.wol.
 */

#define WAKE_PHY (1 << 0)
#define WAKE_MAGIC (1 << 5)

/* Atomic flags */

typedef struct {
	volatile LONG counter;
} atomic_t;

static __inline int atomic_read(const atomic_t *v)
{
	return (int)v->counter;
}

static __inline void atomic_inc(atomic_t *v)
{
	InterlockedIncrement(&v->counter);
}

/* The three functions of the Upstream file aq_utils.h. */

static __inline void aq_utils_obj_set(atomic_t *flags, u32 mask)
{
	InterlockedOr(&flags->counter, (LONG)mask);
}

static __inline void aq_utils_obj_clear(atomic_t *flags, u32 mask)
{
	InterlockedAnd(&flags->counter, (LONG)~mask);
}

static __inline bool aq_utils_obj_test(atomic_t *flags, u32 mask)
{
	return ((u32)flags->counter & mask) != 0U;
}

/* Register access */

static __inline u32 readl(const u8 *addr)
{
	return READ_REGISTER_ULONG((PULONG)addr);
}

static __inline void writel(u32 value, u8 *addr)
{
	WRITE_REGISTER_ULONG((PULONG)addr, value);
}

static __inline u64 lo_hi_readq(const u8 *addr)
{
	u32 low = readl(addr);
	u32 high = readl(addr + 4);

	return low | ((u64)high << 32);
}

static __inline void lo_hi_writeq(u64 value, u8 *addr)
{
	writel((u32)value, addr);
	writel((u32)(value >> 32), addr + 4);
}

static __inline u64 readq(const u8 *addr)
{
	return READ_REGISTER_ULONG64((PULONG64)addr);
}

static __inline void writeq(u64 value, u8 *addr)
{
	WRITE_REGISTER_ULONG64((PULONG64)addr, value);
}

/*
 * Waits. Linux udelay and mdelay keep the processor busy. Here a wait of
 * 1 ms or more lets the thread sleep when the caller is below
 * DISPATCH_LEVEL, and keeps the processor busy in steps of 50 us in all
 * other cases. A sleep can be longer than the time that was asked for.
 */

static __inline void udelay(u32 usec)
{
	if (usec >= 1000U && KeGetCurrentIrql() < DISPATCH_LEVEL) {
		LARGE_INTEGER interval;

		interval.QuadPart = -10LL * (LONGLONG)usec;
		KeDelayExecutionThread(KernelMode, FALSE, &interval);
		return;
	}

	while (usec > 50U) {
		KeStallExecutionProcessor(50U);
		usec -= 50U;
	}
	if (usec)
		KeStallExecutionProcessor(usec);
}

static __inline void mdelay(u32 msec)
{
	udelay(msec * 1000U);
}

/*
 * The Linux macro readx_poll_timeout_atomic gives a value. The Microsoft
 * compiler has no statement that gives a value, so this macro writes the
 * result to its first argument: 0, or -ETIMEDOUT when the condition is
 * still false after the last read.
 */

#define aq_readx_poll_timeout_atomic(err, op, arg, val, cond, sleep_us, timeout_us) \
	do { \
		u64 aq_poll_left_ = (timeout_us); \
		for (;;) { \
			(val) = op(arg); \
			if (cond) \
				break; \
			if (aq_poll_left_ < (sleep_us)) \
				break; \
			udelay(sleep_us); \
			aq_poll_left_ -= (sleep_us); \
		} \
		(err) = (cond) ? 0 : -ETIMEDOUT; \
	} while (0)

/* The same, for the places where Upstream does not use the result. */

#define aq_readx_poll_timeout_atomic_void(op, arg, val, cond, sleep_us, timeout_us) \
	do { \
		int aq_poll_err_; \
		aq_readx_poll_timeout_atomic(aq_poll_err_, op, arg, val, cond, \
					     sleep_us, timeout_us); \
		(void)aq_poll_err_; \
	} while (0)

/*
 * Bytes for the MAC address that the Hardware layer makes when the adapter
 * has no valid address. They are not for cryptography.
 */

static __inline void get_random_bytes(void *buf, size_t len)
{
	LARGE_INTEGER counter = KeQueryPerformanceCounter(NULL);
	u64 state = (u64)counter.QuadPart ^ KeQueryInterruptTime();
	u8 *out = (u8 *)buf;
	size_t i;

	for (i = 0; i < len; i++) {
		state = state * 6364136223846793005ULL + 1442695040888963407ULL;
		out[i] = (u8)(state >> 56);
	}
}

/* Messages go to the kernel debugger. */

#define pr_err(...) \
	DbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_ERROR_LEVEL, __VA_ARGS__)
#define pr_info(...) \
	DbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_INFO_LEVEL, __VA_ARGS__)
#define pr_debug(...) \
	DbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_TRACE_LEVEL, __VA_ARGS__)
#define KERN_INFO ""
#define printk(...) pr_info(__VA_ARGS__)

/* Upstream uses WARN only as a statement, with one text and no values. */
#define WARN(cond, text) \
	do { \
		if (cond) \
			pr_err("atlantic: warning: %s\n", text); \
	} while (0)

#endif /* AQ_COMPAT_H */
