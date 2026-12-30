// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G169/G170 Modem M-4 (M-4a + M-4b): gated AP-side IPF64 (v170a) and
 * PSAM64 (v160a) DMA ring setup, optional M-4b packet TX/RX + raw-IPv4 rmnet0
 * net_device, and clean rollback.
 *
 * Strictly built only in the separate modem test kernel (CONFIG_KK_MODEM_M4 /
 * CONFIG_KK_MODEM_M4B). Zero hardware writes and zero netdev creation at boot.
 * Every MMIO/DDR write passes through a single gated helper (m4_yaz) checked by
 * kk_m4_mmio_izin() / kk_m4b_mmio_izin() + CRG PERSTAT0 clock verification.
 *
 * Zero PMIC, SPMI, efuse, HISEE, regmap, SMC, block/eMMC, clk, regulator, or
 * reboot symbols.
 */
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/platform_device.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include <linux/kobject.h>
#include <linux/moduleparam.h>
#include <linux/string.h>
#ifdef CONFIG_KK_MODEM_M4B
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/if_arp.h>
#endif
#ifdef CONFIG_KK_MODEM_M5B
#include <linux/kthread.h>
#endif

#include "kk-modem-m4-karar.h"
#include "kk-tz-baslat.h"

#define KK_M4_LOG_MAX		64u
#define KK_M4_IDLE_TRIES	200u	/* 200 * 50 us = 10 ms max wait */

enum kk_m4_durum {
	KK_M4_KAPALI = 0,
	KK_M4_KURULU = 1,
	KK_M4_ADQ_DOLU = 2,
	KK_M4_KILITLI = 3,
};

struct kk_m4_kayit {
	u8 blok;
	u8 geri_ok;
	u32 off;
	u32 val;
	u32 ok;
};

struct kk_m4_yedek {
	u32 ipf_bdq_l, ipf_bdq_h;
	u32 ipf_rdq_l, ipf_rdq_h;
	u32 ipf_bdq_wptr, ipf_rdq_rptr;
	u32 psam_adq0_l, psam_adq0_h;
	u32 psam_adq1_l, psam_adq1_h;
	u32 psam_adq0_wptr, psam_adq1_wptr;
	u32 psam_int0_mask, psam_adq_ctrl;
	u32 ddr_acore, ddr_modem, ddr_save;
	u32 ddr_idle, ddr_dcd_rptr, ddr_dbg0_init;
	u32 ddr_trans_limit[KK_M4_SHM_TRANS_LIMIT_WORDS];
};

static DEFINE_MUTEX(g_m4_lock);
static DEFINE_SPINLOCK(g_m4_io_lock);
#ifdef CONFIG_KK_MODEM_M5B
static DEFINE_SPINLOCK(g_m4_tx_lock);
#endif

static struct {
	enum kk_m4_durum durum;
	int son_hata;
	bool geri_ok;
	u32 yazma_say;
	u32 red_say;
	u32 once_perstat0;
	u32 ac_mask;
	u32 acik_perstat0;
	u32 son_perstat0;
	u32 ipf_ver;
	u32 psam_ver;
	u32 psam_adq0_stat;
	u32 psam_adq1_stat;
	struct kk_m4_yedek once;
	struct platform_device *pdev;
	void __iomem *crg;
	void __iomem *ipf;
	void __iomem *psam;
	void __iomem *shm;
	struct kk_m4_bd64 *bdq_virt;
	dma_addr_t bdq_dma;
	struct kk_m4_rd64 *rdq_virt;
	dma_addr_t rdq_dma;
	struct kk_m4_ad64 *adq0_virt;
	dma_addr_t adq0_dma;
	struct kk_m4_ad64 *adq1_virt;
	dma_addr_t adq1_dma;
	void *adq0_buf_virt[KK_M4_ADQ_TEST_CNT];
	dma_addr_t adq0_buf_dma[KK_M4_ADQ_TEST_CNT];
	u64 adq0_dma_u64[KK_M4_ADQ_TEST_CNT];
	void *adq1_buf_virt[KK_M4_ADQ_TEST_CNT];
	dma_addr_t adq1_buf_dma[KK_M4_ADQ_TEST_CNT];
	u64 adq1_dma_u64[KK_M4_ADQ_TEST_CNT];
	bool adq_buf_hazir;
#ifdef CONFIG_KK_MODEM_M4B
	struct net_device *netdev;
	bool tx_izin;
	u32 tx_say;
	u32 rx_say;
	u32 tx_drop;
	u32 rx_drop;
	u32 bdq_wptr;
	u32 rdq_rptr;
	void *tx_buf_virt[KK_M4B_TX_MAX_PKT];
	dma_addr_t tx_buf_dma[KK_M4B_TX_MAX_PKT];
#ifdef CONFIG_KK_MODEM_M5B
	u8 rab_id;
	u8 bd_mode;
	u32 adq0_wptr;
	u32 adq1_wptr;
	u64 tx_bytes;
	u64 rx_bytes;
	u64 kota_bytes;		/* 0 = sinirsiz (router kipi); >0 = cekirdek veri tavani */
	u32 adq0_refill;
	u32 adq1_refill;
	struct task_struct *rx_thread;
#endif
#endif
	struct kk_m4_kayit kayit[KK_M4_LOG_MAX];
	u32 kayit_n;
} g_m4;

#ifdef CONFIG_KK_MODEM_M4_SAHTE
static unsigned int kk_m4_sahte_ototest = 1;
module_param_named(sahte_ototest, kk_m4_sahte_ototest, uint, 0444);

static u32 g_sahte_perstat0;
static u32 g_sahte_ipf[KK_M4_IPF_SIZE / 4u];
static u32 g_sahte_psam[KK_M4_PSAM_SIZE / 4u];
static u32 g_sahte_shm[KK_M4_SHM_SIZE / 4u];
static struct kobject *g_m4_sahte_kobj;

static void m4_sahte_sifirla(void)
{
	memset(g_sahte_ipf, 0, sizeof(g_sahte_ipf));
	memset(g_sahte_psam, 0, sizeof(g_sahte_psam));
	memset(g_sahte_shm, 0, sizeof(g_sahte_shm));

	/* Seed with M-3/M-4a real device post-ONOFF CCPU baseline */
	g_sahte_perstat0 = 0x23fffe6cu;
	g_sahte_ipf[KK_M4_IPF_VERSION / 4u] = KK_M4_IPF_VER_170A;
	g_sahte_ipf[KK_M4_IPF_GATE / 4u] = 0x00000307u;
	g_sahte_ipf[KK_M4_IPF_CTRL / 4u] = 0x00006c80u;
	g_sahte_ipf[KK_M4_IPF_CH0_STATE / 4u] = 0x14u;
	g_sahte_ipf[KK_M4_IPF_CH1_STATE / 4u] = 0x14u;

	g_sahte_psam[KK_M4_PSAM_SRST / 4u] = KK_M4_PSAM_SRST_IDLE_BIT;
	g_sahte_psam[KK_M4_PSAM_CONFIG / 4u] = 0x3fu;
	g_sahte_psam[KK_M4_PSAM_VERSION / 4u] = KK_M4_PSAM_VER_160A;
	g_sahte_psam[KK_M4_PSAM_EN / 4u] = 1u;
	g_sahte_psam[KK_M4_PSAM_ADQ_CTRL / 4u] = 0x00d30000u;
	g_sahte_psam[KK_M4_PSAM_ADQ0_STAT / 4u] = 0x05u;
	g_sahte_psam[KK_M4_PSAM_ADQ1_STAT / 4u] = 0x05u;

	g_sahte_shm[KK_M4_SHM_OFF_REGSZ_CC_IPF / 4u] = 0x28u;
	g_sahte_shm[KK_M4_SHM_OFF_REGSZ_CC_PSAM / 4u] = 0x2du;
	g_sahte_shm[KK_M4_SHM_OFF_REGSZ_AC_PSAM / 4u] = 0x00d30000u;
	g_sahte_shm[KK_M4_SHM_OFF_INIT_ACORE / 4u] = 0xcfffffffu;
	g_sahte_shm[KK_M4_SHM_OFF_INIT_CCORE / 4u] = KK_M4_IPF_PWR_UP;
	g_sahte_shm[KK_M4_SHM_OFF_INIT_MODEM / 4u] = 0xfffeffffu;
}

#ifdef CONFIG_KK_MODEM_M4B
/* Fake IPF loopback engine in QEMU: moves TX BD -> ADQ0/1 buf -> DL RD */
static void m4_sahte_ipf_loopback(u32 new_wptr)
{
	u32 rptr = g_sahte_ipf[KK_M4_IPF_CH0_BDQ_RPTR / 4u];

	if (!g_m4.bdq_virt || !g_m4.rdq_virt || !g_m4.adq_buf_hazir)
		return;
	while (rptr != new_wptr) {
		struct kk_m4_bd64 *bd = &g_m4.bdq_virt[rptr];
		u32 pkt_len = bd->pkt_len;
		u32 rd_wptr = g_sahte_ipf[KK_M4_IPF_CH1_RDQ_WPTR / 4u];
		u32 rd_depth = g_sahte_ipf[KK_M4_IPF_CH1_RDQ_DEPTH / 4u];
		u32 ad_idx, tx_i;
		void *src = NULL, *dst = NULL;
		u64 dst_dma = 0;

		for (tx_i = 0; tx_i < KK_M4B_TX_MAX_PKT; tx_i++) {
			if (g_m4.tx_buf_virt[tx_i] &&
			    ((u64)g_m4.tx_buf_dma[tx_i] & 0x0000FFFFFFFFFFFFULL) ==
			    (bd->input_ptr & 0x0000FFFFFFFFFFFFULL)) {
				src = g_m4.tx_buf_virt[tx_i];
				break;
			}
		}
		if (src && pkt_len >= KK_M4B_PKT_MIN && pkt_len <= KK_M4B_PKT_MAX &&
		    rd_depth < KK_M4_DLRD_DESC_NUM) {
			ad_idx = rd_wptr % KK_M4_ADQ_TEST_CNT;
			if (pkt_len <= KK_M4_ADQ0_BUF_SIZE && g_m4.adq0_buf_virt[ad_idx]) {
				dst = g_m4.adq0_buf_virt[ad_idx];
				dst_dma = g_m4.adq0_dma_u64[ad_idx];
			} else if (g_m4.adq1_buf_virt[ad_idx]) {
				dst = g_m4.adq1_buf_virt[ad_idx];
				dst_dma = g_m4.adq1_dma_u64[ad_idx];
			}
			if (dst) {
				memcpy(dst, src, pkt_len);
				memset(&g_m4.rdq_virt[rd_wptr], 0, sizeof(struct kk_m4_rd64));
				g_m4.rdq_virt[rd_wptr].pkt_len = (u16)pkt_len;
				g_m4.rdq_virt[rd_wptr].result = 0x003Fu;
				g_m4.rdq_virt[rd_wptr].output_ptr = dst_dma;
				g_m4.rdq_virt[rd_wptr].virt_ptr = dst_dma;
				g_sahte_ipf[KK_M4_IPF_CH1_RDQ_WPTR / 4u] =
					kk_m4_wptr_ilerlet(rd_wptr, 1u, KK_M4_DLRD_DESC_NUM);
				g_sahte_ipf[KK_M4_IPF_CH1_RDQ_DEPTH / 4u] = rd_depth + 1u;
				g_sahte_ipf[KK_M4_IPF_INT1 / 4u] |= 0x00010000u; /* dl_rpt_int1 */
				g_sahte_ipf[KK_M4_IPF_CH0_PKT_CNT / 4u]++;
				g_sahte_ipf[KK_M4_IPF_CH1_PKT_CNT / 4u]++;
			}
		}
		rptr = kk_m4_wptr_ilerlet(rptr, 1u, KK_M4_ULBD_DESC_NUM);
	}
	g_sahte_ipf[KK_M4_IPF_CH0_BDQ_RPTR / 4u] = rptr;
}
#endif
#endif

static const char *m4_blok_ad(enum kk_m4_blok b)
{
	switch (b) {
	case KK_M4_BLOK_CRG:	return "CRG";
	case KK_M4_BLOK_IPF:	return "IPF";
	case KK_M4_BLOK_PSAM:	return "PSAM";
	case KK_M4_BLOK_DDR:	return "DDR";
	}
	return "?";
}

static const char *m4_durum_ad(enum kk_m4_durum d)
{
	switch (d) {
	case KK_M4_KAPALI:	return "kapali";
	case KK_M4_KURULU:	return "kurulu";
	case KK_M4_ADQ_DOLU:	return "adq_dolu";
	case KK_M4_KILITLI:	return "kilitli";
	}
	return "?";
}

static u32 m4_oku(enum kk_m4_blok blok, u32 off)
{
#ifdef CONFIG_KK_MODEM_M4_SAHTE
	switch (blok) {
	case KK_M4_BLOK_CRG:
		return (off == KK_M4_CRG_PERSTAT0) ? g_sahte_perstat0 : 0u;
	case KK_M4_BLOK_IPF:
		return (off < KK_M4_IPF_SIZE) ? g_sahte_ipf[off / 4u] : 0u;
	case KK_M4_BLOK_PSAM:
		return (off < KK_M4_PSAM_SIZE) ? g_sahte_psam[off / 4u] : 0u;
	case KK_M4_BLOK_DDR:
		return (off < KK_M4_SHM_SIZE) ? g_sahte_shm[off / 4u] : 0u;
	}
	return 0u;
#else
	switch (blok) {
	case KK_M4_BLOK_CRG:	return readl(g_m4.crg + off);
	case KK_M4_BLOK_IPF:	return readl(g_m4.ipf + off);
	case KK_M4_BLOK_PSAM:	return readl(g_m4.psam + off);
	case KK_M4_BLOK_DDR:	return readl(g_m4.shm + off);
	}
	return 0u;
#endif
}

/*
 * Single gated write entry point for all M-4a / M-4b hardware and DDR writes.
 */
static int m4_yaz(enum kk_m4_blok blok, u32 off, u32 val, bool geri_dogrula)
{
	unsigned long flags;
	u32 ok = 0;
	bool g_ok = true;
	struct kk_m4_kayit *k;
	int izin;

#ifdef CONFIG_KK_MODEM_M4B
	izin = kk_m4b_mmio_izin(blok, off, val);
#else
	izin = kk_m4_mmio_izin(blok, off, val);
#endif
	if (!izin) {
		spin_lock_irqsave(&g_m4_io_lock, flags);
		g_m4.red_say++;
		spin_unlock_irqrestore(&g_m4_io_lock, flags);
		pr_err("kk_m4: RED %s+0x%x val=0x%08x (beyaz liste disi)\n",
		       m4_blok_ad(blok), off, val);
		return -EPERM;
	}

	spin_lock_irqsave(&g_m4_io_lock, flags);

	if (blok == KK_M4_BLOK_IPF || blok == KK_M4_BLOK_PSAM) {
		u32 st = m4_oku(KK_M4_BLOK_CRG, KK_M4_CRG_PERSTAT0);

		if ((st & KK_M4_CRG_CLK_MASK) != KK_M4_CRG_CLK_MASK) {
			g_m4.red_say++;
			spin_unlock_irqrestore(&g_m4_io_lock, flags);
			pr_err("kk_m4: RED %s+0x%x saat kapali (perstat0=0x%08x)\n",
			       m4_blok_ad(blok), off, st);
			return -ENXIO;
		}
	}

#ifdef CONFIG_KK_MODEM_M4_SAHTE
	switch (blok) {
	case KK_M4_BLOK_CRG:
		if (off == KK_M4_CRG_PEREN0)
			g_sahte_perstat0 |= val;
		else if (off == KK_M4_CRG_PERDIS0)
			g_sahte_perstat0 &= ~val;
		break;
	case KK_M4_BLOK_IPF:
		if (off == KK_M4_IPF_INT_STATE) {
			g_sahte_ipf[KK_M4_IPF_INT1 / 4u] &= ~val;
		} else {
			g_sahte_ipf[off / 4u] = val;
#ifdef CONFIG_KK_MODEM_M4B
			if (off == KK_M4_IPF_CH0_BDQ_WPTR)
				m4_sahte_ipf_loopback(val);
			else if (off == KK_M4_IPF_CH1_RDQ_RPTR) {
				u32 w = g_sahte_ipf[KK_M4_IPF_CH1_RDQ_WPTR / 4u];

				g_sahte_ipf[KK_M4_IPF_CH1_RDQ_DEPTH / 4u] =
					(w >= val) ? (w - val) : (KK_M4_DLRD_DESC_NUM - val + w);
			}
#endif
		}
		break;
	case KK_M4_BLOK_PSAM:
		if (off == KK_M4_PSAM_INT0_STAT) {
			g_sahte_psam[off / 4u] &= ~val;
		} else {
			g_sahte_psam[off / 4u] = val;
			if (off == KK_M4_PSAM_ADQ0_WPTR)
				g_sahte_psam[KK_M4_PSAM_ADQ0_STAT / 4u] = val ? 0x08u : 0x05u;
			else if (off == KK_M4_PSAM_ADQ1_WPTR)
				g_sahte_psam[KK_M4_PSAM_ADQ1_STAT / 4u] = val ? 0x08u : 0x05u;
			else if (off == KK_M4_PSAM_ADQ_CTRL && (val & 3u) == 0u) {
				g_sahte_psam[KK_M4_PSAM_ADQ0_STAT / 4u] = 0x05u;
				g_sahte_psam[KK_M4_PSAM_ADQ1_STAT / 4u] = 0x05u;
			}
		}
		break;
	case KK_M4_BLOK_DDR:
		g_sahte_shm[off / 4u] = val;
		break;
	}
#else
	switch (blok) {
	case KK_M4_BLOK_CRG:	writel(val, g_m4.crg + off); break;
	case KK_M4_BLOK_IPF:	writel(val, g_m4.ipf + off); break;
	case KK_M4_BLOK_PSAM:	writel(val, g_m4.psam + off); break;
	case KK_M4_BLOK_DDR:	writel(val, g_m4.shm + off); break;
	}
#endif

	if (geri_dogrula) {
		ok = m4_oku(blok, off);
		g_ok = (ok == val);
	}

	k = &g_m4.kayit[g_m4.kayit_n % KK_M4_LOG_MAX];
	k->blok = (u8)blok;
	k->geri_ok = g_ok ? 1u : 0u;
	k->off = off;
	k->val = val;
	k->ok = ok;
	g_m4.kayit_n++;
	g_m4.yazma_say++;

	spin_unlock_irqrestore(&g_m4_io_lock, flags);

	if (!g_ok) {
		pr_err("kk_m4: GERI OKUMA FARKI %s+0x%x yaz=0x%08x ok=0x%08x\n",
		       m4_blok_ad(blok), off, val, ok);
		return -EIO;
	}
	return 0;
}

#ifdef CONFIG_KK_MODEM_M4B
static int m4b_tx_gonder_ham(const u8 *pkt, u32 len)
{
	u32 slot, yeni_wptr;
	int ret;
#ifdef CONFIG_KK_MODEM_M5B
	unsigned long flags;
	u8 ver = 0, rab, mode;
	u32 rptr;
	u64 top_b;

	if (g_m4.durum != KK_M4_ADQ_DOLU || !g_m4.netdev)
		return -ENODEV;
	if (!kk_m5b_ip_gecerli(pkt, len, &ver)) {
		g_m4.tx_drop++;
		return -EINVAL;
	}
	spin_lock_irqsave(&g_m4_tx_lock, flags);
	top_b = READ_ONCE(g_m4.tx_bytes) + READ_ONCE(g_m4.rx_bytes);
	if (READ_ONCE(g_m4.kota_bytes) && top_b + len > READ_ONCE(g_m4.kota_bytes)) {
		g_m4.tx_drop++;
		spin_unlock_irqrestore(&g_m4_tx_lock, flags);
		return -EDQUOT;
	}
	slot = g_m4.bdq_wptr;
	yeni_wptr = kk_m4_wptr_ilerlet(slot, 1u, KK_M4_ULBD_DESC_NUM);
	rptr = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_RPTR);
	if (yeni_wptr == rptr || !g_m4.tx_buf_virt[slot]) {
		g_m4.tx_drop++;
		spin_unlock_irqrestore(&g_m4_tx_lock, flags);
		return -ENOSPC;
	}
	rab = READ_ONCE(g_m4.rab_id);
	mode = READ_ONCE(g_m4.bd_mode);
	memcpy(g_m4.tx_buf_virt[slot], pkt, len);
	if (!kk_m4b_bd_doldur(g_m4.bdq_virt, KK_M4_ULBD_DESC_NUM, slot,
			      (u64)g_m4.tx_buf_dma[slot], len, mode, rab)) {
		g_m4.tx_drop++;
		spin_unlock_irqrestore(&g_m4_tx_lock, flags);
		return -EFAULT;
	}
	wmb();
	ret = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_WPTR, yeni_wptr, true);
	if (ret) {
		g_m4.tx_drop++;
		spin_unlock_irqrestore(&g_m4_tx_lock, flags);
		return ret;
	}
	g_m4.bdq_wptr = yeni_wptr;
	g_m4.tx_say++;
	WRITE_ONCE(g_m4.tx_bytes, g_m4.tx_bytes + len);
	g_m4.netdev->stats.tx_packets++;
	g_m4.netdev->stats.tx_bytes += len;
	spin_unlock_irqrestore(&g_m4_tx_lock, flags);
	return 0;
#else
	if (g_m4.durum != KK_M4_ADQ_DOLU || !g_m4.netdev)
		return -ENODEV;
	if (!kk_m4b_ipv4_gecerli(pkt, len)) {
		g_m4.tx_drop++;
		return -EINVAL;
	}
	if (g_m4.tx_say >= KK_M4B_TX_MAX_PKT) {
		g_m4.tx_drop++;
		return -ENOSPC;
	}

	slot = g_m4.tx_say;
	if (!g_m4.tx_buf_virt[slot])
		return -ENOMEM;

	memcpy(g_m4.tx_buf_virt[slot], pkt, len);
	if (!kk_m4b_bd_doldur(g_m4.bdq_virt, KK_M4_ULBD_DESC_NUM, g_m4.bdq_wptr,
			      (u64)g_m4.tx_buf_dma[slot], len,
			      KK_M4B_MODE_TRANSONLY, KK_M4B_DEFAULT_RAB_ID)) {
		g_m4.tx_drop++;
		return -EFAULT;
	}
	wmb();

	yeni_wptr = kk_m4_wptr_ilerlet(g_m4.bdq_wptr, 1u, KK_M4_ULBD_DESC_NUM);
	ret = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_WPTR, yeni_wptr, true);
	if (ret) {
		g_m4.tx_drop++;
		return ret;
	}

	g_m4.bdq_wptr = yeni_wptr;
	g_m4.tx_say++;
	g_m4.netdev->stats.tx_packets++;
	g_m4.netdev->stats.tx_bytes += len;
	return 0;
#endif
}

static int kk_m4b_ndo_open(struct net_device *dev)
{
	netif_start_queue(dev);
	return 0;
}

static int kk_m4b_ndo_stop(struct net_device *dev)
{
	netif_stop_queue(dev);
	return 0;
}

static netdev_tx_t kk_m4b_ndo_start_xmit(struct sk_buff *skb, struct net_device *dev)
{
	if (!READ_ONCE(g_m4.tx_izin) ||
#ifdef CONFIG_KK_MODEM_M5B
	    (skb->protocol != htons(ETH_P_IP) && skb->protocol != htons(ETH_P_IPV6)) ||
#else
	    skb->protocol != htons(ETH_P_IP) ||
#endif
	    skb_linearize(skb)) {
		dev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}

	if (m4b_tx_gonder_ham(skb->data, skb->len) != 0)
		dev->stats.tx_dropped++;

	dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}

static const struct net_device_ops kk_m4b_netdev_ops = {
	.ndo_open = kk_m4b_ndo_open,
	.ndo_stop = kk_m4b_ndo_stop,
	.ndo_start_xmit = kk_m4b_ndo_start_xmit,
};

static void kk_m4b_netdev_setup(struct net_device *dev)
{
	dev->netdev_ops = &kk_m4b_netdev_ops;
	dev->type = ARPHRD_NONE;
	dev->flags = IFF_POINTOPOINT | IFF_NOARP;
	dev->mtu = KK_M4B_PKT_MAX;
	dev->min_mtu = 68;
	dev->max_mtu = KK_M4B_PKT_MAX;
	dev->hard_header_len = 0;
	dev->addr_len = 0;
	dev->tx_queue_len = 32;
}

static void m4b_tx_havuz_birak(void)
{
	unsigned int i;

	if (!g_m4.pdev)
		return;
	for (i = 0; i < KK_M4B_TX_MAX_PKT; i++) {
		if (g_m4.tx_buf_virt[i]) {
			dma_free_coherent(&g_m4.pdev->dev, KK_M4B_TX_BUF_SIZE,
					  g_m4.tx_buf_virt[i], g_m4.tx_buf_dma[i]);
			g_m4.tx_buf_virt[i] = NULL;
			g_m4.tx_buf_dma[i] = 0;
		}
	}
}

static int m4b_rmnet_ac_ic(void)
{
	struct net_device *nd;
	unsigned int i;
	int ret;

	if (g_m4.durum != KK_M4_ADQ_DOLU || !g_m4.pdev)
		return -EINVAL;
	if (g_m4.netdev)
		return -EBUSY;

	for (i = 0; i < KK_M4B_TX_MAX_PKT; i++) {
		g_m4.tx_buf_virt[i] = dma_alloc_coherent(&g_m4.pdev->dev, KK_M4B_TX_BUF_SIZE,
							 &g_m4.tx_buf_dma[i], GFP_KERNEL);
		if (!g_m4.tx_buf_virt[i]) {
			m4b_tx_havuz_birak();
			return -ENOMEM;
		}
		if (!kk_m4_dma_adres_gecerli(g_m4.tx_buf_dma[i], KK_M4B_TX_BUF_SIZE)) {
			m4b_tx_havuz_birak();
			return -EFAULT;
		}
	}

	nd = alloc_netdev(0, "rmnet0", NET_NAME_ENUM, kk_m4b_netdev_setup);
	if (!nd) {
		m4b_tx_havuz_birak();
		return -ENOMEM;
	}
	SET_NETDEV_DEV(nd, &g_m4.pdev->dev);

	g_m4.tx_izin = false;
	g_m4.tx_say = 0;
	g_m4.rx_say = 0;
	g_m4.tx_drop = 0;
	g_m4.rx_drop = 0;
	g_m4.bdq_wptr = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_WPTR);
	g_m4.rdq_rptr = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_RPTR);
#ifdef CONFIG_KK_MODEM_M5B
	if (g_m4.rab_id < 5u || g_m4.rab_id > 15u)
		g_m4.rab_id = KK_M4B_DEFAULT_RAB_ID;
	g_m4.bd_mode = KK_M4B_MODE_FILTERANDTRANS;
	g_m4.adq0_wptr = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_WPTR);
	g_m4.adq1_wptr = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_WPTR);
	g_m4.tx_bytes = 0;
	g_m4.rx_bytes = 0;
	g_m4.adq0_refill = 0;
	g_m4.adq1_refill = 0;
#endif
	g_m4.netdev = nd;

	/* Unlock around register_netdev to avoid lock ordering with rtnl */
	mutex_unlock(&g_m4_lock);
	ret = register_netdev(nd);
	mutex_lock(&g_m4_lock);

	if (ret) {
		g_m4.netdev = NULL;
		free_netdev(nd);
		m4b_tx_havuz_birak();
		return ret;
	}
	netif_carrier_off(nd);
	pr_info("kk_m4: rmnet0 acildi (tx_izin=0, tx_kota=%u)\n", KK_M4B_TX_MAX_PKT);
	return 0;
}

#ifdef CONFIG_KK_MODEM_M5B
static void m5b_rx_durdur_ic(void)
{
	struct task_struct *t = g_m4.rx_thread;

	if (!t)
		return;
	g_m4.rx_thread = NULL;
	mutex_unlock(&g_m4_lock);
	kthread_stop(t);
	mutex_lock(&g_m4_lock);
}
#endif

static void m4b_rmnet_kapat_ic(void)
{
	struct net_device *nd = g_m4.netdev;

	if (!nd)
		return;
	WRITE_ONCE(g_m4.tx_izin, false);
#ifdef CONFIG_KK_MODEM_M5B
	m5b_rx_durdur_ic();
#endif
	netif_carrier_off(nd);
	netif_stop_queue(nd);
	g_m4.netdev = NULL;

	mutex_unlock(&g_m4_lock);
	unregister_netdev(nd);
	free_netdev(nd);
	mutex_lock(&g_m4_lock);

	m4b_tx_havuz_birak();
	pr_info("kk_m4: rmnet0 kapatildi (tx=%u rx=%u tx_drop=%u rx_drop=%u)\n",
		g_m4.tx_say, g_m4.rx_say, g_m4.tx_drop, g_m4.rx_drop);
}

static int m4b_rx_yokla_ic(void)
{
	u32 depth, i, rptr, int1;
#ifdef CONFIG_KK_MODEM_M5B
	u32 r0 = 0, r1 = 0, cd_yeni = 0;
	bool cd_guncelle = false;
#endif
	int ret = 0;

	if (g_m4.durum != KK_M4_ADQ_DOLU || !g_m4.netdev)
		return -EINVAL;

	depth = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_DEPTH);
	if (depth > 64u)
		depth = 64u;
	if (depth == 0u)
		return 0;

	rptr = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_RPTR);
	rmb();
	for (i = 0; i < depth; i++) {
		struct kk_m4_rd64 *rd = &g_m4.rdq_virt[rptr];
		u32 q = 0, idx = 0, len = rd->pkt_len;
		const u8 *src = NULL;
		struct sk_buff *skb;
#ifdef CONFIG_KK_MODEM_M5B
		u8 ver = 0;
#endif

		if (kk_m4b_rd_havuz_esles(rd->output_ptr, g_m4.adq0_dma_u64,
					  g_m4.adq1_dma_u64, KK_M4_ADQ_TEST_CNT, &q, &idx)) {
			src = (q == 0u) ? g_m4.adq0_buf_virt[idx] : g_m4.adq1_buf_virt[idx];
#ifdef CONFIG_KK_MODEM_M5B
			if (src && kk_m5b_ip_gecerli(src, len, &ver) &&
			    (!READ_ONCE(g_m4.kota_bytes) ||
			     READ_ONCE(g_m4.tx_bytes) + READ_ONCE(g_m4.rx_bytes) + len <= READ_ONCE(g_m4.kota_bytes))) {
				skb = netdev_alloc_skb_ip_align(g_m4.netdev, len);
				if (skb) {
					skb_put_data(skb, src, len);
					skb->protocol = (ver == 6u) ? htons(ETH_P_IPV6) : htons(ETH_P_IP);
					skb_reset_mac_header(skb);
					skb_reset_network_header(skb);
					netif_rx(skb);
					g_m4.rx_say++;
					WRITE_ONCE(g_m4.rx_bytes, g_m4.rx_bytes + len);
					g_m4.netdev->stats.rx_packets++;
					g_m4.netdev->stats.rx_bytes += len;
				} else {
					g_m4.rx_drop++;
				}
			} else {
				g_m4.rx_drop++;
			}
			/* Refill the consumed coherent buffer back into its ADQ ring */
			if (q == 0u) {
				if (kk_m4_adq_girdi_yaz(g_m4.adq0_virt, KK_M4_DLAD0_DESC_NUM,
							g_m4.adq0_wptr, g_m4.adq0_dma_u64[idx],
							KK_M4_ADQ0_BUF_SIZE)) {
					g_m4.adq0_wptr = kk_m4_wptr_ilerlet(g_m4.adq0_wptr, 1u,
									    KK_M4_DLAD0_DESC_NUM);
					r0++;
				}
			} else {
				if (kk_m4_adq_girdi_yaz(g_m4.adq1_virt, KK_M4_DLAD1_DESC_NUM,
							g_m4.adq1_wptr, g_m4.adq1_dma_u64[idx],
							KK_M4_ADQ1_BUF_SIZE)) {
					g_m4.adq1_wptr = kk_m4_wptr_ilerlet(g_m4.adq1_wptr, 1u,
									    KK_M4_DLAD1_DESC_NUM);
					r1++;
				}
			}
#else
			if (src && kk_m4b_ipv4_gecerli(src, len)) {
				skb = netdev_alloc_skb_ip_align(g_m4.netdev, len);
				if (skb) {
					skb_put_data(skb, src, len);
					skb->protocol = htons(ETH_P_IP);
					skb_reset_mac_header(skb);
					skb_reset_network_header(skb);
					netif_rx(skb);
					g_m4.rx_say++;
					g_m4.netdev->stats.rx_packets++;
					g_m4.netdev->stats.rx_bytes += len;
				} else {
					g_m4.rx_drop++;
				}
			} else {
				g_m4.rx_drop++;
			}
#endif
		} else {
			g_m4.rx_drop++;
		}
#ifdef CONFIG_KK_MODEM_M5B
		/* Advance shared DDR dcd_rptr (+0x2428, AP allow-listed) for chained DL CDs (1024-entry ring) */
		if (rd->attribute & (1u << 3)) {
			u64 in_p = rd->input_ptr & 0x0000FFFFFFFFFFFFULL;

			if (in_p >= KK_M4_SHM_PHYS &&
			    in_p < KK_M4_SHM_PHYS + (u64)KK_M4_DLCD_DESC_NUM * 8u &&
			    ((in_p - KK_M4_SHM_PHYS) & 7u) == 0u) {
				u32 cd_idx = (u32)((in_p - KK_M4_SHM_PHYS) >> 3);
				u32 adim = 0;

				while (adim < KK_M4_DLCD_DESC_NUM) {
					u32 lo = m4_oku(KK_M4_BLOK_DDR, cd_idx * 8u);

					if ((lo >> 15) & 1u)
						break;
					cd_idx = kk_m4_wptr_ilerlet(cd_idx, 1u, KK_M4_DLCD_DESC_NUM);
					adim++;
				}
				cd_yeni = kk_m4_wptr_ilerlet(cd_idx, 1u, KK_M4_DLCD_DESC_NUM);
				cd_guncelle = true;
			}
		}
#endif
		rptr = kk_m4_wptr_ilerlet(rptr, 1u, KK_M4_DLRD_DESC_NUM);
	}

#ifdef CONFIG_KK_MODEM_M5B
	if (cd_guncelle) {
		wmb();
		(void)m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_DCD_RPTR, cd_yeni, false);
	}
	if (r0 || r1) {
		wmb();
		if (r0) {
			(void)m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_WPTR, g_m4.adq0_wptr, true);
			g_m4.adq0_refill += r0;
		}
		if (r1) {
			(void)m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_WPTR, g_m4.adq1_wptr, true);
			g_m4.adq1_refill += r1;
		}
	}
#endif

	ret = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_RPTR, rptr, true);
	if (ret)
		return ret;
	g_m4.rdq_rptr = rptr;

	int1 = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_INT1);
	if (int1)
		(void)m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_INT_STATE, int1, false);

#ifndef CONFIG_KK_MODEM_M5B
	pr_info("kk_m4: rx_yokla depth=%u rx=%u rx_drop=%u rptr=%u\n",
		depth, g_m4.rx_say, g_m4.rx_drop, rptr);
#endif
	return (int)depth;
}

#ifdef CONFIG_KK_MODEM_M5B
static int m5b_rx_thread_fn(void *arg)
{
	while (!kthread_should_stop()) {
		int n = 0;

		if (READ_ONCE(g_m4.tx_izin))
			n = m4b_rx_yokla_ic();
		if (n <= 0)
			usleep_range(200, 500);
		else
			cond_resched();
	}
	return 0;
}
#endif
#endif

static void m4_bellek_birak(void)
{
	unsigned int i;

	if (!g_m4.pdev)
		return;

#ifdef CONFIG_KK_MODEM_M4B
	m4b_tx_havuz_birak();
#endif

	for (i = 0; i < KK_M4_ADQ_TEST_CNT; i++) {
		if (g_m4.adq0_buf_virt[i]) {
			dma_free_coherent(&g_m4.pdev->dev, KK_M4_ADQ0_BUF_SIZE,
					  g_m4.adq0_buf_virt[i], g_m4.adq0_buf_dma[i]);
			g_m4.adq0_buf_virt[i] = NULL;
			g_m4.adq0_buf_dma[i] = 0;
			g_m4.adq0_dma_u64[i] = 0;
		}
		if (g_m4.adq1_buf_virt[i]) {
			dma_free_coherent(&g_m4.pdev->dev, KK_M4_ADQ1_BUF_SIZE,
					  g_m4.adq1_buf_virt[i], g_m4.adq1_buf_dma[i]);
			g_m4.adq1_buf_virt[i] = NULL;
			g_m4.adq1_buf_dma[i] = 0;
			g_m4.adq1_dma_u64[i] = 0;
		}
	}
	g_m4.adq_buf_hazir = false;

	if (g_m4.adq1_virt) {
		dma_free_coherent(&g_m4.pdev->dev, KK_M4_ADQ1_BYTES,
				  g_m4.adq1_virt, g_m4.adq1_dma);
		g_m4.adq1_virt = NULL;
		g_m4.adq1_dma = 0;
	}
	if (g_m4.adq0_virt) {
		dma_free_coherent(&g_m4.pdev->dev, KK_M4_ADQ0_BYTES,
				  g_m4.adq0_virt, g_m4.adq0_dma);
		g_m4.adq0_virt = NULL;
		g_m4.adq0_dma = 0;
	}
	if (g_m4.rdq_virt) {
		dma_free_coherent(&g_m4.pdev->dev, KK_M4_RDQ_BYTES,
				  g_m4.rdq_virt, g_m4.rdq_dma);
		g_m4.rdq_virt = NULL;
		g_m4.rdq_dma = 0;
	}
	if (g_m4.bdq_virt) {
		dma_free_coherent(&g_m4.pdev->dev, KK_M4_BDQ_BYTES,
				  g_m4.bdq_virt, g_m4.bdq_dma);
		g_m4.bdq_virt = NULL;
		g_m4.bdq_dma = 0;
	}

	platform_device_unregister(g_m4.pdev);
	g_m4.pdev = NULL;
}

static void m4_esleme_birak(void)
{
#ifndef CONFIG_KK_MODEM_M4_SAHTE
	if (g_m4.shm) {
		iounmap(g_m4.shm);
		g_m4.shm = NULL;
	}
	if (g_m4.psam) {
		iounmap(g_m4.psam);
		g_m4.psam = NULL;
	}
	if (g_m4.ipf) {
		iounmap(g_m4.ipf);
		g_m4.ipf = NULL;
	}
	if (g_m4.crg) {
		iounmap(g_m4.crg);
		g_m4.crg = NULL;
	}
#endif
}

static int m4_durdur_ic(void)
{
	unsigned int i;
	int ret = 0, r;

#ifdef CONFIG_KK_MODEM_M5B
	if (g_m4.tx_say > 0 || g_m4.rx_say > 0) {
		m4b_rmnet_kapat_ic();
		g_m4.son_hata = 0;
		pr_info("kk_m4: durdur (m5b-guvenli: rmnet kapali, halkalar/saat korundu)\n");
		return 0;
	}
#endif
#ifdef CONFIG_KK_MODEM_M4B
	/* Always shut down rmnet0 before stopping PSAM/IPF DMA */
	m4b_rmnet_kapat_ic();
#endif

	/* 1. Notify AP power-down in shared DDR */
	(void)m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_DBG0_INIT_OK, 0u, false);
	(void)m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_MODEM, KK_M4_IPF_RESET_FORBID, false);
	(void)m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_ACORE, KK_M4_IPF_PWR_DOWN, false);
	wmb();

	/* 2. Disable PSAM ADQ + IRQ0 and wait for psam_idle */
	r = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_INT0_MASK, 0u, true);
	if (r)
		ret = r;
	r = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ_CTRL, g_m4.once.psam_adq_ctrl & ~0x3u, true);
	if (r)
		ret = r;
	for (i = 0; i < KK_M4_IDLE_TRIES; i++) {
		if (m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_SRST) & KK_M4_PSAM_SRST_IDLE_BIT)
			break;
		udelay(50);
	}

	/* 3. Restore PSAM AP registers and clear pending status flags */
	r = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_WPTR, g_m4.once.psam_adq0_wptr, true);
	if (r)
		ret = r;
	r = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_WPTR, g_m4.once.psam_adq1_wptr, true);
	if (r)
		ret = r;
	(void)m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_INT0_STAT, 0xFFFFFFFFu, false);
	r = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_BASE_H, g_m4.once.psam_adq0_h, true);
	if (r)
		ret = r;
	r = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_BASE_L, g_m4.once.psam_adq0_l, true);
	if (r)
		ret = r;
	r = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_BASE_H, g_m4.once.psam_adq1_h, true);
	if (r)
		ret = r;
	r = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_BASE_L, g_m4.once.psam_adq1_l, true);
	if (r)
		ret = r;
	g_m4.psam_adq0_stat = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_STAT);
	g_m4.psam_adq1_stat = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_STAT);

	/* 4. Restore IPF AP registers */
#ifdef CONFIG_KK_MODEM_M4B
	r = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_WPTR, g_m4.once.ipf_bdq_wptr, true);
	if (r)
		ret = r;
	r = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_RPTR, g_m4.once.ipf_rdq_rptr, true);
	if (r)
		ret = r;
#endif
	r = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_BADDR_H, g_m4.once.ipf_bdq_h, true);
	if (r)
		ret = r;
	r = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_BADDR_L, g_m4.once.ipf_bdq_l, true);
	if (r)
		ret = r;
	r = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_BADDR_H, g_m4.once.ipf_rdq_h, true);
	if (r)
		ret = r;
	r = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_BADDR_L, g_m4.once.ipf_rdq_l, true);
	if (r)
		ret = r;

	/* 5. Restore shared DDR AP fields */
	for (i = 0; i < KK_M4_SHM_TRANS_LIMIT_WORDS; i++)
		(void)m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_TRANS_LIMIT + i * 4u,
			     g_m4.once.ddr_trans_limit[i], false);
	(void)m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_IDLE, g_m4.once.ddr_idle, false);
	(void)m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_DCD_RPTR, g_m4.once.ddr_dcd_rptr, false);
	(void)m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_DBG0_INIT_OK, g_m4.once.ddr_dbg0_init, false);
	(void)m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_SAVE, g_m4.once.ddr_save, false);
	(void)m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_MODEM, g_m4.once.ddr_modem, false);
	(void)m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_ACORE, g_m4.once.ddr_acore, false);
	wmb();

	/* 6. Disable only clocks we enabled */
	if (g_m4.ac_mask) {
		r = m4_yaz(KK_M4_BLOK_CRG, KK_M4_CRG_PERDIS0, g_m4.ac_mask, false);
		if (r)
			ret = r;
		udelay(10);
	}
	g_m4.son_perstat0 = m4_oku(KK_M4_BLOK_CRG, KK_M4_CRG_PERSTAT0);
	g_m4.geri_ok = (ret == 0) &&
		       ((g_m4.son_perstat0 & KK_M4_CRG_CLK_MASK) ==
			(g_m4.once_perstat0 & KK_M4_CRG_CLK_MASK));

	/* 7. Unmap MMIO and only now free DMA rings */
	m4_esleme_birak();
	m4_bellek_birak();

	g_m4.durum = g_m4.geri_ok ? KK_M4_KAPALI : KK_M4_KILITLI;
	g_m4.son_hata = ret;
	pr_info("kk_m4: durdur ret=%d geri_ok=%d perstat0=%08x->%08x\n",
		ret, g_m4.geri_ok ? 1 : 0, g_m4.once_perstat0, g_m4.son_perstat0);
	return ret;
}

static int m4_kur_ic(void)
{
	struct kk_m4_limit_addr lim;
	u32 lim_w[KK_M4_SHM_TRANS_LIMIT_WORDS];
	unsigned int i;
	int ret;

	if (g_m4.durum != KK_M4_KAPALI)
		return -EBUSY;

	g_m4.pdev = platform_device_register_simple("kk-modem-m4", -1, NULL, 0);
	if (IS_ERR(g_m4.pdev)) {
		ret = PTR_ERR(g_m4.pdev);
		g_m4.pdev = NULL;
		return ret;
	}
	ret = dma_coerce_mask_and_coherent(&g_m4.pdev->dev, DMA_BIT_MASK(64));
	if (ret)
		goto err_mem;

	g_m4.bdq_virt = dma_alloc_coherent(&g_m4.pdev->dev, KK_M4_BDQ_BYTES,
					   &g_m4.bdq_dma, GFP_KERNEL);
	g_m4.rdq_virt = dma_alloc_coherent(&g_m4.pdev->dev, KK_M4_RDQ_BYTES,
					   &g_m4.rdq_dma, GFP_KERNEL);
	g_m4.adq0_virt = dma_alloc_coherent(&g_m4.pdev->dev, KK_M4_ADQ0_BYTES,
					    &g_m4.adq0_dma, GFP_KERNEL);
	g_m4.adq1_virt = dma_alloc_coherent(&g_m4.pdev->dev, KK_M4_ADQ1_BYTES,
					    &g_m4.adq1_dma, GFP_KERNEL);
	if (!g_m4.bdq_virt || !g_m4.rdq_virt || !g_m4.adq0_virt || !g_m4.adq1_virt) {
		ret = -ENOMEM;
		goto err_mem;
	}

	if (!kk_m4_dma_adres_gecerli(g_m4.bdq_dma, KK_M4_BDQ_BYTES) ||
	    !kk_m4_dma_adres_gecerli(g_m4.rdq_dma, KK_M4_RDQ_BYTES) ||
	    !kk_m4_dma_adres_gecerli(g_m4.adq0_dma, KK_M4_ADQ0_BYTES) ||
	    !kk_m4_dma_adres_gecerli(g_m4.adq1_dma, KK_M4_ADQ1_BYTES)) {
		ret = -EFAULT;
		goto err_mem;
	}

	memset(g_m4.bdq_virt, 0, KK_M4_BDQ_BYTES);
	memset(g_m4.rdq_virt, 0, KK_M4_RDQ_BYTES);
	memset(g_m4.adq0_virt, 0, KK_M4_ADQ0_BYTES);
	memset(g_m4.adq1_virt, 0, KK_M4_ADQ1_BYTES);

#ifndef CONFIG_KK_MODEM_M4_SAHTE
	g_m4.crg = ioremap(KK_M4_CRG_PHYS, 0x10);
	g_m4.ipf = ioremap(KK_M4_IPF_PHYS, KK_M4_IPF_SIZE);
	g_m4.psam = ioremap(KK_M4_PSAM_PHYS, KK_M4_PSAM_SIZE);
	g_m4.shm = ioremap_wc(KK_M4_SHM_PHYS, KK_M4_SHM_SIZE);
	if (!g_m4.crg || !g_m4.ipf || !g_m4.psam || !g_m4.shm) {
		ret = -ENOMEM;
		goto err_map;
	}
#endif

	g_m4.once_perstat0 = m4_oku(KK_M4_BLOK_CRG, KK_M4_CRG_PERSTAT0);
	g_m4.ac_mask = KK_M4_CRG_CLK_MASK & ~g_m4.once_perstat0;
	if (g_m4.ac_mask) {
		ret = m4_yaz(KK_M4_BLOK_CRG, KK_M4_CRG_PEREN0, g_m4.ac_mask, false);
		if (ret)
			goto err_map;
		udelay(10);
	}
	g_m4.acik_perstat0 = m4_oku(KK_M4_BLOK_CRG, KK_M4_CRG_PERSTAT0);
	if ((g_m4.acik_perstat0 & KK_M4_CRG_CLK_MASK) != KK_M4_CRG_CLK_MASK) {
		ret = -ENXIO;
		goto err_clk;
	}

	g_m4.ipf_ver = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_VERSION);
	g_m4.psam_ver = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_VERSION);
	if (g_m4.ipf_ver != KK_M4_IPF_VER_170A || g_m4.psam_ver != KK_M4_PSAM_VER_160A) {
		ret = -ENODEV;
		goto err_clk;
	}

	/* Snapshot before any AP register or DDR write */
	g_m4.once.ipf_bdq_l = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_BADDR_L);
	g_m4.once.ipf_bdq_h = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_BADDR_H);
	g_m4.once.ipf_rdq_l = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_BADDR_L);
	g_m4.once.ipf_rdq_h = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_BADDR_H);
	g_m4.once.ipf_bdq_wptr = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_WPTR);
	g_m4.once.ipf_rdq_rptr = m4_oku(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_RPTR);
	g_m4.once.psam_adq0_l = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_BASE_L);
	g_m4.once.psam_adq0_h = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_BASE_H);
	g_m4.once.psam_adq1_l = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_BASE_L);
	g_m4.once.psam_adq1_h = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_BASE_H);
	g_m4.once.psam_adq0_wptr = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_WPTR);
	g_m4.once.psam_adq1_wptr = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_WPTR);
	g_m4.once.psam_int0_mask = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_INT0_MASK);
	g_m4.once.psam_adq_ctrl = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ_CTRL);
	g_m4.once.ddr_acore = m4_oku(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_ACORE);
	g_m4.once.ddr_modem = m4_oku(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_MODEM);
	g_m4.once.ddr_save = m4_oku(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_SAVE);
	g_m4.once.ddr_idle = m4_oku(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_IDLE);
	g_m4.once.ddr_dcd_rptr = m4_oku(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_DCD_RPTR);
	g_m4.once.ddr_dbg0_init = m4_oku(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_DBG0_INIT_OK);
	for (i = 0; i < KK_M4_SHM_TRANS_LIMIT_WORDS; i++)
		g_m4.once.ddr_trans_limit[i] =
			m4_oku(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_TRANS_LIMIT + i * 4u);

	/* IPF: 4 ring base registers */
	ret = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_BADDR_H, upper_32_bits(g_m4.bdq_dma), true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH0_BDQ_BADDR_L, lower_32_bits(g_m4.bdq_dma), true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_BADDR_H, upper_32_bits(g_m4.rdq_dma), true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CH1_RDQ_BADDR_L, lower_32_bits(g_m4.rdq_dma), true);
	if (ret)
		goto err_rb;

	/* PSAM: 4 ADQ base registers + INT0 mask(0)/clear + ADQ_CTRL */
	ret = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_BASE_H, upper_32_bits(g_m4.adq0_dma), true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_BASE_L, lower_32_bits(g_m4.adq0_dma), true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_BASE_H, upper_32_bits(g_m4.adq1_dma), true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_BASE_L, lower_32_bits(g_m4.adq1_dma), true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_INT0_MASK, 0u, true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_INT0_STAT, 0xFFFFFFFFu, false);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ_CTRL, KK_M4_PSAM_ADQ_CTRL_EN, true);
	if (ret)
		goto err_rb;

	/* Shared DDR: AP-only fields */
	kk_m4_trans_limit_hesapla(0x00400000ULL, 0xFFFFFFFFULL, &lim);
	memcpy(lim_w, &lim, sizeof(lim_w));
	for (i = 0; i < KK_M4_SHM_TRANS_LIMIT_WORDS; i++) {
		ret = m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_TRANS_LIMIT + i * 4u, lim_w[i], true);
		if (ret)
			goto err_rb;
	}
	ret = m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_IDLE, KK_M4_ULBD_DESC_NUM, true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_DCD_RPTR, 0u, true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_DBG0_INIT_OK, KK_M4_IPF_ACORE_INIT_OK, true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_MODEM, KK_M4_IPF_RESET_ALLOW, true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_SAVE, 0u, true);
	if (ret)
		goto err_rb;
	ret = m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_ACORE, KK_M4_IPF_PWR_UP, true);
	if (ret)
		goto err_rb;
	wmb();

	g_m4.psam_adq0_stat = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_STAT);
	g_m4.psam_adq1_stat = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_STAT);
	g_m4.durum = KK_M4_KURULU;
	g_m4.son_hata = 0;
	pr_info("kk_m4: kur tamam ipf=%08x psam=%08x bdq=%pad rdq=%pad adq0=%pad adq1=%pad\n",
		g_m4.ipf_ver, g_m4.psam_ver, &g_m4.bdq_dma, &g_m4.rdq_dma,
		&g_m4.adq0_dma, &g_m4.adq1_dma);
	return 0;

err_rb:
	(void)m4_durdur_ic();
	g_m4.son_hata = ret;
	return ret;
err_clk:
	if (g_m4.ac_mask) {
		(void)m4_yaz(KK_M4_BLOK_CRG, KK_M4_CRG_PERDIS0, g_m4.ac_mask, false);
		udelay(10);
	}
err_map:
	m4_esleme_birak();
err_mem:
	m4_bellek_birak();
	g_m4.son_hata = ret;
	return ret;
}

static int m4_adq_doldur_ic(void)
{
	unsigned int i;
	int ret;

	if (g_m4.durum != KK_M4_KURULU)
		return -EINVAL;

	for (i = 0; i < KK_M4_ADQ_TEST_CNT; i++) {
		g_m4.adq0_buf_virt[i] = dma_alloc_coherent(&g_m4.pdev->dev, KK_M4_ADQ0_BUF_SIZE,
							   &g_m4.adq0_buf_dma[i], GFP_KERNEL);
		g_m4.adq1_buf_virt[i] = dma_alloc_coherent(&g_m4.pdev->dev, KK_M4_ADQ1_BUF_SIZE,
							   &g_m4.adq1_buf_dma[i], GFP_KERNEL);
		if (!g_m4.adq0_buf_virt[i] || !g_m4.adq1_buf_virt[i])
			return -ENOMEM;
		g_m4.adq0_dma_u64[i] = (u64)g_m4.adq0_buf_dma[i];
		g_m4.adq1_dma_u64[i] = (u64)g_m4.adq1_buf_dma[i];
		if (!kk_m4_adq_girdi_yaz(g_m4.adq0_virt, KK_M4_DLAD0_DESC_NUM,
					 i, g_m4.adq0_dma_u64[i], KK_M4_ADQ0_BUF_SIZE) ||
		    !kk_m4_adq_girdi_yaz(g_m4.adq1_virt, KK_M4_DLAD1_DESC_NUM,
					 i, g_m4.adq1_dma_u64[i], KK_M4_ADQ1_BUF_SIZE))
			return -EFAULT;
	}
	g_m4.adq_buf_hazir = true;
	wmb();

	ret = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_WPTR, KK_M4_ADQ_TEST_CNT, true);
	if (ret)
		return ret;
	ret = m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_WPTR, KK_M4_ADQ_TEST_CNT, true);
	if (ret)
		return ret;

	g_m4.psam_adq0_stat = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_STAT);
	g_m4.psam_adq1_stat = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_STAT);
	g_m4.durum = KK_M4_ADQ_DOLU;
	pr_info("kk_m4: adq_doldur tamam cnt=%u adq0_stat=%08x adq1_stat=%08x\n",
		KK_M4_ADQ_TEST_CNT, g_m4.psam_adq0_stat, g_m4.psam_adq1_stat);
	return 0;
}

ssize_t kk_tz_m4_show(char *buf)
{
	ssize_t n;

	mutex_lock(&g_m4_lock);
	n = scnprintf(buf, PAGE_SIZE,
		      "durum=%s hata=%d yazma=%u red=%u geri_ok=%d sahte=%d "
		      "perstat0=%08x->%08x->%08x ipf=%08x psam=%08x "
		      "adq0_stat=%08x adq1_stat=%08x "
#ifdef CONFIG_KK_MODEM_M4B
		      "m4b=1 rmnet=%d tx_izin=%d tx=%u/%u rx=%u tx_drop=%u rx_drop=%u "
#endif
#ifdef CONFIG_KK_MODEM_M5B
		      "m5b=1 rab=%u mode=%u tx_b=%llu rx_b=%llu kota=%llu ref0=%u ref1=%u "
#endif
		      "bdq=%pad rdq=%pad adq0=%pad adq1=%pad\n",
		      m4_durum_ad(g_m4.durum), g_m4.son_hata,
		      g_m4.yazma_say, g_m4.red_say, g_m4.geri_ok ? 1 : 0,
#ifdef CONFIG_KK_MODEM_M4_SAHTE
		      1,
#else
		      0,
#endif
		      g_m4.once_perstat0, g_m4.acik_perstat0, g_m4.son_perstat0,
		      g_m4.ipf_ver, g_m4.psam_ver,
		      g_m4.psam_adq0_stat, g_m4.psam_adq1_stat,
#ifdef CONFIG_KK_MODEM_M4B
		      g_m4.netdev ? 1 : 0, g_m4.tx_izin ? 1 : 0,
		      g_m4.tx_say, KK_M4B_TX_MAX_PKT, g_m4.rx_say,
		      g_m4.tx_drop, g_m4.rx_drop,
#endif
#ifdef CONFIG_KK_MODEM_M5B
		      g_m4.rab_id, g_m4.bd_mode,
		      READ_ONCE(g_m4.tx_bytes), READ_ONCE(g_m4.rx_bytes),
		      (unsigned long long)READ_ONCE(g_m4.kota_bytes),
		      g_m4.adq0_refill, g_m4.adq1_refill,
#endif
		      &g_m4.bdq_dma, &g_m4.rdq_dma, &g_m4.adq0_dma, &g_m4.adq1_dma);
	mutex_unlock(&g_m4_lock);
	return n;
}

ssize_t kk_tz_m4_store(const char *buf, size_t len)
{
	int ret;

	mutex_lock(&g_m4_lock);
	if (g_m4.durum == KK_M4_KILITLI) {
		ret = -EIO;
	} else if (sysfs_streq(buf, "kur")) {
		ret = m4_kur_ic();
	} else if (sysfs_streq(buf, "adq_doldur")) {
		ret = m4_adq_doldur_ic();
	} else if (sysfs_streq(buf, "durdur")) {
		if (g_m4.durum == KK_M4_KAPALI) {
			ret = -EINVAL;
		} else {
#ifndef CONFIG_KK_MODEM_M4_SAHTE
			/*
			 * G186-B.1: CCPU bu acilista yuklendiyse PERDIS0/DMA serbest birakma
			 * IPF/PSAM saatini ve CCPU'nun bagli oldugu halkalari bozar (2. acilista rx=0).
			 * Yalniz rmnet0 kapatilir; IPF/PSAM saat ve DMA halkalari aynen korunur.
			 */
			extern bool kk_tz_ccpu_yuklendi(void);

			if (kk_tz_ccpu_yuklendi()) {
#ifdef CONFIG_KK_MODEM_M4B
				if (g_m4.netdev)
					m4b_rmnet_kapat_ic();
#endif
				pr_info("kk_m4: durdur: CCPU yuklu -> IPF saat ve DMA halkalari korundu (rmnet0 kapali)\n");
				ret = 0;
			} else {
				ret = m4_durdur_ic();
			}
#else
			ret = m4_durdur_ic();
#endif
		}
#ifdef CONFIG_KK_MODEM_M4B
	} else if (sysfs_streq(buf, "rmnet_ac")) {
		ret = m4b_rmnet_ac_ic();
	} else if (sysfs_streq(buf, "rmnet_kapat")) {
		if (!g_m4.netdev)
			ret = -EINVAL;
		else {
			m4b_rmnet_kapat_ic();
			ret = 0;
		}
	} else if (sysfs_streq(buf, "tx_izin 1")) {
		if (!g_m4.netdev) {
			ret = -ENODEV;
		} else {
#ifdef CONFIG_KK_MODEM_M5B
			g_m4.adq0_wptr = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ0_WPTR);
			g_m4.adq1_wptr = m4_oku(KK_M4_BLOK_PSAM, KK_M4_PSAM_ADQ1_WPTR);
			WRITE_ONCE(g_m4.tx_izin, true);
			netif_carrier_on(g_m4.netdev);
			if (!g_m4.rx_thread) {
				struct task_struct *t = kthread_run(m5b_rx_thread_fn, NULL, "kk-m5b-rx");

				if (IS_ERR(t)) {
					WRITE_ONCE(g_m4.tx_izin, false);
					netif_carrier_off(g_m4.netdev);
					ret = PTR_ERR(t);
				} else {
					g_m4.rx_thread = t;
					ret = 0;
				}
			} else {
				ret = 0;
			}
#else
			WRITE_ONCE(g_m4.tx_izin, true);
			netif_carrier_on(g_m4.netdev);
			ret = 0;
#endif
		}
	} else if (sysfs_streq(buf, "tx_izin 0")) {
		if (!g_m4.netdev) {
			ret = -ENODEV;
		} else {
			WRITE_ONCE(g_m4.tx_izin, false);
#ifdef CONFIG_KK_MODEM_M5B
			m5b_rx_durdur_ic();
#endif
			netif_carrier_off(g_m4.netdev);
			ret = 0;
		}
#ifdef CONFIG_KK_MODEM_M5B
	} else if (!strncmp(buf, "rab ", 4)) {
		unsigned int v = 0;

		if (kstrtouint(buf + 4, 10, &v) || v < 5u || v > 15u)
			ret = -EINVAL;
		else {
			WRITE_ONCE(g_m4.rab_id, (u8)v);
			ret = 0;
		}
	} else if (!strncmp(buf, "kota ", 5)) {
		unsigned long long v = 0;

		if (kstrtoull(buf + 5, 10, &v))
			ret = -EINVAL;
		else {
			WRITE_ONCE(g_m4.kota_bytes, (u64)v);
			ret = 0;
		}
	} else if (!strncmp(buf, "bd_mode ", 8)) {
		unsigned int v = 0;

		if (kstrtouint(buf + 8, 10, &v) ||
		    (v != KK_M4B_MODE_FILTERANDTRANS && v != KK_M4B_MODE_TRANSONLY))
			ret = -EINVAL;
		else {
			WRITE_ONCE(g_m4.bd_mode, (u8)v);
			ret = 0;
		}
#endif
	} else if (sysfs_streq(buf, "tx_sinama")) {
		u8 pkt[32];
		u32 plen = kk_m4b_sinama_ipv4_kur(pkt, sizeof(pkt));

		ret = m4b_tx_gonder_ham(pkt, plen);
	} else if (sysfs_streq(buf, "rx_yokla")) {
#ifdef CONFIG_KK_MODEM_M5B
		if (g_m4.rx_thread) {
			ret = -EBUSY;
		} else {
			ret = m4b_rx_yokla_ic();
			if (ret > 0)
				ret = 0;
		}
#else
		ret = m4b_rx_yokla_ic();
#endif
#endif
	} else {
		ret = -EINVAL;
	}
	mutex_unlock(&g_m4_lock);
	return ret ? ret : len;
}

ssize_t kk_tz_m4_yazmalar_show(char *buf)
{
	unsigned int n, i, first;
	ssize_t off = 0;

	mutex_lock(&g_m4_lock);
	n = min_t(unsigned int, g_m4.kayit_n, KK_M4_LOG_MAX);
	first = g_m4.kayit_n - n;
	for (i = first; i < g_m4.kayit_n && off < PAGE_SIZE - 80; i++) {
		const struct kk_m4_kayit *k = &g_m4.kayit[i % KK_M4_LOG_MAX];

		off += scnprintf(buf + off, PAGE_SIZE - off,
				 "#%u %s+0x%x=%08x ok=%08x g=%u\n",
				 i, m4_blok_ad((enum kk_m4_blok)k->blok),
				 k->off, k->val, k->ok, k->geri_ok);
	}
	mutex_unlock(&g_m4_lock);
	return off;
}

#ifdef CONFIG_KK_MODEM_M4_SAHTE
static ssize_t sahte_m4_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return kk_tz_m4_show(buf);
}
static ssize_t sahte_m4_store(struct kobject *kobj, struct kobj_attribute *attr,
			      const char *buf, size_t len)
{
	return kk_tz_m4_store(buf, len);
}
static ssize_t sahte_m4_yaz_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return kk_tz_m4_yazmalar_show(buf);
}

static struct kobj_attribute sahte_m4_attr = __ATTR(m4, 0600, sahte_m4_show, sahte_m4_store);
static struct kobj_attribute sahte_m4_yaz_attr = __ATTR(m4_yazmalar, 0400, sahte_m4_yaz_show, NULL);
static struct attribute *sahte_m4_attrs[] = {
	&sahte_m4_attr.attr,
	&sahte_m4_yaz_attr.attr,
	NULL,
};
static const struct attribute_group sahte_m4_group = { .attrs = sahte_m4_attrs };

static int __init kk_m4_sahte_init(void)
{
	int ret;

	m4_sahte_sifirla();
	g_m4_sahte_kobj = kobject_create_and_add("kk_m4", kernel_kobj);
	if (g_m4_sahte_kobj) {
		ret = sysfs_create_group(g_m4_sahte_kobj, &sahte_m4_group);
		if (ret)
			pr_err("kk_m4: sahte sysfs hata=%d\n", ret);
	}

	if (!kk_m4_sahte_ototest)
		return 0;

	mutex_lock(&g_m4_lock);
	/* Negative tests: CCPU-owned offsets must all be refused (-EPERM) */
	if (m4_yaz(KK_M4_BLOK_IPF, KK_M4_IPF_CTRL, 0, false) != -EPERM ||
	    m4_yaz(KK_M4_BLOK_IPF, 0x000u, 1u, false) != -EPERM ||
	    m4_yaz(KK_M4_BLOK_PSAM, KK_M4_PSAM_EN, 0u, false) != -EPERM ||
	    m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_INIT_CCORE, 0u, false) != -EPERM ||
	    m4_yaz(KK_M4_BLOK_DDR, KK_M4_SHM_OFF_REGSZ_AC_PSAM, 0u, false) != -EPERM) {
		pr_err("kk_m4: SAHTE_OTOTEST HATA (red testi basarisiz)\n");
		mutex_unlock(&g_m4_lock);
		return 0;
	}

	ret = m4_kur_ic();
	if (ret) {
		pr_err("kk_m4: SAHTE_OTOTEST HATA kur=%d\n", ret);
		mutex_unlock(&g_m4_lock);
		return 0;
	}
	ret = m4_adq_doldur_ic();
	if (ret || g_m4.psam_adq0_stat != 0x08u || g_m4.psam_adq1_stat != 0x08u) {
		pr_err("kk_m4: SAHTE_OTOTEST HATA adq_doldur=%d stat=%x/%x\n",
		       ret, g_m4.psam_adq0_stat, g_m4.psam_adq1_stat);
		(void)m4_durdur_ic();
		mutex_unlock(&g_m4_lock);
		return 0;
	}
#ifdef CONFIG_KK_MODEM_M4B
	ret = m4b_rmnet_ac_ic();
	if (ret) {
		pr_err("kk_m4: SAHTE_OTOTEST HATA rmnet_ac=%d\n", ret);
		(void)m4_durdur_ic();
		mutex_unlock(&g_m4_lock);
		return 0;
	}
	{
		u8 pkt[32];
		u32 plen = kk_m4b_sinama_ipv4_kur(pkt, sizeof(pkt));

		ret = m4b_tx_gonder_ham(pkt, plen);
		if (!ret)
			ret = m4b_rx_yokla_ic();
	}
	if (ret || g_m4.tx_say != 1u || g_m4.rx_say != 1u) {
		pr_err("kk_m4: SAHTE_OTOTEST HATA m4b tx/rx ret=%d tx=%u rx=%u\n",
		       ret, g_m4.tx_say, g_m4.rx_say);
		(void)m4_durdur_ic();
		mutex_unlock(&g_m4_lock);
		return 0;
	}
#endif
	ret = m4_durdur_ic();
	if (ret || !g_m4.geri_ok || g_m4.psam_adq0_stat != 0x05u ||
	    g_sahte_shm[KK_M4_SHM_OFF_REGSZ_AC_PSAM / 4u] != 0x00d30000u ||
	    g_sahte_shm[KK_M4_SHM_OFF_INIT_CCORE / 4u] != KK_M4_IPF_PWR_UP) {
		pr_err("kk_m4: SAHTE_OTOTEST HATA durdur=%d geri_ok=%d\n",
		       ret, g_m4.geri_ok ? 1 : 0);
		mutex_unlock(&g_m4_lock);
		return 0;
	}
	pr_info("kk_m4: SAHTE_OTOTEST TAMAM (yazma=%u red=%u geri_ok=%d perstat0=%08x)\n",
		g_m4.yazma_say, g_m4.red_say, g_m4.geri_ok ? 1 : 0, g_m4.son_perstat0);
	mutex_unlock(&g_m4_lock);
	return 0;
}
late_initcall(kk_m4_sahte_init);
#endif
