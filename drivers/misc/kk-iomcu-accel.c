// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G160-A: Kirin 710 IOMCU (Sensorhub) minimal ivmeolcer (TAG_ACCEL) istemcisi.
 *
 * Guvenlik kapilari (PLAN-ONAY-ISTEK SH0-SH6):
 * - Acilista (probe) SIFIR donanim erisimi (ne ioremap, ne okuma, ne yazma, ne IRQ).
 * - Yalniz sysfs "komut" uzerinden tek tek adimlarla calisir:
 *     sh0       -> AO-IPC (0xfff22000) tek ofset + CONFIG_ON_DDR (0x137bf000) salt okuma
 *     sh1       -> CONFIG_ON_DDR sifirlama + log_level=3 + timestamp_base + geri okuma
 *     sh2       -> AO-IPC LOCK (+0xa00) yalniz kilitliyse 0x1acce551 + geri okuma
 *     sh3       -> AO_MBX1 IRQ + AO_MBX0 STARTUP_IOM3_CMD (0x00070001) -> ST_MINSYSREADY (2 sn)
 *     sh4       -> I2C bus 0 salt okuma: 0x68/0x00 (BMI160=0xd1) ve 0x6a/0x0f (LSM6DS3=0x6a)
 *     sh5       -> CMD_SYS_DYNLOAD_REQ {0, 33|34} -> ST_MCUREADY (3 sn)
 *     sh6_ac    -> TAG_ACCEL param + OPEN + INTERVAL 250 ms -> xyz sysfs
 *     sh6_kapat -> TAG_ACCEL CLOSE
 *     temizle   -> CLOSE (aciksa) + IRQ serbest + iounmap
 * - PMIC yazmasi YOK; iomcu_crgctrl / sec_tzpc / p39 sensorhub dokunusu YOK;
 *   IOMCU reset/yeniden baslatma YOK; diger sensorler hic acilmaz.
 */
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <clocksource/arm_arch_timer.h>
#include "kk-iomcu-accel-prot.h"

/* HiIPCV230 AO-IPC (0xfff22000): ao-mailbox-0 TX (AP b1 -> IOMCU b0), ao-mailbox-1 RX (IOMCU b0 -> AP b1) */
#define AO_MB_SRC(c)		(((c) << 6) + 0x00u)
#define AO_MB_DSET(c)		(((c) << 6) + 0x04u)
#define AO_MB_MODE(c)		(((c) << 6) + 0x10u)
#define AO_MB_IMASK(c)		(((c) << 6) + 0x14u)
#define AO_MB_ICLR(c)		(((c) << 6) + 0x18u)
#define AO_MB_SEND(c)		(((c) << 6) + 0x1Cu)
#define AO_MB_DATA(c, i)	(((c) << 6) + 0x20u + ((i) << 2))
#define AO_MB_LOCK		0xA00u
#define AO_MB_UNLOCK_KEY	0x1ACCE551u

#define AO_MB_IDLE		BIT(4)
#define AO_MB_DEST		BIT(6)
#define AO_MB_ACK		BIT(7)
#define AO_MB_AUTO_ACK		BIT(0)

#define AO_MB_TX		0u	/* ao-mailbox-0 */
#define AO_MB_RX		1u	/* ao-mailbox-1 */
#define AO_BIT_IOMCU		0u
#define AO_BIT_AP		1u
#define AO_MB_CAP		8u

/* 4.9 struct CONFIG_ON_DDR (contexthub_boot.h:155-199) birebir AArch64 duzeni */
struct kk_cfg_ddr {
	u8 dump_config[96];	/* dump_config_t: 32 B baslik + 16*4 B elements = 96 B (0x00..0x5F) */
	u32 log_mutex;		/* log_buff_t: 24 B (0x60..0x77) */
	u16 log_idx;
	u16 log_pp;
	u32 log_buff;
	u32 log_cnt;
	u32 log_ddr_idx;
	u32 log_last_idx;
	u8 wrong_wakeup[104];	/* wrong_wakeup_msg_t: 104 B (0x78..0xDF) */
	u32 log_level;		/* 0xE0 */
	u32 gyro_off[3];	/* 0xE4..0xEF */
	u8 modem_open;		/* 0xF0 */
	u8 pad[7];		/* 0xF1..0xF7 */
	u64 rsv;		/* 0xF8..0xFF */
	u64 ts_syscnt;		/* 0x100 */
	u64 ts_kernel_ns;	/* 0x108 */
	u64 iomcu_syscnt;	/* 0x110 */
	u64 iomcu_kernel_ns;	/* 0x118 */
	u32 iomcu_32k;		/* 0x120 */
};

/* 4.9 iomcu_ddr_map.h:44: DDR_LOG_BUFF_ADDR_AP = DDR_SHMEM_ADDR_AP = 0x13740000 (sensorhub-share-mem) */
#define KK_DDR_LOG_PHYS		0x13740000UL
#define KK_DDR_LOG_SIZE		0x8000u
/* 4.9 iomcu_ddr_map.h:54: DDR_SHMEM_CH_SEND_ADDR_AP = 0x13704C00, SIZE = 0x1DA00 (sensorhub-shmem) */
#define KK_DDR_SHMEM_RX_PHYS	0x13704C00UL
#define KK_DDR_SHMEM_RX_SIZE	0x1DA00u
#define KK_SH_TAG_LOG_BUFF	0x8bu
#define KK_SH_CMD_LOG_FLUSH	0xf4u
#define AO_IPC_CPU1_IRST	0x80Cu

/* G165 onayli LDO24 (canli.dts ldo24@26 -> sensorhub_io_power, X_Sensor AVDD) */
#define KK_PMIC_LDO24_CTRL	0x26u	/* enable bit 0 (0x01); eco bit 4 (0x10) */
#define KK_PMIC_LDO24_EN	0x01u
#define KK_PMIC_LDO24_VSET	0x5fu	/* salt okunur: mask 0x07, 4=3.00V (0x2dc6c0) */
#define KK_PMIC_LDO24_VMASK	0x07u
#define KK_PMIC_LDO24_VSEL_3V	4u

static const u32 kk_ldo24_uv[8] = {
	2600000, 2700000, 2800000, 2850000,
	3000000, 3100000, 3200000, 3300000,
};

struct kk_sh {
	struct device *dev;
	phys_addr_t ipc_phys;
	resource_size_t ipc_size;
	phys_addr_t ddr_phys;
	resource_size_t ddr_size;
	int rx_irq;

	void __iomem *ipc;
	void __iomem *ddr;
	void __iomem *shmem;
	int irq_bagli;
	int param_gitti;
	struct mutex kilit;
	spinlock_t rx_kilit;

	/* Adim durum bayraklari */
	int sh0_ok, sh1_ok, sh2_ok, sh3_ok, sh4_ok, sh5_ok, sh6_acik;
	u32 lock_ilk, mb0_mode_ilk, mb1_mode_ilk, mb0_src_ilk, mb1_src_ilk;
	u32 ddr_ilk[4];

	/* G165 LDO24 durumu (yalniz 0x26 bit 0; 0x5f vset HIC degistirilmez) */
	struct regmap *pmic;
	int ldo24_acik_biz;
	u32 ldo24_ctrl_ilk;
	u32 ldo24_vset_ilk;

	/* Tespit edilen ivmeolcer */
	u8 cip_id_68, cip_id_6a;
	int cip_tip;		/* 0=yok, 1=bmi160(0x68), 2=lsm6ds3(0x6a) */
	u16 file_id;

	/* IPC alim & esleme */
	struct kk_sh_linker linker;
	u8 partial_order;
	u16 tranid;

	struct completion minsys_c;
	struct completion mcuready_c;
	struct completion resp_c;
	u8 resp_bekle_tag;
	u8 resp_bekle_cmd;
	u32 resp_errno;
	u8 resp_veri[32];
	u16 resp_len;
	int minsys_geldi;
	int mcuready_geldi;

	/* Son RX + sayaclar + ivme verisi */
	u32 rx_say, tx_say, acc_say, rx_hata;
	u32 son_tx_mode_ilk, son_tx_mode_son, son_tx_ack_ms;
	int son_tx_ack_ok;
	u32 son_rx[AO_MB_CAP];
	s32 acc_x, acc_y, acc_z;
	u64 acc_ts_ns;
	char son_sonuc[128];
};

static inline u32 ao_r(struct kk_sh *k, u32 off) { return readl(k->ipc + off); }
static inline void ao_w(struct kk_sh *k, u32 v, u32 off) { writel(v, k->ipc + off); }

static int ao_map_ac(struct kk_sh *k)
{
	if (!k->ipc) {
		k->ipc = ioremap(k->ipc_phys, k->ipc_size);
		if (!k->ipc)
			return -ENOMEM;
	}
	if (!k->ddr) {
		k->ddr = ioremap_wc(k->ddr_phys, k->ddr_size);
		if (!k->ddr) {
			iounmap(k->ipc);
			k->ipc = NULL;
			return -ENOMEM;
		}
	}
	if (!k->shmem) {
		k->shmem = ioremap_wc(KK_DDR_SHMEM_RX_PHYS, KK_DDR_SHMEM_RX_SIZE);
		if (!k->shmem) {
			iounmap(k->ddr);
			k->ddr = NULL;
			iounmap(k->ipc);
			k->ipc = NULL;
			return -ENOMEM;
		}
	}
	return 0;
}

static void ao_mb_birak(struct kk_sh *k)
{
	ao_w(k, ~0u, AO_MB_IMASK(AO_MB_TX));
	ao_w(k, BIT(AO_BIT_AP), AO_MB_SRC(AO_MB_TX));
	wmb();
}

static void ao_mb_hazirla(struct kk_sh *k)
{
	u64 bas_ns;

	if (ao_r(k, AO_MB_MODE(AO_MB_TX)) & AO_MB_IDLE)
		return;
	if (!(ao_r(k, AO_MB_MODE(AO_MB_TX)) & AO_MB_ACK)) {
		bas_ns = ktime_get_boottime_ns();
		while ((ktime_get_boottime_ns() - bas_ns) < 2000ULL * NSEC_PER_MSEC) {
			if (ao_r(k, AO_MB_MODE(AO_MB_TX)) & (AO_MB_ACK | AO_MB_IDLE))
				break;
			usleep_range(1500, 2500);
		}
	}
	ao_mb_birak(k);
}

static int ao_mb_gonder_raw(struct kk_sh *k, const u32 *words, unsigned int nwords)
{
	unsigned int i;
	int r;
	u64 bas_ns;
	u32 m0, m;

	if (!k->ipc || !words || nwords == 0 || nwords > AO_MB_CAP)
		return -EINVAL;
	if (ao_r(k, AO_MB_LOCK) != 0)
		return -EACCES;

	ao_mb_hazirla(k);
	for (r = 0; r < 20; r++) {
		if (ao_r(k, AO_MB_MODE(AO_MB_TX)) & AO_MB_IDLE) {
			ao_w(k, BIT(AO_BIT_AP), AO_MB_SRC(AO_MB_TX));
			if (ao_r(k, AO_MB_SRC(AO_MB_TX)) & BIT(AO_BIT_AP))
				break;
		}
		udelay(50);
	}
	if (r == 20)
		return -EBUSY;

	ao_w(k, ~0u, AO_MB_IMASK(AO_MB_TX));
	ao_w(k, ao_r(k, AO_MB_IMASK(AO_MB_TX)) & ~BIT(AO_BIT_IOMCU), AO_MB_IMASK(AO_MB_TX));
	ao_w(k, BIT(AO_BIT_IOMCU), AO_MB_DSET(AO_MB_TX));
	ao_w(k, AO_MB_AUTO_ACK, AO_MB_MODE(AO_MB_TX));
	for (i = 0; i < AO_MB_CAP; i++)
		ao_w(k, (i < nwords) ? words[i] : 0u, AO_MB_DATA(AO_MB_TX, i));
	ao_w(k, BIT(AO_BIT_AP), AO_MB_SEND(AO_MB_TX));
	k->tx_say++;

	/*
	 * G161 SH3-a: 4.9 hisi_mdev_ensure_channel (ao-mailbox-0 timeout=0x7d0=2000 ms)
	 * gibi kanali erken birakma; IOMCU AUTO_ACK (0x80) ya da IDLE (0x10) gelene kadar
	 * en cok 2000 ms tut, MODE gecisini logla, ancak sonunda ao_mb_birak() cagir.
	 */
	bas_ns = ktime_get_boottime_ns();
	m0 = ao_r(k, AO_MB_MODE(AO_MB_TX));
	m = m0;
	k->son_tx_ack_ok = 0;
	while ((ktime_get_boottime_ns() - bas_ns) < 2000ULL * NSEC_PER_MSEC) {
		m = ao_r(k, AO_MB_MODE(AO_MB_TX));
		if (m & (AO_MB_ACK | AO_MB_IDLE)) {
			k->son_tx_ack_ok = 1;
			break;
		}
		usleep_range(1000, 2000);
	}
	k->son_tx_mode_ilk = m0;
	k->son_tx_mode_son = m;
	k->son_tx_ack_ms = (u32)((ktime_get_boottime_ns() - bas_ns) / NSEC_PER_MSEC);
	dev_info(k->dev, "kk: iomcu: tx#%u ack_ok=%d ms=%u mode=0x%x->0x%x src=0x%x\n",
		 k->tx_say, k->son_tx_ack_ok, k->son_tx_ack_ms,
		 k->son_tx_mode_ilk, k->son_tx_mode_son, ao_r(k, AO_MB_SRC(AO_MB_TX)));
	ao_mb_birak(k);
	return 0;
}

static int ao_chunk_tx(const u8 *chunk, unsigned int len, void *ctx)
{
	struct kk_sh *k = ctx;
	u32 w[AO_MB_CAP];
	unsigned int nw = (len + 3u) / 4u;

	if (nw > AO_MB_CAP)
		return -EINVAL;
	memset(w, 0, sizeof(w));
	memcpy(w, chunk, len);
	return ao_mb_gonder_raw(k, w, nw);
}

static void sh_paket_isle(struct kk_sh *k, const struct kk_sh_pkt_hdr *hd)
{
	if (hd->tag == KK_SH_TAG_SYS && hd->cmd == KK_SH_CMD_SYS_STAT_REQ &&
	    hd->length >= 2u) {
		const struct kk_sh_sys_stat *st = (const struct kk_sh_sys_stat *)hd;

		dev_info(k->dev, "kk: iomcu: SYS_STATUS status=%u ver=%u\n",
			 st->status, st->version);
		if (st->status == KK_SH_ST_MINSYSREADY) {
			k->minsys_geldi = 1;
			complete(&k->minsys_c);
		} else if (st->status == KK_SH_ST_MCUREADY) {
			k->mcuready_geldi = 1;
			complete(&k->mcuready_c);
		}
		return;
	}
	if (hd->tag == KK_SH_TAG_SHAREMEM && hd->cmd == KK_SH_CMD_SHMEM_RECV &&
	    hd->length >= 24u && k->shmem) {
		const u32 *d = (const u32 *)((const u8 *)hd + sizeof(*hd));
		u32 mod_id = d[0], bsz = d[1], off = d[2], mtype = d[3], csum = d[4];
		u8 sbuf[128];

		if (mtype == 1u && bsz >= sizeof(*hd) && bsz <= sizeof(sbuf) &&
		    off <= KK_DDR_SHMEM_RX_SIZE && bsz <= KK_DDR_SHMEM_RX_SIZE - off) {
			u32 sum = 0, bi;

			memcpy_fromio(sbuf, k->shmem + off, bsz);
			for (bi = 0; bi < bsz; bi++)
				sum += sbuf[bi];
			if (sum == csum) {
				const struct kk_sh_pkt_hdr *shd = (const struct kk_sh_pkt_hdr *)sbuf;

				if (k->acc_say < 3)
					dev_info(k->dev, "kk: iomcu: shmem mod=%u sz=%u tag=0x%02x cmd=0x%02x len=%u\n",
						 mod_id, bsz, shd->tag, shd->cmd, shd->length);
				if (shd->tag == KK_SH_TAG_ACCEL && shd->cmd == KK_SH_CMD_DATA_REQ) {
					s32 x = 0, y = 0, z = 0;

					if (kk_sh_accel_veri_coz(shd, &x, &y, &z)) {
						k->acc_x = x;
						k->acc_y = y;
						k->acc_z = z;
						k->acc_ts_ns = ktime_get_boottime_ns();
						k->acc_say++;
						if (k->acc_say <= 3)
							dev_info(k->dev, "kk: iomcu: ACCEL#%u x=%d y=%d z=%d\n",
								 k->acc_say, x, y, z);
					}
				}
			} else {
				k->rx_hata++;
			}
		}
		return;
	}
	if (hd->tag == KK_SH_TAG_ACCEL && hd->cmd == KK_SH_CMD_DATA_REQ) {
		s32 x = 0, y = 0, z = 0;

		if (kk_sh_accel_veri_coz(hd, &x, &y, &z)) {
			k->acc_x = x;
			k->acc_y = y;
			k->acc_z = z;
			k->acc_ts_ns = ktime_get_boottime_ns();
			k->acc_say++;
		}
		return;
	}
	if (k->resp_bekle_tag && hd->tag == k->resp_bekle_tag &&
	    hd->cmd == k->resp_bekle_cmd) {
		const struct kk_sh_pkt_resp *rp = (const struct kk_sh_pkt_resp *)hd;

		/* 4.9 report_resp_data() (contexthub_route.c:1149): pkt_subcmd_resp_t = hd(8)+errno(4)+subcmd(4) = 16 B */
		k->resp_errno = (hd->length >= 4u) ? rp->err_no : 0u;
		if (hd->length > 8u) {
			u16 dl = hd->length - 8u;
			if (dl > sizeof(k->resp_veri))
				dl = sizeof(k->resp_veri);
			memcpy(k->resp_veri, ((const u8 *)hd) + sizeof(*rp) + 4u, dl);
			k->resp_len = dl;
		} else {
			k->resp_len = 0;
		}
		k->resp_bekle_tag = 0;
		complete(&k->resp_c);
	}
}

static irqreturn_t ao_mb_rx_irq(int irq, void *p)
{
	struct kk_sh *k = p;
	u32 m[AO_MB_CAP], imask, todo, st;
	const struct kk_sh_pkt_hdr *hd;
	unsigned long fl;
	unsigned int i;

	if (!k->ipc || !(ao_r(k, AO_MB_MODE(AO_MB_RX)) & AO_MB_DEST))
		return IRQ_NONE;

	for (i = 0; i < AO_MB_CAP; i++)
		m[i] = ao_r(k, AO_MB_DATA(AO_MB_RX, i));
	for (i = 0; i < AO_MB_CAP; i++)
		ao_w(k, 0u, AO_MB_DATA(AO_MB_RX, i));

	imask = ao_r(k, AO_MB_IMASK(AO_MB_RX));
	todo = BIT(AO_BIT_AP) & ~imask;
	if (!todo)
		todo = BIT(AO_BIT_AP);
	ao_w(k, todo, AO_MB_ICLR(AO_MB_RX));
	st = ao_r(k, AO_MB_MODE(AO_MB_RX));
	if ((st & AO_MB_DEST) && !(st & AO_MB_AUTO_ACK))
		ao_w(k, todo, AO_MB_SEND(AO_MB_RX));

	spin_lock_irqsave(&k->rx_kilit, fl);
	memcpy(k->son_rx, m, sizeof(m));
	k->rx_say++;
	if (k->rx_say <= 20)
		dev_info(k->dev, "kk: iomcu: rx#%u w0=%08x w1=%08x w2=%08x w3=%08x w4=%08x w5=%08x\n",
			 k->rx_say, m[0], m[1], m[2], m[3], m[4], m[5]);
	hd = kk_sh_birles(&k->linker, (const u8 *)m, sizeof(m));
	if (hd) {
		if (k->rx_say <= 20)
			dev_info(k->dev, "kk: iomcu: pkt tag=0x%02x cmd=0x%02x resp=%u len=%u\n",
				 hd->tag, hd->cmd, hd->resp, hd->length);
		sh_paket_isle(k, hd);
	}
	k->rx_hata = k->linker.err_cnt;
	spin_unlock_irqrestore(&k->rx_kilit, fl);
	return IRQ_HANDLED;
}

static int sh_i2c_yokla(struct kk_sh *k, u8 addr, u8 reg_off, u8 *out_val)
{
	struct kk_sh_i2c_req req;
	unsigned int len, fl;
	unsigned long flags;
	int r;

	spin_lock_irqsave(&k->rx_kilit, flags);
	reinit_completion(&k->resp_c);
	k->resp_bekle_tag = KK_SH_TAG_I2C;
	k->resp_bekle_cmd = KK_SH_CMD_I2C_TRANS_RSP;
	k->resp_errno = 0xFFFFFFFFu;
	k->resp_len = 0;
	spin_unlock_irqrestore(&k->rx_kilit, flags);

	len = kk_sh_i2c_oku_paket(&req, ++k->tranid, 0u, addr, reg_off);
	r = kk_sh_parcala_gonder(&req, len, &k->partial_order, ao_chunk_tx, k);
	if (r)
		return r;
	if (!wait_for_completion_timeout(&k->resp_c, msecs_to_jiffies(1500))) {
		spin_lock_irqsave(&k->rx_kilit, flags);
		k->resp_bekle_tag = 0;
		spin_unlock_irqrestore(&k->rx_kilit, flags);
		return -ETIMEDOUT;
	}
	if (k->resp_errno != 0 || k->resp_len < 1u)
		return -EIO;
	*out_val = k->resp_veri[0];
	(void)fl;
	return 0;
}

/* --- SH0..SH6 adim uygulayicilari --- */
static int adim_sh0(struct kk_sh *k)
{
	int i, r = ao_map_ac(k);

	if (r)
		return r;
	k->lock_ilk = ao_r(k, AO_MB_LOCK);
	k->mb0_src_ilk = ao_r(k, AO_MB_SRC(AO_MB_TX));
	k->mb0_mode_ilk = ao_r(k, AO_MB_MODE(AO_MB_TX));
	k->mb1_src_ilk = ao_r(k, AO_MB_SRC(AO_MB_RX));
	k->mb1_mode_ilk = ao_r(k, AO_MB_MODE(AO_MB_RX));
	for (i = 0; i < 4; i++)
		k->ddr_ilk[i] = readl(k->ddr + i * 4);
	k->sh0_ok = 1;
	snprintf(k->son_sonuc, sizeof(k->son_sonuc),
		 "SH0_OK lock=0x%x mb0=0x%x/%x mb1=0x%x/%x ddr=%08x/%08x",
		 k->lock_ilk, k->mb0_src_ilk, k->mb0_mode_ilk,
		 k->mb1_src_ilk, k->mb1_mode_ilk, k->ddr_ilk[0], k->ddr_ilk[1]);
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return 0;
}

static int adim_sh1(struct kk_sh *k)
{
	struct kk_cfg_ddr cfg;
	u32 rb_lvl;

	BUILD_BUG_ON(offsetof(struct kk_cfg_ddr, log_level) != 0xE0);
	BUILD_BUG_ON(offsetof(struct kk_cfg_ddr, ts_syscnt) != 0x100);
	if (!k->sh0_ok || !k->ddr)
		return -EPERM;
	memset(&cfg, 0, sizeof(cfg));
	/* 4.9 contexthub_recovery.c:223-236: dump_config (off 0: addr, 8: size, 28: enable) */
	*(u64 *)(cfg.dump_config + 0) = KK_DDR_LOG_PHYS;
	*(u32 *)(cfg.dump_config + 8) = 0x7d000u;
	cfg.dump_config[28] = 1u;
	cfg.log_level = 3u;
	cfg.ts_syscnt = arch_timer_read_counter();
	cfg.ts_kernel_ns = ktime_get_boottime_ns();
	memcpy_toio(k->ddr, &cfg, sizeof(cfg));
	wmb();
	rb_lvl = readl(k->ddr + offsetof(struct kk_cfg_ddr, log_level));
	if (rb_lvl != 3u) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH1_HATA rb_lvl=%u", rb_lvl);
		return -EIO;
	}
	k->sh1_ok = 1;
	snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH1_OK log_level=%u syscnt=%llu",
		 rb_lvl, (unsigned long long)cfg.ts_syscnt);
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return 0;
}

static int adim_sh2(struct kk_sh *k)
{
	u32 v;

	if (!k->sh1_ok || !k->ipc)
		return -EPERM;
	v = ao_r(k, AO_MB_LOCK);
	if (v != 0) {
		ao_w(k, AO_MB_UNLOCK_KEY, AO_MB_LOCK);
		udelay(10);
		v = ao_r(k, AO_MB_LOCK);
	}
	if (v != 0) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH2_HATA lock=0x%x", v);
		return -EIO;
	}
	k->sh2_ok = 1;
	snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH2_OK lock=0x%x", v);
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return 0;
}

static int adim_sh3(struct kk_sh *k)
{
	u32 cmd = KK_SH_STARTUP_CMD;
	int r;

	if (!k->sh2_ok || !k->ipc)
		return -EPERM;
	if (!k->irq_bagli) {
		kk_sh_linker_sifirla(&k->linker);
		/* RX kanalinin (ao-mailbox-1) AP kesme maskesini ac */
		ao_w(k, ao_r(k, AO_MB_IMASK(AO_MB_RX)) & ~BIT(AO_BIT_AP), AO_MB_IMASK(AO_MB_RX));
		r = request_irq(k->rx_irq, ao_mb_rx_irq, IRQF_NO_SUSPEND, "kk-iomcu-rx", k);
		if (r) {
			snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH3_IRQ_HATA %d", r);
			return r;
		}
		k->irq_bagli = 1;
	}
	reinit_completion(&k->minsys_c);
	k->minsys_geldi = 0;
	r = ao_mb_gonder_raw(k, &cmd, 1u);
	if (r) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH3_TX_HATA %d", r);
		return r;
	}
	if (!wait_for_completion_timeout(&k->minsys_c, msecs_to_jiffies(2000))) {
		void __iomem *lb;
		char oz[160];
		unsigned int oi = 0, bi;
		u32 m0 = ao_r(k, AO_MB_MODE(0)), m1 = ao_r(k, AO_MB_MODE(1));
		u32 m2 = ao_r(k, AO_MB_MODE(2)), m3 = ao_r(k, AO_MB_MODE(3));
		u32 m4 = ao_r(k, AO_MB_MODE(4)), m5 = ao_r(k, AO_MB_MODE(5));
		u32 irst = ao_r(k, AO_IPC_CPU1_IRST);

		snprintf(k->son_sonuc, sizeof(k->son_sonuc),
			 "SH3_ZAMAN_ASIMI rx=%u ack=%d/%ums m=%x->%x mb1=0x%x",
			 k->rx_say, k->son_tx_ack_ok, k->son_tx_ack_ms,
			 k->son_tx_mode_ilk, k->son_tx_mode_son, m1);
		dev_warn(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
		dev_info(k->dev, "kk: iomcu: teshis ao_mb mode 0..5=%x/%x/%x/%x/%x/%x cpu1_irst=0x%x\n",
			 m0, m1, m2, m3, m4, m5, irst);
		/* SH3-b2: DDR_LOG_BUFF (0x13700000, 4 KB) yalniz salt okuma */
		lb = ioremap_wc(KK_DDR_LOG_PHYS, KK_DDR_LOG_SIZE);
		if (lb) {
			for (bi = 0; bi < KK_DDR_LOG_SIZE && oi < sizeof(oz) - 1; bi++) {
				u8 c = readb(lb + bi);
				if (c >= 0x20 && c < 0x7f)
					oz[oi++] = (char)c;
				else if (c == '\n' && oi > 0 && oz[oi - 1] != '|')
					oz[oi++] = '|';
			}
			oz[oi] = '\0';
			iounmap(lb);
			dev_info(k->dev, "kk: iomcu: ddr_log_4k ascii=%u \"%s\"\n", oi, oi ? oz : "-");
		}
		return -ETIMEDOUT;
	}
	k->sh3_ok = 1;
	snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH3_OK ST_MINSYSREADY rx=%u", k->rx_say);
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return 0;
}

static int adim_sh4(struct kk_sh *k)
{
	u8 v68 = 0, v6a = 0;
	int r68, r6a;

	if (!k->sh3_ok)
		return -EPERM;
	r68 = sh_i2c_yokla(k, 0x68u, 0x00u, &v68);
	r6a = sh_i2c_yokla(k, 0x6au, 0x0fu, &v6a);
	k->cip_id_68 = (r68 == 0) ? v68 : 0u;
	k->cip_id_6a = (r6a == 0) ? v6a : 0u;
	if (r68 == 0 && v68 == 0xd1u) {
		k->cip_tip = 1;
		k->file_id = KK_SH_FILE_BMI160_ACC;
		k->sh4_ok = 1;
	} else if (r6a == 0 && v6a == 0x6au) {
		k->cip_tip = 2;
		k->file_id = KK_SH_FILE_LSM6DS3_ACC;
		k->sh4_ok = 1;
	} else {
		k->cip_tip = 0;
		k->sh4_ok = 0;
		snprintf(k->son_sonuc, sizeof(k->son_sonuc),
			 "SH4_YOK r68=%d(0x%02x) r6a=%d(0x%02x) (LDO24 ayri onay ister)",
			 r68, v68, r6a, v6a);
		dev_warn(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
		return -ENODEV;
	}
	snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH4_OK cip=%s file_id=%u r68=%d(0x%02x) r6a=%d(0x%02x)",
		 k->cip_tip == 1 ? "bmi160" : "lsm6ds3", k->file_id, r68, v68, r6a, v6a);
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return 0;
}

static int adim_sh5_ozel(struct kk_sh *k, u8 end, u8 cnt, const u16 *fids)
{
	struct kk_sh_dynload_req req;
	unsigned int len, i;
	unsigned long flags;
	int r;

	if (!k->sh4_ok || !k->file_id)
		return -EPERM;
	if (cnt > 4u)
		return -EINVAL;
	spin_lock_irqsave(&k->rx_kilit, flags);
	reinit_completion(&k->resp_c);
	reinit_completion(&k->mcuready_c);
	k->mcuready_geldi = 0;
	k->resp_bekle_tag = KK_SH_TAG_SYS;
	k->resp_bekle_cmd = KK_SH_CMD_SYS_DYNL_RSP;
	k->resp_errno = 0xFFFFFFFFu;
	spin_unlock_irqrestore(&k->rx_kilit, flags);

	memset(&req, 0, sizeof(req));
	req.hd.tag = KK_SH_TAG_SYS;
	req.hd.cmd = KK_SH_CMD_SYS_DYNL_REQ;
	req.hd.resp = 1u;
	req.hd.tranid = ++k->tranid;
	req.end = end;
	req.file_count = cnt;
	for (i = 0; i < cnt; i++)
		req.file_list[i] = fids[i];
	req.hd.length = (u16)(2u + cnt * sizeof(u16));
	len = (unsigned int)sizeof(req.hd) + req.hd.length;
	dev_info(k->dev, "kk: iomcu: SH5_TX end=%u cnt=%u len=%u w=%08x/%08x/%08x/%08x\n",
		 end, cnt, len, ((u32 *)&req)[0], ((u32 *)&req)[1],
		 ((u32 *)&req)[2], ((u32 *)&req)[3]);
	r = kk_sh_parcala_gonder(&req, len, &k->partial_order, ao_chunk_tx, k);
	if (r)
		return r;
	if (!wait_for_completion_timeout(&k->resp_c, msecs_to_jiffies(5000))) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH5_DYNL_ZAMAN_ASIMI end=%u cnt=%u rx=%u", end, cnt, k->rx_say);
		dev_warn(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
		return -ETIMEDOUT;
	}
	if (k->resp_errno != 0) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH5_DYNL_ERR %u", k->resp_errno);
		dev_warn(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
		return -EIO;
	}
	if (!end) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH5_END0_OK cnt=%u rx=%u", cnt, k->rx_say);
		dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
		return 0;
	}
	if (!wait_for_completion_timeout(&k->mcuready_c, msecs_to_jiffies(5000))) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH5_MCUREADY_ZAMAN_ASIMI rx=%u", k->rx_say);
		dev_warn(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
		return -ETIMEDOUT;
	}
	k->sh5_ok = 1;
	snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH5_OK ST_MCUREADY cnt=%u file_id=%u", cnt, k->file_id);
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return 0;
}

static int adim_sh5(struct kk_sh *k)
{
	/* G166: bmi160_acc (33) <-> bmi160_gyro (35) ve lsm6ds3_acc (34) <-> lsm6ds3_gyro (36)
	 * loc2loc sembol bagimlidir; jiroskop (TAG_GYRO) HIC acilmaz, yalniz ELF baglamasi icindir. */
	u16 pair_id = (k->cip_tip == 1) ? KK_SH_FILE_BMI160_GYRO : KK_SH_FILE_LSM6DS3_GYRO;
	u16 fids[2] = { k->file_id, pair_id };

	return adim_sh5_ozel(k, 1u, 2u, fids);
}

static int adim_hazirla(struct kk_sh *k)
{
	int r = 0;

	if (!k->sh0_ok) r = adim_sh0(k);
	if (!r && !k->sh1_ok) r = adim_sh1(k);
	if (!r && !k->sh2_ok) r = adim_sh2(k);
	if (!r && !k->sh3_ok) r = adim_sh3(k);
	if (!r && !k->sh4_ok) r = adim_sh4(k);
	if (!r && !k->sh5_ok) r = adim_sh5(k);
	return r;
}

static int adim_sh6_ac(struct kk_sh *k)
{
	struct {
		struct kk_sh_pkt_hdr hd;
		u32 subcmd;
		struct kk_sh_acc_cfg cfg;
	} __attribute__((packed)) cpkt;
	struct kk_sh_pkt_hdr opkt;
	struct kk_sh_interval_req ipkt;
	int r;

	if (!k->sh5_ok)
		return -EPERM;

	BUILD_BUG_ON(sizeof(struct kk_sh_acc_cfg) != 92);
	BUILD_BUG_ON(offsetof(struct kk_sh_i2c_req, i2c_addr) != 12);
	if (!k->param_gitti) {
		/* 1) DT eksen haritasi (SUB_CMD_SET_PARAMET_REQ) — acilista bir kez */
		memset(&cpkt, 0, sizeof(cpkt));
		cpkt.hd.tag = KK_SH_TAG_ACCEL;
		cpkt.hd.cmd = KK_SH_CMD_CONFIG_REQ;
		cpkt.hd.resp = 0u;
		cpkt.hd.tranid = ++k->tranid;
		cpkt.hd.length = (u16)(sizeof(cpkt.subcmd) + sizeof(cpkt.cfg));
		cpkt.subcmd = KK_SH_SUBCMD_SET_PARAM;
		cpkt.cfg.bus_type = KK_SH_TAG_I2C;
		cpkt.cfg.bus_num = 0u;
		cpkt.cfg.used_int_pin = 1u;
		cpkt.cfg.gpio_int2 = 146u;	/* canli.dts: gpio18 pin 2 (18*8+2) */
		cpkt.cfg.gpio_int2_sh = 0x3fbu;	/* canli.dts: gpio_int2_sh = 1019 */
		cpkt.cfg.poll_interval = 10u;
		cpkt.cfg.x_cal_thr = 0xfau;
		cpkt.cfg.y_cal_thr = 0xfau;
		cpkt.cfg.z_cal_thr = 0x140u;
		if (k->cip_tip == 1) { /* BMI160 */
			cpkt.cfg.i2c_addr = 0x68u;
			cpkt.cfg.axis_map_x = 1; cpkt.cfg.axis_map_y = 0; cpkt.cfg.axis_map_z = 2;
			cpkt.cfg.negate_x = 1; cpkt.cfg.negate_y = 1; cpkt.cfg.negate_z = 1;
		} else { /* LSM6DS3-C */
			cpkt.cfg.i2c_addr = 0x6au;
			cpkt.cfg.axis_map_x = 0; cpkt.cfg.axis_map_y = 1; cpkt.cfg.axis_map_z = 2;
			cpkt.cfg.negate_x = 0; cpkt.cfg.negate_y = 1; cpkt.cfg.negate_z = 1;
			cpkt.cfg.device_type = 1u;
		}
		r = kk_sh_parcala_gonder(&cpkt, sizeof(cpkt), &k->partial_order, ao_chunk_tx, k);
		if (r)
			return r;
		k->param_gitti = 1;
		msleep(20);
	}

	/* 2) TAG_ACCEL OPEN */
	memset(&opkt, 0, sizeof(opkt));
	opkt.tag = KK_SH_TAG_ACCEL;
	opkt.cmd = KK_SH_CMD_OPEN_REQ;
	opkt.tranid = ++k->tranid;
	r = kk_sh_parcala_gonder(&opkt, sizeof(opkt), &k->partial_order, ao_chunk_tx, k);
	if (r)
		return r;
	msleep(20);

	/* 3) TAG_ACCEL INTERVAL 250 ms (4 Hz) */
	memset(&ipkt, 0, sizeof(ipkt));
	ipkt.hd.tag = KK_SH_TAG_ACCEL;
	ipkt.hd.cmd = KK_SH_CMD_INTERVAL_REQ;
	ipkt.hd.tranid = ++k->tranid;
	ipkt.hd.length = (u16)(sizeof(ipkt) - sizeof(ipkt.hd));
	ipkt.period = 250u;
	ipkt.batch_count = 1u;
	ipkt.mode = 0u; /* AUTO_MODE */
	r = kk_sh_parcala_gonder(&ipkt, sizeof(ipkt), &k->partial_order, ao_chunk_tx, k);
	if (r)
		return r;

	k->sh6_acik = 1;
	snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH6_ACIK period=250ms");
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return 0;
}

static int adim_sh6_kapat(struct kk_sh *k)
{
	struct kk_sh_pkt_hdr cpkt;
	int r = 0;

	if (k->sh6_acik && k->ipc) {
		memset(&cpkt, 0, sizeof(cpkt));
		cpkt.tag = KK_SH_TAG_ACCEL;
		cpkt.cmd = KK_SH_CMD_CLOSE_REQ;
		cpkt.tranid = ++k->tranid;
		r = kk_sh_parcala_gonder(&cpkt, sizeof(cpkt), &k->partial_order, ao_chunk_tx, k);
	}
	k->sh6_acik = 0;
	snprintf(k->son_sonuc, sizeof(k->son_sonuc), "SH6_KAPALI r=%d", r);
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return r;
}

static int pmic_regmap_al(struct kk_sh *k)
{
	struct device_node *np;
	struct regmap *map;

	if (k->pmic)
		return 0;
	np = of_find_compatible_node(NULL, NULL, "karakutu,spmi-syscon");
	if (!np)
		return -ENODEV;
	map = syscon_node_to_regmap(np);
	of_node_put(np);
	if (IS_ERR(map))
		return PTR_ERR(map);
	k->pmic = map;
	return 0;
}

static int adim_ldo24_oku(struct kk_sh *k)
{
	unsigned int ctrl = 0, vset = 0;
	int r;

	r = pmic_regmap_al(k);
	if (r) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc), "LDO24_PMIC_YOK %d", r);
		return r;
	}
	r = regmap_read(k->pmic, KK_PMIC_LDO24_CTRL, &ctrl);
	if (!r)
		r = regmap_read(k->pmic, KK_PMIC_LDO24_VSET, &vset);
	if (r) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc), "LDO24_OKU_HATA %d", r);
		return r;
	}
	k->ldo24_ctrl_ilk = ctrl;
	k->ldo24_vset_ilk = vset;
	snprintf(k->son_sonuc, sizeof(k->son_sonuc),
		 "LDO24_OKU ctrl(0x26)=0x%02x(en=%u) vset(0x5f)=0x%02x(sel=%u,%uuV)",
		 ctrl, ctrl & KK_PMIC_LDO24_EN, vset,
		 vset & KK_PMIC_LDO24_VMASK, kk_ldo24_uv[vset & KK_PMIC_LDO24_VMASK]);
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return 0;
}

static int adim_ldo24_ac(struct kk_sh *k)
{
	unsigned int ctrl = 0, ctrl_son = 0, vset = 0;
	int r;

	r = pmic_regmap_al(k);
	if (r)
		return r;
	r = regmap_read(k->pmic, KK_PMIC_LDO24_VSET, &vset);
	if (r)
		return r;
	k->ldo24_vset_ilk = vset;
	/* G165 kosulu: gerilim yazmaci 4.9 degeriyle (3.00V, sel=4) ayni degilse ACMA ve DUR */
	if ((vset & KK_PMIC_LDO24_VMASK) != KK_PMIC_LDO24_VSEL_3V) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc),
			 "LDO24_VSET_UYUMSUZ vset(0x5f)=0x%02x(sel=%u,%uuV != 3000000uV) YAZILMADI",
			 vset, vset & KK_PMIC_LDO24_VMASK,
			 kk_ldo24_uv[vset & KK_PMIC_LDO24_VMASK]);
		dev_warn(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
		return -EINVAL;
	}
	r = regmap_read(k->pmic, KK_PMIC_LDO24_CTRL, &ctrl);
	if (r)
		return r;
	if (!k->ldo24_acik_biz)
		k->ldo24_ctrl_ilk = ctrl;
	if (ctrl & KK_PMIC_LDO24_EN) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc),
			 "LDO24_ZATEN_ACIK ctrl=0x%02x vset=0x%02x(3.00V)", ctrl, vset);
		dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
		return 0;
	}
	r = regmap_update_bits(k->pmic, KK_PMIC_LDO24_CTRL,
			       KK_PMIC_LDO24_EN, KK_PMIC_LDO24_EN);
	if (r) {
		snprintf(k->son_sonuc, sizeof(k->son_sonuc), "LDO24_YAZ_HATA %d", r);
		return r;
	}
	k->ldo24_acik_biz = 1;
	msleep(20);
	r = regmap_read(k->pmic, KK_PMIC_LDO24_CTRL, &ctrl_son);
	snprintf(k->son_sonuc, sizeof(k->son_sonuc),
		 "LDO24_ACIK ctrl=0x%02x->0x%02x vset=0x%02x(3.00V) r=%d",
		 ctrl, ctrl_son, vset, r);
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return r;
}

static int adim_ldo24_kapat(struct kk_sh *k)
{
	unsigned int ctrl_son = 0;
	int r = 0;

	if (!k->ldo24_acik_biz || !k->pmic)
		return 0;
	r = regmap_update_bits(k->pmic, KK_PMIC_LDO24_CTRL,
			       KK_PMIC_LDO24_EN, k->ldo24_ctrl_ilk & KK_PMIC_LDO24_EN);
	k->ldo24_acik_biz = 0;
	if (!r)
		regmap_read(k->pmic, KK_PMIC_LDO24_CTRL, &ctrl_son);
	snprintf(k->son_sonuc, sizeof(k->son_sonuc),
		 "LDO24_GERI_ALINDI ctrl=0x%02x (ilk=0x%02x) r=%d",
		 ctrl_son, k->ldo24_ctrl_ilk, r);
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return r;
}

static int adim_log_flush(struct kk_sh *k)
{
	struct kk_sh_pkt_hdr fpkt;
	u32 cnt = 0, idx = 0, last = 0;
	int r;

	if (!k->ipc || !k->ddr)
		return -EPERM;
	memset(&fpkt, 0, sizeof(fpkt));
	fpkt.tag = KK_SH_TAG_LOG_BUFF;
	fpkt.cmd = KK_SH_CMD_LOG_FLUSH;
	fpkt.resp = 0u;
	fpkt.tranid = ++k->tranid;
	fpkt.length = 0u;
	r = kk_sh_parcala_gonder(&fpkt, sizeof(fpkt), &k->partial_order, ao_chunk_tx, k);
	msleep(150);
	cnt = readl(k->ddr + offsetof(struct kk_cfg_ddr, log_cnt));
	idx = readl(k->ddr + offsetof(struct kk_cfg_ddr, log_ddr_idx));
	last = readl(k->ddr + offsetof(struct kk_cfg_ddr, log_last_idx));
	snprintf(k->son_sonuc, sizeof(k->son_sonuc),
		 "LOG_FLUSH r=%d cnt=%u idx=%u last=%u", r, cnt, idx, last);
	dev_info(k->dev, "kk: iomcu: %s\n", k->son_sonuc);
	return r;
}

static void adim_temizle(struct kk_sh *k)
{
	if (k->sh6_acik)
		adim_sh6_kapat(k);
	if (k->ldo24_acik_biz)
		adim_ldo24_kapat(k);
	if (k->irq_bagli) {
		if (k->ipc)
			ao_w(k, ~0u, AO_MB_IMASK(AO_MB_RX));
		free_irq(k->rx_irq, k);
		k->irq_bagli = 0;
	}
	if (k->shmem) { iounmap(k->shmem); k->shmem = NULL; }
	if (k->ddr) { iounmap(k->ddr); k->ddr = NULL; }
	if (k->ipc) { iounmap(k->ipc); k->ipc = NULL; }
	k->param_gitti = 0;
	k->sh0_ok = k->sh1_ok = k->sh2_ok = k->sh3_ok = k->sh4_ok = k->sh5_ok = 0;
	snprintf(k->son_sonuc, sizeof(k->son_sonuc), "TEMIZLENDI");
}

static ssize_t komut_store(struct device *dev, struct device_attribute *a,
			   const char *buf, size_t count)
{
	struct kk_sh *k = dev_get_drvdata(dev);
	int r = -EINVAL;

	mutex_lock(&k->kilit);
	if (sysfs_streq(buf, "sh0")) r = adim_sh0(k);
	else if (sysfs_streq(buf, "sh1")) r = adim_sh1(k);
	else if (sysfs_streq(buf, "sh2")) r = adim_sh2(k);
	else if (sysfs_streq(buf, "sh3")) r = adim_sh3(k);
	else if (sysfs_streq(buf, "sh4")) r = adim_sh4(k);
	else if (sysfs_streq(buf, "sh5")) r = adim_sh5(k);
	else if (sysfs_streq(buf, "hazirla")) r = adim_hazirla(k);
	else if (sysfs_streq(buf, "sh6_ac")) r = adim_sh6_ac(k);
	else if (sysfs_streq(buf, "sh6_kapat")) r = adim_sh6_kapat(k);
	else if (sysfs_streq(buf, "ldo24_oku")) r = adim_ldo24_oku(k);
	else if (sysfs_streq(buf, "ldo24_ac")) r = adim_ldo24_ac(k);
	else if (sysfs_streq(buf, "ldo24_kapat")) r = adim_ldo24_kapat(k);
	else if (sysfs_streq(buf, "log_flush")) r = adim_log_flush(k);
	else if (sysfs_streq(buf, "temizle")) { adim_temizle(k); r = 0; }
	mutex_unlock(&k->kilit);
	return r ? r : (ssize_t)count;
}
static DEVICE_ATTR_WO(komut);

static ssize_t durum_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_sh *k = dev_get_drvdata(dev);
	ssize_t n;

	mutex_lock(&k->kilit);
	n = sysfs_emit(buf,
		       "sh=%d%d%d%d%d%d acik=%d cip=%d(id=%u) tx=%u rx=%u acc=%u hata=%u ack=%d(%ums,%x->%x) rx0=%08x/%08x son=\"%s\"\n",
		       k->sh0_ok, k->sh1_ok, k->sh2_ok, k->sh3_ok, k->sh4_ok, k->sh5_ok,
		       k->sh6_acik, k->cip_tip, k->file_id,
		       k->tx_say, k->rx_say, k->acc_say, k->rx_hata,
		       k->son_tx_ack_ok, k->son_tx_ack_ms, k->son_tx_mode_ilk, k->son_tx_mode_son,
		       k->son_rx[0], k->son_rx[1],
		       k->son_sonuc[0] ? k->son_sonuc : "HAZIR_KAPALI");
	mutex_unlock(&k->kilit);
	return n;
}
static DEVICE_ATTR_RO(durum);

static ssize_t xyz_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_sh *k = dev_get_drvdata(dev);
	unsigned long fl;
	s32 x, y, z;
	u32 say;
	u64 ts;

	spin_lock_irqsave(&k->rx_kilit, fl);
	x = k->acc_x; y = k->acc_y; z = k->acc_z;
	say = k->acc_say; ts = k->acc_ts_ns;
	spin_unlock_irqrestore(&k->rx_kilit, fl);
	return sysfs_emit(buf, "%d %d %d %u %llu\n", x, y, z, say, (unsigned long long)ts);
}
static DEVICE_ATTR_RO(xyz);

static ssize_t iomcu_log_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_sh *k = dev_get_drvdata(dev);
	void __iomem *lb;
	ssize_t n = 0;
	unsigned int i, nz = 0;
	u32 w[4] = { 0 };
	char tmp[513];
	unsigned int ti = 0;

	/* SH3-b2: DDR_LOG_BUFF (0x13700000, 4 KB) tek bolge salt okuma */
	lb = ioremap_wc(KK_DDR_LOG_PHYS, KK_DDR_LOG_SIZE);
	if (!lb)
		return -ENOMEM;
	for (i = 0; i < 4; i++)
		w[i] = readl(lb + i * 4);
	for (i = 0; i < KK_DDR_LOG_SIZE; i++) {
		u8 c = readb(lb + i);
		if (c)
			nz++;
		if (c >= 0x20 && c < 0x7f) {
			if (ti < sizeof(tmp) - 1)
				tmp[ti++] = (char)c;
		} else if (c == '\n' && ti > 0 && tmp[ti - 1] != '|') {
			if (ti < sizeof(tmp) - 1)
				tmp[ti++] = '|';
		}
	}
	tmp[ti] = '\0';
	iounmap(lb);

	n += sysfs_emit_at(buf, n, "ddr_log 0x%lx nz=%u w0..3=%08x %08x %08x %08x\n",
			   KK_DDR_LOG_PHYS, nz, w[0], w[1], w[2], w[3]);
	mutex_lock(&k->kilit);
	if (k->ipc) {
		n += sysfs_emit_at(buf, n,
				   "ao_mb mode 0..5=%x/%x/%x/%x/%x/%x src 0..5=%x/%x/%x/%x/%x/%x cpu1_irst=0x%x\n",
				   ao_r(k, AO_MB_MODE(0)), ao_r(k, AO_MB_MODE(1)),
				   ao_r(k, AO_MB_MODE(2)), ao_r(k, AO_MB_MODE(3)),
				   ao_r(k, AO_MB_MODE(4)), ao_r(k, AO_MB_MODE(5)),
				   ao_r(k, AO_MB_SRC(0)), ao_r(k, AO_MB_SRC(1)),
				   ao_r(k, AO_MB_SRC(2)), ao_r(k, AO_MB_SRC(3)),
				   ao_r(k, AO_MB_SRC(4)), ao_r(k, AO_MB_SRC(5)),
				   ao_r(k, AO_IPC_CPU1_IRST));
	}
	mutex_unlock(&k->kilit);
	n += sysfs_emit_at(buf, n, "ascii(%u): %s\n", ti, ti ? tmp : "-");
	return n;
}
static DEVICE_ATTR_RO(iomcu_log);

static ssize_t iomcu_log_bin_read(struct file *filp, struct kobject *kobj,
				  struct bin_attribute *attr, char *buf,
				  loff_t off, size_t count)
{
	void __iomem *lb;

	if (off >= KK_DDR_LOG_SIZE)
		return 0;
	if (off + count > KK_DDR_LOG_SIZE)
		count = KK_DDR_LOG_SIZE - off;
	lb = ioremap_wc(KK_DDR_LOG_PHYS, KK_DDR_LOG_SIZE);
	if (!lb)
		return -ENOMEM;
	memcpy_fromio(buf, lb + off, count);
	iounmap(lb);
	return count;
}
static BIN_ATTR_RO(iomcu_log_bin, KK_DDR_LOG_SIZE);

static struct attribute *kk_sh_attrs[] = {
	&dev_attr_komut.attr,
	&dev_attr_durum.attr,
	&dev_attr_xyz.attr,
	&dev_attr_iomcu_log.attr,
	NULL,
};

static struct bin_attribute *kk_sh_bin_attrs[] = {
	&bin_attr_iomcu_log_bin,
	NULL,
};

static const struct attribute_group kk_sh_group = {
	.attrs = kk_sh_attrs,
	.bin_attrs = kk_sh_bin_attrs,
};

static const struct attribute_group *kk_sh_groups[] = {
	&kk_sh_group,
	NULL,
};

static int kk_sh_probe(struct platform_device *pdev)
{
	struct kk_sh *k;
	struct resource *r_ipc, *r_ddr;

	r_ipc = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	r_ddr = platform_get_resource(pdev, IORESOURCE_MEM, 1);
	if (!r_ipc || !r_ddr)
		return -EINVAL;
	k = devm_kzalloc(&pdev->dev, sizeof(*k), GFP_KERNEL);
	if (!k)
		return -ENOMEM;
	k->dev = &pdev->dev;
	k->ipc_phys = r_ipc->start;
	k->ipc_size = resource_size(r_ipc);
	k->ddr_phys = r_ddr->start;
	k->ddr_size = resource_size(r_ddr);
	k->rx_irq = platform_get_irq(pdev, 0);
	if (k->rx_irq < 0)
		return k->rx_irq;
	mutex_init(&k->kilit);
	spin_lock_init(&k->rx_kilit);
	init_completion(&k->minsys_c);
	init_completion(&k->mcuready_c);
	init_completion(&k->resp_c);
	kk_sh_linker_sifirla(&k->linker);
	platform_set_drvdata(pdev, k);

	/* ACILISTA SIFIR DONANIM ERISIMI! Yalniz sysfs hazir. */
	dev_info(k->dev, "kk: iomcu: hazir (varsayilan KAPALI, 0 okuma/yazma; ipc=0x%llx ddr=0x%llx irq=%d)\n",
		 (unsigned long long)k->ipc_phys, (unsigned long long)k->ddr_phys, k->rx_irq);
	return 0;
}

static void kk_sh_remove(struct platform_device *pdev)
{
	struct kk_sh *k = platform_get_drvdata(pdev);

	mutex_lock(&k->kilit);
	adim_temizle(k);
	mutex_unlock(&k->kilit);
}

static const struct of_device_id kk_sh_of[] = {
	{ .compatible = "karakutu,kirin710-iomcu-accel" },
	{ }
};
MODULE_DEVICE_TABLE(of, kk_sh_of);

static struct platform_driver kk_sh_drv = {
	.probe = kk_sh_probe,
	.remove = kk_sh_remove,
	.driver = {
		.name = "kk-iomcu-accel",
		.of_match_table = kk_sh_of,
		.dev_groups = kk_sh_groups,
	},
};
module_platform_driver(kk_sh_drv);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Kara Kutu Kirin 710 IOMCU TAG_ACCEL (default off)");
