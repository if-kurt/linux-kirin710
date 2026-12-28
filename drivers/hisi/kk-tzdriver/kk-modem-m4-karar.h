/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G169/G170 Modem M-4 (M-4a + M-4b): pure decision, offset
 * allow-list, DMA address boundary checks, 64-bit descriptor helpers, and
 * M-4b IPv4 packet/BD/RD validators for Kirin 710 IPF (v170a) and PSAM (v160a).
 * Shared by the kernel driver (kk-modem-m4.c) and host unit tests.
 * Zero hardware I/O in this header.
 */
#ifndef KK_MODEM_M4_KARAR_H
#define KK_MODEM_M4_KARAR_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/string.h>
#include <linux/build_bug.h>
#define KK_M4_STATIC_ASSERT(cond, msg)	static_assert(cond, msg)
#else
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdbool.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#define KK_M4_STATIC_ASSERT(cond, msg)	_Static_assert(cond, msg)
#endif

/* Physical bases (Kirin 710 live DTB + M-2/M-3/M-4a verified) */
#define KK_M4_CRG_PHYS			0xFFF35000UL
#define KK_M4_CRG_PEREN0		0x00u
#define KK_M4_CRG_PERDIS0		0x04u
#define KK_M4_CRG_PERSTAT0		0x08u
#define KK_M4_CRG_CLK_IPF		0x00000080u	/* bit 7 */
#define KK_M4_CRG_CLK_PSAM		0x00000100u	/* bit 8 */
#define KK_M4_CRG_CLK_MASK		(KK_M4_CRG_CLK_IPF | KK_M4_CRG_CLK_PSAM)

#define KK_M4_IPF_PHYS			0xFF038000UL
#define KK_M4_IPF_SIZE			0x1000u		/* AP regs live within 0x000..0x2FF */
#define KK_M4_IPF_VER_170A		0x31373061u	/* "170a" */

#define KK_M4_PSAM_PHYS			0xFF040000UL
#define KK_M4_PSAM_SIZE			0x0400u		/* AP regs live within 0x000..0x2FF */
#define KK_M4_PSAM_VER_160A		0x31363061u	/* "160a" */

#define KK_M4_SHM_PHYS			0x1079A000UL
#define KK_M4_SHM_SIZE			0x10000u	/* 64 KB */

/* IPF64 register offsets (hi_ipf.h) */
#define KK_M4_IPF_EN_STATE		0x00Cu	/* RO */
#define KK_M4_IPF_GATE			0x010u	/* RO (CCPU-owned) */
#define KK_M4_IPF_CTRL			0x014u	/* RO (CCPU-owned) */
#define KK_M4_IPF_VERSION		0x020u	/* RO */
#define KK_M4_IPF_INT1			0x034u	/* RO */
#define KK_M4_IPF_INT_STATE		0x040u	/* W1C (M-4b only) */
#define KK_M4_IPF_CH0_PKT_CNT		0x08Cu	/* RO */
#define KK_M4_IPF_CH1_PKT_CNT		0x090u	/* RO */
#define KK_M4_IPF_CH0_STATE		0x104u	/* RO */
#define KK_M4_IPF_CH0_BDQ_BADDR_L	0x110u	/* AP RW */
#define KK_M4_IPF_CH0_BDQ_BADDR_H	0x114u	/* AP RW */
#define KK_M4_IPF_CH0_BDQ_SIZE		0x118u	/* RO (CCPU-owned) */
#define KK_M4_IPF_CH0_BDQ_WPTR		0x11Cu	/* AP RW (M-4b only) */
#define KK_M4_IPF_CH0_BDQ_RPTR		0x120u	/* RO */
#define KK_M4_IPF_CH0_BDQ_DEPTH		0x134u	/* RO */
#define KK_M4_IPF_CH1_STATE		0x204u	/* RO */
#define KK_M4_IPF_CH1_RDQ_BADDR_L	0x290u	/* AP RW */
#define KK_M4_IPF_CH1_RDQ_BADDR_H	0x294u	/* AP RW */
#define KK_M4_IPF_CH1_RDQ_SIZE		0x298u	/* RO (CCPU-owned) */
#define KK_M4_IPF_CH1_RDQ_WPTR		0x29Cu	/* RO */
#define KK_M4_IPF_CH1_RDQ_RPTR		0x2A0u	/* AP RW (M-4b only) */
#define KK_M4_IPF_CH1_RDQ_DEPTH		0x2B4u	/* RO */

/* PSAM64 register offsets (hi_psam.h) */
#define KK_M4_PSAM_SRST			0x000u	/* RO (bit 1 = psam_idle) */
#define KK_M4_PSAM_CONFIG		0x004u	/* RO (CCPU-owned) */
#define KK_M4_PSAM_VERSION		0x008u	/* RO */
#define KK_M4_PSAM_EN			0x00Cu	/* RO (CCPU-owned) */
#define KK_M4_PSAM_INT0_STAT		0x040u	/* AP W1C */
#define KK_M4_PSAM_INT0_MASK		0x048u	/* AP RW (0 in M-4a/M-4b) */
#define KK_M4_PSAM_ADQ_CTRL		0x284u	/* AP RW */
#define KK_M4_PSAM_ADQ0_STAT		0x294u	/* RO */
#define KK_M4_PSAM_ADQ0_WPTR		0x298u	/* AP RW */
#define KK_M4_PSAM_ADQ0_RPTR		0x29Cu	/* RO */
#define KK_M4_PSAM_ADQ1_STAT		0x2A4u	/* RO */
#define KK_M4_PSAM_ADQ1_WPTR		0x2A8u	/* AP RW */
#define KK_M4_PSAM_ADQ1_RPTR		0x2ACu	/* RO */
#define KK_M4_PSAM_ADQ0_BASE_L		0x2B0u	/* AP RW */
#define KK_M4_PSAM_ADQ0_BASE_H		0x2B4u	/* AP RW */
#define KK_M4_PSAM_ADQ1_BASE_L		0x2B8u	/* AP RW */
#define KK_M4_PSAM_ADQ1_BASE_H		0x2BCu	/* AP RW */

/* PSAM ADQ_CTRL encoding: adq_en[1:0]=3, adq0_size_sel[6:4]=5, adq1_size_sel[10:8]=5, plen_th[31:16]=404 */
#define KK_M4_ADQ_LEN_EXP		5u
#define KK_M4_ADQ_PLEN_TH		404u
#define KK_M4_PSAM_ADQ_CTRL_EN		((KK_M4_ADQ_PLEN_TH << 16) | \
					 (KK_M4_ADQ_LEN_EXP << 8) | \
					 (KK_M4_ADQ_LEN_EXP << 4) | 0x3u)	/* 0x01940553 */
#define KK_M4_PSAM_SRST_IDLE_BIT	0x00000002u

/* Ring sizes (CONFIG_NEW_PLATFORM=YES, CONFIG_IPF_ADQ_LEN=5) */
#define KK_M4_ULBD_DESC_NUM		256u	/* 16 * (1 << 4) */
#define KK_M4_DLRD_DESC_NUM		512u	/* 16 * (1 << 5) */
#define KK_M4_DLAD0_DESC_NUM		1024u	/* 32 * (1 << 5) */
#define KK_M4_DLAD1_DESC_NUM		1024u	/* 32 * (1 << 5) */
#define KK_M4_DLCD_DESC_NUM		1024u	/* IPF_DLCD_DESC_SIZE (sm->dcd, 8 B each) */

/* M-4a/M-4b/M-5b coherent buffer pool constants */
#ifdef CONFIG_KK_MODEM_M5B
#define KK_M4_ADQ_TEST_CNT		128u
#define KK_M5B_VERI_KOTA		(50ULL * 1024ULL * 1024ULL)	/* 50 MB hard cap */
#else
#define KK_M4_ADQ_TEST_CNT		16u
#endif
#define KK_M4_ADQ0_BUF_SIZE		512u
#define KK_M4_ADQ1_BUF_SIZE		2048u

/* M-4b/M-5b TX/RX constants */
#ifdef CONFIG_KK_MODEM_M5B
#define KK_M4B_TX_MAX_PKT		KK_M4_ULBD_DESC_NUM	/* 256 cyclic slots */
#else
#define KK_M4B_TX_MAX_PKT		8u
#endif
#define KK_M4B_TX_BUF_SIZE		2048u
#define KK_M4B_PKT_MIN			20u
#define KK_M4B_PKT_MAX			1500u
#define KK_M4B_MODE_FILTERANDTRANS	0u
#define KK_M4B_MODE_TRANSONLY		2u
#define KK_M4B_DEFAULT_RAB_ID		5u

/* Shared DDR (0x1079A000) struct ipf_share_mem_map exact byte offsets */
#define KK_M4_SHM_OFF_REGSZ_CC_IPF	0x2000u	/* CCPU - RO */
#define KK_M4_SHM_OFF_REGSZ_AC_IPF	0x2004u	/* untouched */
#define KK_M4_SHM_OFF_REGSZ_CC_PSAM	0x2008u	/* CCPU - RO */
#define KK_M4_SHM_OFF_REGSZ_AC_PSAM	0x200Cu	/* untouched (M-3/M-4a saw 0x00d30000) */
#define KK_M4_SHM_OFF_INIT_ACORE	0x2410u	/* AP RW */
#define KK_M4_SHM_OFF_INIT_CCORE	0x2414u	/* CCPU - RO (M-3/M-4a saw 0x0b) */
#define KK_M4_SHM_OFF_INIT_MODEM	0x2418u	/* AP RW */
#define KK_M4_SHM_OFF_INIT_SAVE		0x241Cu	/* AP RW */
#define KK_M4_SHM_OFF_RSRACC_VALID	0x2420u	/* CCPU - RO */
#define KK_M4_SHM_OFF_IDLE		0x2424u	/* AP RW */
#define KK_M4_SHM_OFF_DCD_RPTR		0x2428u	/* AP RW */
#define KK_M4_SHM_OFF_DBG0_INIT_OK	0x242Cu	/* AP RW (debug[0].init_ok) */
#define KK_M4_SHM_OFF_DBG1_START	0x24FCu	/* CCPU debug[1] - RO (0xD0 bytes) */
#define KK_M4_SHM_OFF_TRANS_LIMIT	0x25CCu	/* AP RW (6 x u32 = 24 bytes) */
#define KK_M4_SHM_TRANS_LIMIT_WORDS	6u

/* Shared DDR protocol constants (n_bsp_ipf.h) */
#define KK_M4_IPF_PWR_UP		0x0000000Bu
#define KK_M4_IPF_PWR_DOWN		0x0000000Au
#define KK_M4_IPF_RESET_ALLOW		0xABCD1234u
#define KK_M4_IPF_RESET_FORBID		0xABCD1235u
#define KK_M4_IPF_ACORE_INIT_OK		0x00010000u

/* 64-bit hardware descriptor layouts (n_bsp_ipf.h) */
struct kk_m4_bd64 {
	u16 attribute;
	u16 pkt_len;
	u64 input_ptr;		/* [47:0] phys addr */
	u16 reserved;
	u16 user_field1;
	u32 user_field2;
	u32 user_field3;
	u32 user_field4;
	u32 user_field5;
	u64 output_ptr;		/* [47:0] phys addr */
} __attribute__((packed, aligned(4)));

struct kk_m4_rd64 {
	u16 attribute;
	u16 pkt_len;
	u64 input_ptr;
	u16 result;
	u16 user_field1;
	u32 user_field2;
	u32 user_field3;
	u64 virt_ptr;
	u64 output_ptr;
} __attribute__((packed, aligned(4)));

struct kk_m4_ad64 {
	u64 output_ptr0;	/* [47:0] data phys addr */
	u64 output_ptr1;	/* [47:0] opaque/cookie addr */
} __attribute__((packed, aligned(4)));

struct kk_m4_limit_addr {
	u32 block_sum;
	u32 block1_start;
	u32 block1_end;
	u32 block2_start;
	u32 block2_end;
	u32 block_err;
};

KK_M4_STATIC_ASSERT(sizeof(struct kk_m4_bd64) == 40u, "ipf64_bd_s size");
KK_M4_STATIC_ASSERT(sizeof(struct kk_m4_rd64) == 40u, "ipf64_rd_s size");
KK_M4_STATIC_ASSERT(sizeof(struct kk_m4_ad64) == 16u, "ipf64_ad_s size");
KK_M4_STATIC_ASSERT(sizeof(struct kk_m4_limit_addr) == 24u, "IPF_LIMIT_ADDR_S size");
KK_M4_STATIC_ASSERT(KK_M4_PSAM_ADQ_CTRL_EN == 0x01940553u, "ADQ_CTRL value");

#define KK_M4_BDQ_BYTES			(KK_M4_ULBD_DESC_NUM * sizeof(struct kk_m4_bd64))
#define KK_M4_RDQ_BYTES			(KK_M4_DLRD_DESC_NUM * sizeof(struct kk_m4_rd64))
#define KK_M4_ADQ0_BYTES		(KK_M4_DLAD0_DESC_NUM * sizeof(struct kk_m4_ad64))
#define KK_M4_ADQ1_BYTES		(KK_M4_DLAD1_DESC_NUM * sizeof(struct kk_m4_ad64))

/* Write target block IDs */
enum kk_m4_blok {
	KK_M4_BLOK_CRG = 1,
	KK_M4_BLOK_IPF = 2,
	KK_M4_BLOK_PSAM = 3,
	KK_M4_BLOK_DDR = 4,
};

/*
 * M-4a compiled allow-list (ring setup + ADQ fill + rollback; NO TX/RX ptrs).
 */
static inline int kk_m4_mmio_izin(enum kk_m4_blok blok, u32 off, u32 val)
{
	if (off & 3u)
		return 0;

	switch (blok) {
	case KK_M4_BLOK_CRG:
		if (off != KK_M4_CRG_PEREN0 && off != KK_M4_CRG_PERDIS0)
			return 0;
		if (val == 0u || (val & ~KK_M4_CRG_CLK_MASK) != 0u)
			return 0;
		return 1;

	case KK_M4_BLOK_IPF:
		switch (off) {
		case KK_M4_IPF_CH0_BDQ_BADDR_L:
		case KK_M4_IPF_CH1_RDQ_BADDR_L:
			return (val & 7u) == 0u ? 1 : 0;
		case KK_M4_IPF_CH0_BDQ_BADDR_H:
		case KK_M4_IPF_CH1_RDQ_BADDR_H:
			return val <= 0xFFFFu ? 1 : 0;
		default:
			return 0;
		}

	case KK_M4_BLOK_PSAM:
		switch (off) {
		case KK_M4_PSAM_ADQ0_BASE_L:
		case KK_M4_PSAM_ADQ1_BASE_L:
			return (val & 7u) == 0u ? 1 : 0;
		case KK_M4_PSAM_ADQ0_BASE_H:
		case KK_M4_PSAM_ADQ1_BASE_H:
			return val <= 0xFFFFu ? 1 : 0;
		case KK_M4_PSAM_INT0_MASK:
			return val == 0u ? 1 : 0;
		case KK_M4_PSAM_INT0_STAT:
			return 1;
		case KK_M4_PSAM_ADQ_CTRL:
			if (val == KK_M4_PSAM_ADQ_CTRL_EN)
				return 1;
			if ((val & 0x3u) == 0u)
				return 1;
			return 0;
		case KK_M4_PSAM_ADQ0_WPTR:
			return val < KK_M4_DLAD0_DESC_NUM ? 1 : 0;
		case KK_M4_PSAM_ADQ1_WPTR:
			return val < KK_M4_DLAD1_DESC_NUM ? 1 : 0;
		default:
			return 0;
		}

	case KK_M4_BLOK_DDR:
		switch (off) {
		case KK_M4_SHM_OFF_INIT_ACORE:
		case KK_M4_SHM_OFF_INIT_MODEM:
		case KK_M4_SHM_OFF_INIT_SAVE:
		case KK_M4_SHM_OFF_IDLE:
		case KK_M4_SHM_OFF_DCD_RPTR:
		case KK_M4_SHM_OFF_DBG0_INIT_OK:
			return 1;
		default:
			if (off >= KK_M4_SHM_OFF_TRANS_LIMIT &&
			    off < KK_M4_SHM_OFF_TRANS_LIMIT +
				  KK_M4_SHM_TRANS_LIMIT_WORDS * 4u)
				return 1;
			return 0;
		}
	}
	return 0;
}

/*
 * M-4b compiled allow-list: M-4a PLUS exactly 3 AP IPF registers:
 *   +0x11C CH0_BDQ_WPTR (< 256), +0x2A0 CH1_RDQ_RPTR (< 512), +0x040 INT_STATE (W1C).
 */
static inline int kk_m4b_mmio_izin(enum kk_m4_blok blok, u32 off, u32 val)
{
	if (kk_m4_mmio_izin(blok, off, val))
		return 1;
	if (off & 3u)
		return 0;
	if (blok == KK_M4_BLOK_IPF) {
		switch (off) {
		case KK_M4_IPF_CH0_BDQ_WPTR:
			return val < KK_M4_ULBD_DESC_NUM ? 1 : 0;
		case KK_M4_IPF_CH1_RDQ_RPTR:
			return val < KK_M4_DLRD_DESC_NUM ? 1 : 0;
		case KK_M4_IPF_INT_STATE:
			return 1;
		default:
			return 0;
		}
	}
	return 0;
}

static inline int kk_m4_aralik_cakisma(u64 a0, u64 a1, u64 b0, u64 b1)
{
	return (a0 < b1) && (b0 < a1);
}

static inline int kk_m4_dma_adres_gecerli(u64 addr, u64 size)
{
	u64 end;

	if (addr == 0ULL || size == 0ULL)
		return 0;
	if ((addr & 7ULL) != 0ULL)
		return 0;
	end = addr + size;
	if (end < addr)
		return 0;
	if (end > (1ULL << 48))
		return 0;

	/* Modem shared DDR (0x10000000 - 0x10AFFFFF; /proc/iomem reserved) */
	if (kk_m4_aralik_cakisma(addr, end, 0x10000000ULL, 0x10B00000ULL))
		return 0;
	/* Reserved DDR (0x10C00000 - 0x10DFFFFF; /proc/iomem reserved) */
	if (kk_m4_aralik_cakisma(addr, end, 0x10C00000ULL, 0x10E00000ULL))
		return 0;
	/* IOMCU / LPMCU / TEE reserved DDR (0x12E00000 - 0x19BFFFFF) */
	if (kk_m4_aralik_cakisma(addr, end, 0x12E00000ULL, 0x19C00000ULL))
		return 0;
	/* Modem-s / CCPU / TLPHY reserved DDR (0x20000000 - 0x294FFFFF; 0x29500000+ is Linux System RAM) */
	if (kk_m4_aralik_cakisma(addr, end, 0x20000000ULL, 0x29500000ULL))
		return 0;
	/* Reserved DDR (0x2D500000 - 0x2E1FFFFF) */
	if (kk_m4_aralik_cakisma(addr, end, 0x2D500000ULL, 0x2E200000ULL))
		return 0;
	/* SoC MMIO space (0xE0000000 - 0xFFFFFFFF) */
	if (kk_m4_aralik_cakisma(addr, end, 0xE0000000ULL, 0x100000000ULL))
		return 0;

	return 1;
}

static inline int kk_m4_adq_girdi_yaz(struct kk_m4_ad64 *ring, u32 ring_len,
				      u32 idx, u64 data_dma, u32 buf_len)
{
	if (!ring || idx >= ring_len)
		return 0;
	if (!kk_m4_dma_adres_gecerli(data_dma, buf_len))
		return 0;
	ring[idx].output_ptr0 = data_dma & 0x0000FFFFFFFFFFFFULL;
	ring[idx].output_ptr1 = data_dma & 0x0000FFFFFFFFFFFFULL;
	return 1;
}

static inline u32 kk_m4_wptr_ilerlet(u32 wptr, u32 n, u32 ring_len)
{
	if (ring_len == 0u)
		return 0u;
	return (wptr + n) % ring_len;
}

static inline void kk_m4_trans_limit_hesapla(u64 mem_start, u64 mem_end,
					     struct kk_m4_limit_addr *out)
{
	const u64 mdm_start = 0x20000000ULL;
	const u64 mdm_end = 0x29500000ULL;

	memset(out, 0, sizeof(*out));
	if (mem_end <= mem_start) {
		out->block_err = 1u;
		return;
	}
	if (mem_end > 0xFFFFFFFFULL)
		mem_end = 0xFFFFFFFFULL;

	if (mdm_start >= mem_start && mdm_end <= mem_end) {
		out->block_sum = 2u;
		out->block1_start = (u32)mem_start;
		out->block1_end = (u32)mdm_start;
		out->block2_start = (u32)mdm_end;
		out->block2_end = (u32)mem_end;
	} else {
		out->block_sum = 1u;
		out->block1_start = (u32)mem_start;
		out->block1_end = (u32)mem_end;
	}
}

/* M-4b: validate raw IPv4 (or M-5b IPv6) packet bounds and header */
static inline int kk_m4b_ipv4_gecerli(const u8 *pkt, u32 len)
{
	u32 ihl, tot;

	if (!pkt || len < KK_M4B_PKT_MIN || len > KK_M4B_PKT_MAX)
		return 0;
	if ((pkt[0] >> 4) != 4u)
		return 0;
	ihl = (u32)(pkt[0] & 0x0Fu) * 4u;
	if (ihl < 20u || ihl > len)
		return 0;
	tot = ((u32)pkt[2] << 8) | (u32)pkt[3];
	if (tot < ihl || tot > len)
		return 0;
	return 1;
}

static inline int kk_m5b_ip_gecerli(const u8 *pkt, u32 len, u8 *out_ver)
{
	u8 ver;

	if (!pkt || len < KK_M4B_PKT_MIN || len > KK_M4B_PKT_MAX)
		return 0;
	ver = pkt[0] >> 4;
	if (ver == 4u) {
		if (out_ver)
			*out_ver = 4u;
		return kk_m4b_ipv4_gecerli(pkt, len);
	}
	if (ver == 6u && len >= 40u) {
		u32 plen = ((u32)pkt[4] << 8) | (u32)pkt[5];

		if (40u + plen <= len) {
			if (out_ver)
				*out_ver = 6u;
			return 1;
		}
	}
	return 0;
}

/* M-4b: build a 28-byte harmless RFC 5737 test IPv4/UDP packet (198.51.100.1 -> 198.51.100.2) */
static inline u32 kk_m4b_sinama_ipv4_kur(u8 *buf, u32 cap)
{
	static const u8 sablon[28] = {
		0x45, 0x00, 0x00, 0x1c, 0x00, 0x01, 0x00, 0x00,
		0x40, 0x11, 0x00, 0x00, 198,  51,   100,  1,
		198,  51,   100,  2,
		0x13, 0x88, 0x13, 0x89, 0x00, 0x08, 0x00, 0x00
	};
	u32 sum = 0, i;

	if (!buf || cap < sizeof(sablon))
		return 0u;
	memcpy(buf, sablon, sizeof(sablon));
	for (i = 0; i < 20u; i += 2u)
		sum += ((u32)buf[i] << 8) | buf[i + 1u];
	while (sum >> 16)
		sum = (sum & 0xFFFFu) + (sum >> 16);
	sum = (~sum) & 0xFFFFu;
	buf[10] = (u8)(sum >> 8);
	buf[11] = (u8)(sum & 0xFFu);
	return (u32)sizeof(sablon);
}

/* M-4b: populate one 64-bit UL BD entry */
static inline int kk_m4b_bd_doldur(struct kk_m4_bd64 *ring, u32 ring_len,
				   u32 idx, u64 data_dma, u32 pkt_len,
				   u8 mode, u8 rab_id)
{
	if (!ring || idx >= ring_len)
		return 0;
	if (pkt_len < KK_M4B_PKT_MIN || pkt_len > KK_M4B_PKT_MAX)
		return 0;
	if (mode != KK_M4B_MODE_FILTERANDTRANS && mode != KK_M4B_MODE_TRANSONLY)
		return 0;
	if (!kk_m4_dma_adres_gecerli(data_dma, pkt_len))
		return 0;

	memset(&ring[idx], 0, sizeof(ring[idx]));
	/* ipf_desc_attr_t: b0 int_en=1, b2:1 mode, b3 cd_en=0, b8:5 fc_head=0 */
	ring[idx].attribute = (u16)(1u | (((u16)mode & 3u) << 1));
	ring[idx].pkt_len = (u16)pkt_len;
	ring[idx].input_ptr = data_dma & 0x0000FFFFFFFFFFFFULL;
	ring[idx].user_field1 = (u16)(rab_id & 0x0Fu);
	return 1;
}

/* M-4b: match an RD output_ptr strictly against our own ADQ0/ADQ1 coherent pool */
static inline int kk_m4b_rd_havuz_esles(u64 out_ptr, const u64 *adq0_dmas,
					const u64 *adq1_dmas, u32 cnt,
					u32 *out_q, u32 *out_idx)
{
	u64 pa = out_ptr & 0x0000FFFFFFFFFFFFULL;
	u32 i;

	if (pa == 0ULL)
		return 0;
	for (i = 0; i < cnt; i++) {
		if (adq0_dmas && (adq0_dmas[i] & 0x0000FFFFFFFFFFFFULL) == pa) {
			if (out_q)
				*out_q = 0u;
			if (out_idx)
				*out_idx = i;
			return 1;
		}
		if (adq1_dmas && (adq1_dmas[i] & 0x0000FFFFFFFFFFFFULL) == pa) {
			if (out_q)
				*out_q = 1u;
			if (out_idx)
				*out_idx = i;
			return 1;
		}
	}
	return 0;
}

#endif /* KK_MODEM_M4_KARAR_H */
