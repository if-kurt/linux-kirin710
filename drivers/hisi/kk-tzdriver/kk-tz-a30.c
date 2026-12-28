// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G108 M-A3 A3-0: read-only baseline of the AP-side modem handshake areas, before any CCPU start.
 * Every address below is one the 4.9 vendor kernel reads from the normal world (source lines in the comments);
 * nothing is written, no FIFO or read-to-clear register is touched, the modem-s region (0x20000000-0x294fffff) and
 * the lpmcu reserved region (0x138c0000) are not read. Each area is mapped only for the read and unmapped again.
 *
 *  - NV global info, shared DDR 0x10000000 (SHM_OFFSET_NV 0), first 5 words: ddr_read, nvdload_boot_state,
 *    acore_init_state, ccore_init_state, mcore_init_state (bsp_nvim.h nv_global_ddr_info_stru; 4.9 reads
 *    acore_init_state in nv_base.c:485, :572). Mapped write-combined as 4.9 s_memory.c:77 maps shared DDR.
 *  - ICC first channel FIFO header, 0x1070F000 + 0x20 (SHM_OFFSET_ICC 0x70F000, ICC_DBG_MSG_LEN_IN_DDR 0x20,
 *    icc_platform.h:95; channel DRV, rx_fifo_first = 1 -> AP receive FIFO first): magic, size, write, read
 *    (struct icc_channel_fifo, bsp_icc.h:360-367; 4.9 reads them in icc_core.c:289-290, :459).
 *  - Version info, 0x1080E2D4 (SHM_OFFSET_VERSION), 28 bytes = BSP_VERSION_INFO_S (bsp_version.h:123-139;
 *    4.9 version_balong.c:291-293 reads version_magic).
 *  - scbakdata13, SCTRL AO 0xFFF0A000 + 0x440 (4.9 bsp_reset.h:206 readl; DT cp_reset scbakdata13 = 0x440).
 *
 * G109 (A3-0b): every ICC channel FIFO header pair (magic, size, write, read; data is never read). Addresses follow the
 * 4.9 layout loop icc_core.c:740-800 over the 4.9 DT icc_channels_sddr_app children (in DT order, "unused" skipped,
 * fifo header 0x14 bytes, rx_fifo_first 1: receive FIFO first); 4.9 reads both headers (icc_core.c:289-290, 403, 459
 * receive; send side read/write indices when queuing). "a30ipc": IPC (0xFF011000) ACORE (core 0) INT_MASK 0x404 and
 * INT_STAT 0x408, both read by 4.9 (ipc_balong.c:97, 183-184, 195); the clear register 0x40C and RAW 0x400 are not
 * touched (RAW is the send register; 4.9 never reads it).
 *
 * G110: receive FIFO contents (CCPU -> AP) of DRV, RFILE and GUOM4 as binary sysfs files a30_drv / a30_rfile /
 * a30_guom4: bytes [0, write) of the FIFO data area, capped at the FIFO size and at 16 KB. 4.9 reads exactly this
 * area: fifo_get(), base = fifo + sizeof(struct icc_channel_fifo) = header + 0x14 (icc_core.c:119, 148; struct
 * bsp_icc.h:360-367). Only after the header reads SIGN/UNSIGN magic; the read index is not advanced (nothing written).
 */
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/minmax.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/spmi.h>
#include <linux/sysfs.h>

#include "kk-tz-baslat.h"

#define KK_A30_NV_PHYS		0x10000000UL
#define KK_A30_NV_WORDS		5
#define KK_A30_ICC_PHYS		(0x10000000UL + 0x70F000UL + 0x20UL)
#define KK_A30_ICC_WORDS	4
#define KK_A30_VER_PHYS		(0x10000000UL + 0x80E2D4UL)
#define KK_A30_VER_WORDS	7
#define KK_A30_SCBAK_PHYS	(0xFFF0A000UL + 0x440UL)

static int kk_a30_kelimeler(unsigned long fiz, unsigned int n, bool ddr, u32 *v)
{
	void __iomem *b = ddr ? ioremap_wc(fiz, n * 4) : ioremap(fiz, n * 4);
	unsigned int i;

	if (!b)
		return -ENOMEM;
	for (i = 0; i < n; i++)
		v[i] = readl(b + i * 4);
	iounmap(b);
	return 0;
}

/* G109: name, receive FIFO, send FIFO (physical), from the 4.9 DT channel table with the 4.9 layout loop */
static const struct {
	const char *ad;
	unsigned long al, gon;
} kk_a30_icc[] = {
	{ "DRV", 0x1070f020, 0x10710034 }, { "RFILE", 0x10711048, 0x1071205c }, { "NV", 0x10713070, 0x10714084 },
	{ "GUOM0", 0x10715098, 0x107190ac }, { "GUOM1", 0x1071d0c0, 0x1071d0d4 }, { "GUOM2", 0x1071d0e8, 0x1071d0fc },
	{ "GUOM3", 0x1071d110, 0x1071d124 }, { "GUOM4", 0x1071d138, 0x1073d14c }, { "GUOM5", 0x1075d160, 0x1075d174 },
	{ "CSHELL", 0x1075d188, 0x1075f19c }, { "PANRPC", 0x107611b0, 0x107621c4 }, { "CM", 0x107631d8, 0x107633ec },
	{ "A-M", 0x10763600, 0x10763814 }, { "C-HIFI-VOS", 0x10763a28, 0x1076523c },
	{ "C-HIFI-TPHY", 0x10766a50, 0x10768264 }, { "VT_VOIP", 0x1076aa8c, 0x10769a78 },
	{ "IPC_EXTEND", 0x1076baa0, 0x1076bcb4 }, { "DYNAMIC", 0x1076bec8, 0x1076c0dc },
};

/* G110: FIFO data dump (read only) */
#define KK_A30_FIFO_BASLIK	0x14
#define KK_A30_FIFO_SINIR	0x4000
#define KK_A30_SIGN		0x87651234
#define KK_A30_UNSIGN		0xabcd8765

static ssize_t kk_a30_fifo_oku(unsigned int idx, char *buf, loff_t off, size_t count)
{
	u32 h[4];
	unsigned int len;
	void __iomem *b;

	if (kk_a30_kelimeler(kk_a30_icc[idx].al, 4, true, h))
		return -ENOMEM;
	if (h[0] != KK_A30_SIGN && h[0] != KK_A30_UNSIGN)
		return -ENODATA;
	len = min3(h[2], h[1], (u32)KK_A30_FIFO_SINIR);
	if (off < 0 || off >= len)
		return 0;
	count = min_t(size_t, count, len - off);
	b = ioremap_wc(kk_a30_icc[idx].al + KK_A30_FIFO_BASLIK + off, count);
	if (!b)
		return -ENOMEM;
	memcpy_fromio(buf, b, count);
	iounmap(b);
	return count;
}

#define KK_A30_FIFO_ATTR(ad, idx)									\
static ssize_t ad##_read(struct file *f, struct kobject *k, struct bin_attribute *a, char *buf, loff_t off,	\
			 size_t count)									\
{													\
	return kk_a30_fifo_oku(idx, buf, off, count);							\
}													\
static struct bin_attribute ad##_attr = __BIN_ATTR(ad, 0400, ad##_read, NULL, KK_A30_FIFO_SINIR)

KK_A30_FIFO_ATTR(a30_drv, 0);
KK_A30_FIFO_ATTR(a30_rfile, 1);
KK_A30_FIFO_ATTR(a30_guom4, 7);

struct bin_attribute *kk_tz_a30_bin[] = { &a30_drv_attr, &a30_rfile_attr, &a30_guom4_attr,
					  &kk_tz_icc_guom4_attr, &kk_tz_icc_drv_attr,
#ifdef CONFIG_KK_MODEM_RFILE_RAM
					  &kk_tz_icc_rfile_al_attr, &kk_tz_icc_rfile_cnf_attr,
#endif
					  NULL };	/* G111/G176: + ICC copies & RAM-RFILE bridge */

#define KK_A30_IPC_PHYS		0xFF011000UL
#define KK_A30_IPC_MASK0	0x404
#define KK_A30_IPC_STAT0	0x408

ssize_t kk_tz_a30_ipc_goster(char *buf)
{
	void __iomem *b = ioremap(KK_A30_IPC_PHYS, 0x1000);
	u32 m, st;

	if (!b)
		return scnprintf(buf, PAGE_SIZE, "ipc eslenemedi\n");
	m = readl(b + KK_A30_IPC_MASK0);
	st = readl(b + KK_A30_IPC_STAT0);
	iounmap(b);
	return scnprintf(buf, PAGE_SIZE, "ipc %08lx acore int_mask=%08x int_stat=%08x\n", KK_A30_IPC_PHYS, m, st);
}

ssize_t kk_tz_a30_goster(char *buf)
{
	u32 v[8];
	int n = 0, i;

	if (!kk_a30_kelimeler(KK_A30_NV_PHYS, KK_A30_NV_WORDS, true, v))
		n += scnprintf(buf + n, PAGE_SIZE - n,
			       "nv %08lx ddr_read=%08x nvdload=%08x acore_init=%08x ccore_init=%08x mcore_init=%08x\n",
			       KK_A30_NV_PHYS, v[0], v[1], v[2], v[3], v[4]);
	else
		n += scnprintf(buf + n, PAGE_SIZE - n, "nv eslenemedi\n");
	if (!kk_a30_kelimeler(KK_A30_ICC_PHYS, KK_A30_ICC_WORDS, true, v))
		n += scnprintf(buf + n, PAGE_SIZE - n, "icc %08lx (DRV ilk fifo) magic=%08x size=%08x write=%08x read=%08x\n",
			       KK_A30_ICC_PHYS, v[0], v[1], v[2], v[3]);
	else
		n += scnprintf(buf + n, PAGE_SIZE - n, "icc eslenemedi\n");
	if (!kk_a30_kelimeler(KK_A30_VER_PHYS, KK_A30_VER_WORDS, true, v)) {
		n += scnprintf(buf + n, PAGE_SIZE - n, "version %08lx", KK_A30_VER_PHYS);
		for (i = 0; i < KK_A30_VER_WORDS; i++)
			n += scnprintf(buf + n, PAGE_SIZE - n, " %08x", v[i]);
		n += scnprintf(buf + n, PAGE_SIZE - n, " (magic=%04x)\n", v[5] >> 16);
	} else {
		n += scnprintf(buf + n, PAGE_SIZE - n, "version eslenemedi\n");
	}
	for (i = 0; i < ARRAY_SIZE(kk_a30_icc); i++) {
		u32 r[4], g[4];

		if (kk_a30_kelimeler(kk_a30_icc[i].al, 4, true, r) || kk_a30_kelimeler(kk_a30_icc[i].gon, 4, true, g)) {
			n += scnprintf(buf + n, PAGE_SIZE - n, "icc %s eslenemedi\n", kk_a30_icc[i].ad);
			continue;
		}
		n += scnprintf(buf + n, PAGE_SIZE - n, "icc %s al %08x/%x w=%x r=%x | gon %08x/%x w=%x r=%x\n", kk_a30_icc[i].ad,
			       r[0], r[1], r[2], r[3], g[0], g[1], g[2], g[3]);
	}
	if (!kk_a30_kelimeler(KK_A30_SCBAK_PHYS, 1, false, v))
		n += scnprintf(buf + n, PAGE_SIZE - n, "scbakdata13 %08lx = %08x\n", KK_A30_SCBAK_PHYS, v[0]);
	else
		n += scnprintf(buf + n, PAGE_SIZE - n, "scbakdata13 eslenemedi\n");
	/* G161 M-1 d1: tek ofset CRG PERCLKEN0 (0xFFF35008) salt okuma -> yalniz clk_ipf=1 ise IPF + DDR */
	{
		u32 per0 = 0;
		if (!kk_a30_kelimeler(0xFFF35008UL, 1, false, &per0)) {
			int cipf = !!(per0 & 0x80u), cpsam = !!(per0 & 0x100u);
			n += scnprintf(buf + n, PAGE_SIZE - n, "m1_crg perclken0=%08x clk_ipf=%d clk_psam=%d\n",
				       per0, cipf, cpsam);
			if (cipf) {
				u32 ver = 0, en = 0, ist = 0;
				void __iomem *ipf = ioremap(0xFF038000UL, 0x100);
				if (ipf) {
					ver = readl(ipf + 0x20);
					en = readl(ipf + 0x0C);
					ist = readl(ipf + 0x40);
					iounmap(ipf);
					n += scnprintf(buf + n, PAGE_SIZE - n,
						       "m1_ipf ver=%08x en_state=%08x int_state=%08x\n",
						       ver, en, ist);
				}
			} else {
				n += scnprintf(buf + n, PAGE_SIZE - n, "m1_ipf clk_kapali (okunmadi)\n");
			}
		}
		if (!kk_a30_kelimeler(0x1079A000UL, 8, true, v))
			n += scnprintf(buf + n, PAGE_SIZE - n,
				       "m1_ddr_ipf 1079a000 %08x %08x %08x %08x %08x %08x %08x %08x\n",
				       v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
		if (!kk_a30_kelimeler(0x1079C000UL, 4, true, v))
			n += scnprintf(buf + n, PAGE_SIZE - n,
				       "m3_ddr_regsz 1079c000 %08x %08x %08x %08x\n",
				       v[0], v[1], v[2], v[3]);
		if (!kk_a30_kelimeler(0x1079C410UL, 4, true, v))
			n += scnprintf(buf + n, PAGE_SIZE - n,
				       "m3_ddr_initst 1079c410 acore=%08x ccore=%08x modem=%08x save=%08x\n",
				       v[0], v[1], v[2], v[3]);
		if (!kk_a30_kelimeler(0x107AA000UL, 4, true, v))
			n += scnprintf(buf + n, PAGE_SIZE - n,
				       "m1_ddr_psam 107aa000 %08x %08x %08x %08x\n",
				       v[0], v[1], v[2], v[3]);
	}
	return n;
}

/*
 * G162 M-2 / G163 M-3: gated CRG PEREN0 (0xFFF35000 + 0x00, W1S) bit 7 (clk_ipf) + bit 8 (clk_psam),
 * PERSTAT0 (+0x08) readback, single-offset RO on IPF (0xFF038000) and PSAM (0xFF040000),
 * then PERDIS0 (+0x04, W1C) restore + readback. Zero IPF/PSAM writes.
 */
#define KK_M2_CRG_PHYS		0xFFF35000UL
#define KK_M2_PEREN0		0x00
#define KK_M2_PERDIS0		0x04
#define KK_M2_PERSTAT0		0x08
#define KK_M2_CLK_MASK		0x180u	/* bit 7 clk_ipf + bit 8 clk_psam */
#define KK_M2_IPF_PHYS		0xFF038000UL
#define KK_M2_IPF_EN		0x0C
#define KK_M2_IPF_GATE		0x10
#define KK_M2_IPF_CTRL		0x14
#define KK_M2_IPF_VER		0x20
#define KK_M2_IPF_IST		0x40
#define KK_M2_IPF_CH0_CNT	0x8C
#define KK_M2_IPF_CH1_CNT	0x90
#define KK_M2_PSAM_PHYS		0xFF040000UL
#define KK_M2_PSAM_CFG		0x04
#define KK_M2_PSAM_VER		0x08
#define KK_M2_PSAM_EN		0x0C
#define KK_M2_PSAM_INT0		0x40
#define KK_M2_PSAM_ADQ_CTRL	0x284
#define KK_M2_PSAM_ADQ0_STAT	0x294
#define KK_M2_PSAM_ADQ1_STAT	0x2A4

static DEFINE_MUTEX(g_m2_lock);
static struct {
	unsigned int say;
	u32 once, ac_mask, acik, son;
	bool ipf_ok, psam_ok, geri_ok;
	u32 ipf_ver, ipf_en, ipf_gate, ipf_ctrl, ipf_ist, ipf_ch0, ipf_ch1;
	u32 psam_ver, psam_en, psam_cfg, psam_int0, psam_adq_ctrl, psam_adq0, psam_adq1;
} g_m2;

ssize_t kk_tz_m2_show(char *buf)
{
	ssize_t n;

	mutex_lock(&g_m2_lock);
	if (!g_m2.say) {
		n = scnprintf(buf, PAGE_SIZE, "tetiklenmedi ('oku' yaz)\n");
	} else {
		n = scnprintf(buf, PAGE_SIZE,
			      "say=%u once=%08x ac_mask=%08x acik=%08x son=%08x geri_ok=%d "
			      "ipf_ok=%d ipf_ver=%08x ipf_en=%08x ipf_gate=%08x ipf_ctrl=%08x "
			      "ipf_ist=%08x ipf_ch0=%08x ipf_ch1=%08x "
			      "psam_ok=%d psam_ver=%08x psam_en=%08x psam_cfg=%08x psam_int0=%08x "
			      "psam_adq_ctrl=%08x psam_adq0=%08x psam_adq1=%08x\n",
			      g_m2.say, g_m2.once, g_m2.ac_mask, g_m2.acik, g_m2.son,
			      g_m2.geri_ok ? 1 : 0,
			      g_m2.ipf_ok ? 1 : 0, g_m2.ipf_ver, g_m2.ipf_en,
			      g_m2.ipf_gate, g_m2.ipf_ctrl, g_m2.ipf_ist, g_m2.ipf_ch0, g_m2.ipf_ch1,
			      g_m2.psam_ok ? 1 : 0, g_m2.psam_ver, g_m2.psam_en,
			      g_m2.psam_cfg, g_m2.psam_int0, g_m2.psam_adq_ctrl, g_m2.psam_adq0, g_m2.psam_adq1);
	}
	mutex_unlock(&g_m2_lock);
	return n;
}

ssize_t kk_tz_m2_store(const char *buf, size_t len)
{
	void __iomem *crg, *ipf = NULL, *psam = NULL;
	u32 once, ac_mask, acik, son;
	u32 ipf_ver = 0, ipf_en = 0, ipf_gate = 0, ipf_ctrl = 0, ipf_ist = 0, ipf_ch0 = 0, ipf_ch1 = 0;
	u32 psam_ver = 0, psam_en = 0, psam_cfg = 0, psam_int0 = 0;
	u32 psam_adq_ctrl = 0, psam_adq0 = 0, psam_adq1 = 0;
	bool ipf_ok = false, psam_ok = false;

	if (!sysfs_streq(buf, "oku"))
		return -EINVAL;

	mutex_lock(&g_m2_lock);
	if (g_m2.say >= 4) {
		mutex_unlock(&g_m2_lock);
		return -EBUSY;
	}

	crg = ioremap(KK_M2_CRG_PHYS, 0x10);
	if (!crg) {
		mutex_unlock(&g_m2_lock);
		return -ENOMEM;
	}

	once = readl(crg + KK_M2_PERSTAT0);
	ac_mask = KK_M2_CLK_MASK & ~once;
	if (ac_mask) {
		writel(ac_mask, crg + KK_M2_PEREN0);
		udelay(10);
	}
	acik = readl(crg + KK_M2_PERSTAT0);

	if ((acik & 0x80u) == 0x80u) {
		ipf = ioremap(KK_M2_IPF_PHYS, 0x100);
		if (ipf) {
			ipf_ver = readl(ipf + KK_M2_IPF_VER);
			ipf_en = readl(ipf + KK_M2_IPF_EN);
			ipf_gate = readl(ipf + KK_M2_IPF_GATE);
			ipf_ctrl = readl(ipf + KK_M2_IPF_CTRL);
			ipf_ist = readl(ipf + KK_M2_IPF_IST);
			ipf_ch0 = readl(ipf + KK_M2_IPF_CH0_CNT);
			ipf_ch1 = readl(ipf + KK_M2_IPF_CH1_CNT);
			ipf_ok = true;
			iounmap(ipf);
		}
	}
	if ((acik & 0x100u) == 0x100u) {
		psam = ioremap(KK_M2_PSAM_PHYS, 0x300);
		if (psam) {
			psam_ver = readl(psam + KK_M2_PSAM_VER);
			psam_en = readl(psam + KK_M2_PSAM_EN);
			psam_cfg = readl(psam + KK_M2_PSAM_CFG);
			psam_int0 = readl(psam + KK_M2_PSAM_INT0);
			psam_adq_ctrl = readl(psam + KK_M2_PSAM_ADQ_CTRL);
			psam_adq0 = readl(psam + KK_M2_PSAM_ADQ0_STAT);
			psam_adq1 = readl(psam + KK_M2_PSAM_ADQ1_STAT);
			psam_ok = true;
			iounmap(psam);
		}
	}

	if (ac_mask) {
		writel(ac_mask, crg + KK_M2_PERDIS0);
		udelay(10);
	}
	son = readl(crg + KK_M2_PERSTAT0);
	iounmap(crg);

	g_m2.say++;
	g_m2.once = once;
	g_m2.ac_mask = ac_mask;
	g_m2.acik = acik;
	g_m2.son = son;
	g_m2.ipf_ok = ipf_ok;
	g_m2.ipf_ver = ipf_ver;
	g_m2.ipf_en = ipf_en;
	g_m2.ipf_gate = ipf_gate;
	g_m2.ipf_ctrl = ipf_ctrl;
	g_m2.ipf_ist = ipf_ist;
	g_m2.ipf_ch0 = ipf_ch0;
	g_m2.ipf_ch1 = ipf_ch1;
	g_m2.psam_ok = psam_ok;
	g_m2.psam_ver = psam_ver;
	g_m2.psam_en = psam_en;
	g_m2.psam_cfg = psam_cfg;
	g_m2.psam_int0 = psam_int0;
	g_m2.psam_adq_ctrl = psam_adq_ctrl;
	g_m2.psam_adq0 = psam_adq0;
	g_m2.psam_adq1 = psam_adq1;
	g_m2.geri_ok = ((son & KK_M2_CLK_MASK) == (once & KK_M2_CLK_MASK));

	pr_info("kk_tz: m2 #%u once=%08x ac_mask=%08x acik=%08x son=%08x geri_ok=%d ipf=%d(%08x/%08x) psam=%d(%08x/%08x)\n",
		g_m2.say, once, ac_mask, acik, son, g_m2.geri_ok ? 1 : 0,
		ipf_ok ? 1 : 0, ipf_ver, ipf_en,
		psam_ok ? 1 : 0, psam_ver, psam_en);

	mutex_unlock(&g_m2_lock);
	return len;
}

/* G178 B: read-only single-offset SIM/SCI0/PMIC/LDO31 reference dump (0 hardware writes) */
ssize_t kk_tz_sim_ref_show(char *buf)
{
	static const u16 pm_regs[] = { 0x07, 0x19, 0x52, 0x1A, 0x53, 0x153, 0x155, 0x18D, 0x19C, 0x2E, 0x66 };
	static const char * const pm_names[] = {
		"st1_07", "ldo11_on_19", "ldo11_vset_52", "ldo12_on_1a", "ldo12_vset_53",
		"sim_ctrl_153", "sim_deb_155", "irqm3_18d", "irq3_19c", "ldo31_on_2e", "ldo31_vset_66"
	};
	void __iomem *sc = NULL, *crg = NULL, *gp = NULL;
	u32 sc_en0 = 0, sc_st0 = 0, sc_rst0 = 0;
	u32 c_en0 = 0, c_en1 = 0, c_en2 = 0, c_en4 = 0, c_en7 = 0;
	int det_val = -1;
	struct device_node *np;
	struct spmi_device *sd = NULL;
	struct regmap *rm = NULL;
	unsigned int v = 0;
	int i, n = 0;

	sc = ioremap(0xFFF0A000UL, 0x420);
	if (sc) {
		sc_en0  = readl(sc + 0x168);
		sc_st0  = readl(sc + 0x16C);
		sc_rst0 = readl(sc + 0x208);
		iounmap(sc);
	}
	crg = ioremap(0xFFF35000UL, 0x430);
	if (crg) {
		c_en0 = readl(crg + 0x008);
		c_en1 = readl(crg + 0x018);
		c_en2 = readl(crg + 0x028);
		c_en4 = readl(crg + 0x048);
		c_en7 = readl(crg + 0x428);
		iounmap(crg);
	}
	if ((sc_en0 >> 14) & 1) {
		gp = ioremap(0xFFF0E000UL, 0x400);
		if (gp) {
			det_val = (readl(gp + (1u << (6 + 2))) >> 6) & 1;
			iounmap(gp);
		}
	}

	n += scnprintf(buf + n, PAGE_SIZE - n,
		       "sctrl en0=0x%08x(sci0=%u sci1=%u) st0=0x%08x(sci0=%u sci1=%u) rst0=0x%08x(sci0=%u sci1=%u) sim_det_g25p6=%d\n",
		       sc_en0, (sc_en0 >> 23) & 1, (sc_en0 >> 24) & 1,
		       sc_st0, (sc_st0 >> 23) & 1, (sc_st0 >> 24) & 1,
		       sc_rst0, (sc_rst0 >> 23) & 1, (sc_rst0 >> 24) & 1, det_val);
	n += scnprintf(buf + n, PAGE_SIZE - n,
		       "crg en0=0x%08x en1=0x%08x en2=0x%08x en4=0x%08x en7=0x%08x\n",
		       c_en0, c_en1, c_en2, c_en4, c_en7);

	np = of_find_compatible_node(NULL, NULL, "karakutu,spmi-syscon");
	if (np) {
		sd = spmi_find_device_by_of_node(np);
		of_node_put(np);
	}
	if (sd)
		rm = dev_get_regmap(&sd->dev, NULL);

	n += scnprintf(buf + n, PAGE_SIZE - n, "pmic:");
	if (!rm) {
		n += scnprintf(buf + n, PAGE_SIZE - n, " REGMAP_YOK\n");
	} else {
		for (i = 0; i < ARRAY_SIZE(pm_regs); i++) {
			if (regmap_read(rm, pm_regs[i], &v) == 0)
				n += scnprintf(buf + n, PAGE_SIZE - n, " %s=0x%02x", pm_names[i], v);
			else
				n += scnprintf(buf + n, PAGE_SIZE - n, " %s=ERR", pm_names[i]);
		}
		n += scnprintf(buf + n, PAGE_SIZE - n, "\n");
	}
	if (sd)
		put_device(&sd->dev);
	return n;
}
