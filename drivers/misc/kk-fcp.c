// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G181-C / G182-A: Huawei FCP 9 V hizli sarj surucusu (hi6523 I2C6 0x6B).
 *
 * Hedef adaptor: Huawei HW-090200EH0 (5 V 2 A / 9 V 2 A, USB-A).
 * Calisma aninda varsayilan KAPALI (hizli_sarj=0 -> acilista 0 I2C yazmasi, 5 V).
 *
 * Her yazma tek beyaz listeli yoldan gecer: izin denetle -> once oku -> yaz ->
 * geri oku -> halka gunluge yaz. Liste disi yazma -EPERM, geri okuma hatasi
 * aninda 5 V FCP sifirlamasi + oturum kilidi tetikler.
 *
 * Guvenli dusus katmanlari (G182-A.2):
 *  1) hi6523 donanim WDT (0xE9=3, 40 sn): yazilim donarsa CHG_EN=0 -> pil sarji kesilir.
 *  2) SP805 donanim WDT (60 sn): tam cekirdek donmasinda SoC reset.
 *  3) Cekirdek FCP gozetmeni (2 sn) + nabiz zaman asimi (20 sn) + kk-sarj tik canliligi
 *     (25 sn) + reboot_notifier + kk_fcp_sigorta(): 5 V FCP reset (VOUT=50 + MSTR_RST).
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/reboot.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>
#include "kk-fcp.h"
#include "kk-fcp-karar.h"
#include "kk-faz4.h"
#include "kk-hi6523.h"
#include "kk-sarj.h"

#define KK_FCP_LOG_N		64
#define KK_FCP_IZ_PERIYOT	(2 * HZ)
#define KK_FCP_IZ_PERIYOT_AKTIF	(1 * HZ)	/* G184-B.3: 9V/hazirlikta ilk saniyeden 1 sn izleme */
#define KK_FCP_SARJ_TIK_MAX_MS	25000u
#define KK_FCP_IIN_9V_KOD	12u	/* 1800 mA (<= 2000 mA) */
#define KK_FCP_ICHG_9V_KOD	11u	/* 1400 mA (ilk asama < 1500 mA, <= 2000 mA) */
#define KK_FCP_IIN_5V_KOD	2u	/* 470 mA */
#define KK_FCP_ICHG_5V_KOD	4u	/* 500 mA */

struct kk_fcp_yaz_kayit {
	u8 reg, once, istenen, sonra;
	int rc;
};

struct kk_fcp_arka {
	struct device *dev;
	void *ctx;
	int (*oku)(void *ctx, u8 reg, u8 *val);
	int (*yaz)(void *ctx, u8 reg, u8 val);
};

struct kk_fcp_dur {
	struct mutex mtx;
	struct delayed_work iz;
	struct kk_fcp_arka arka;
	bool bagli;
	bool hizli_sarj_istek;	/* varsayilan false = 5 V, acilista 0 yazma */
	enum kk_fcp_durum durum;
	bool oturum_kilitli;
	bool fcp_algilandi;
	bool fcp_denendi;
	u8 fcp_deneme_say;	/* G186-C.1: takis basina en cok KK_FCP_DENEME_MAX (2) deneme */
	bool ovp_akim_kuruldu;
	u8 son_slave_addr;
	u8 chip_ver;
	/* G186-C.2: canli ic direnc (R) tahmini (varsayilan 170 mOhm) ve dinlenmis gerilim */
	int r_mohm;
	bool onceki_pil_var;
	int onceki_vbat_mv, onceki_ibat_ma;
	int son_v_dinlenik_mv, son_ust_mv;
	/* 9 V oncesi kaydedilen 5 V yazmac degerleri */
	bool kayit_var;
	u8 k_ovp_e0, k_vset_a0, k_b62, k_b64, k_b71, k_b95, k_iin_60, k_ichg_91;
	/* Cekirdek / kullanici nabzi (G182-A.2) */
	bool nabiz_etkin;
	unsigned long nabiz_son;
	u32 nabiz_say;
	/* Canli telemetri onbellegi */
	int son_vbus_mv;
	int son_iin_ma, son_ichg_ma, son_ibat_ma, son_vbat_mv;
	int son_pil_mc, son_chip_mc, son_soc_mc;
	bool son_vbus_var, son_dcp, son_therm, son_dpm;
	const char *son_neden;
	u32 yazma_say, red_say, geri_hata_say, sifirlama_say;
	/* G184-B: D+/D- FCP tek kullanimlik acma anahtari (yalniz root, acilista 0, 5 dk zaman asimi) */
	int (*mux_fn)(void *ctx, bool ac);
	bool (*gadget_fn)(void *ctx);
	void *mux_ctx;
	bool mux_arm;
	bool mux_dcp_goruldu;
	unsigned long mux_arm_son;
	bool mux_yazma_izin;
	bool mux_acik;
	u8 k_e1_once;
	int son_e1_reg;
	u32 mux_yazma_say, mux_red_say, mux_arm_say;
	struct kk_fcp_yaz_kayit log[KK_FCP_LOG_N];
	u32 log_i;
};

static struct kk_fcp_dur g_fcp = {
	.son_neden = "kapali-5v",
	.son_vbus_mv = -1,
	.son_pil_mc = -999000,
	.son_chip_mc = -999000,
	.son_soc_mc = -999000,
	.son_e1_reg = -1,
	.r_mohm = KK_FCP_R_VARSAYILAN_MOHM,
	.son_ust_mv = 4284,
};

static void kk_fcp_log_ekle(u8 reg, u8 once, u8 istenen, u8 sonra, int rc)
{
	struct kk_fcp_yaz_kayit *k = &g_fcp.log[g_fcp.log_i % KK_FCP_LOG_N];

	k->reg = reg;
	k->once = once;
	k->istenen = istenen;
	k->sonra = sonra;
	k->rc = rc;
	g_fcp.log_i++;
}

static int kk_fcp_oku_tek(u8 reg, u8 *val)
{
	if (!g_fcp.bagli || !g_fcp.arka.oku)
		return -ENODEV;
	return g_fcp.arka.oku(g_fcp.arka.ctx, reg, val);
}

static int kk_fcp_yaz_tek(u8 reg, u8 val, bool geri_denetle)
{
	u8 once = 0, sonra = 0;
	int r;

	r = kk_fcp_yaz_denetle_mux(reg, val, g_fcp.son_slave_addr, g_fcp.mux_yazma_izin);
	if (r) {
		g_fcp.red_say++;
		kk_fcp_log_ekle(reg, 0, val, 0, r);
		return r;
	}
	if (!g_fcp.bagli || !g_fcp.arka.oku || !g_fcp.arka.yaz)
		return -ENODEV;

	r = g_fcp.arka.oku(g_fcp.arka.ctx, reg, &once);
	if (r) {
		kk_fcp_log_ekle(reg, 0, val, 0, r);
		return r;
	}
	r = g_fcp.arka.yaz(g_fcp.arka.ctx, reg, val);
	if (r) {
		kk_fcp_log_ekle(reg, once, val, 0, r);
		return r;
	}
	r = g_fcp.arka.oku(g_fcp.arka.ctx, reg, &sonra);
	if (r) {
		g_fcp.geri_hata_say++;
		kk_fcp_log_ekle(reg, once, val, 0, r);
		return r;
	}
	g_fcp.yazma_say++;
	if (reg == KK_FCP_REG_ADDR)
		g_fcp.son_slave_addr = val;
	if (geri_denetle && sonra != val) {
		g_fcp.geri_hata_say++;
		kk_fcp_log_ekle(reg, once, val, sonra, -EIO);
		return -EIO;
	}
	kk_fcp_log_ekle(reg, once, val, sonra, 0);
	return 0;
}

static int kk_fcp_yaz_maske(u8 reg, u8 mask, u8 bits, bool geri_denetle)
{
	u8 eski = 0, yeni;
	int r = kk_fcp_oku_tek(reg, &eski);

	if (r)
		return r;
	yeni = (u8)((eski & ~mask) | (bits & mask));
	return kk_fcp_yaz_tek(reg, yeni, geri_denetle);
}

/* Faz 5a: hi6523 dahili VBUS ADC (0x7C rdy -> 0xB0=0x12 -> 0xB1=0x01 -> 0xB2 -> 0xB3/0xB4 -> 0xB0=0x02) */
static int kk_fcp_vbus_adc_oku(int *vbus_mv)
{
	u8 rdy = 0, st = 0, hi = 0, lo = 0;
	u32 raw;
	int i, r;

	r = kk_fcp_oku_tek(KK_FCP_REG_VBUS_RDY, &rdy);
	if (r)
		return r;
	if (!(rdy & 0x80u)) {
		*vbus_mv = 0;
		return 0;
	}
	/* ch=2 (VBUS) | hkadc_en (b4) = 0x12 */
	r = kk_fcp_yaz_tek(KK_FCP_REG_ADC_CTRL, 0x12u, true);
	if (r)
		return r;
	r = kk_fcp_yaz_tek(KK_FCP_REG_ADC_START, 0x01u, false);
	if (r) {
		(void)kk_fcp_yaz_tek(KK_FCP_REG_ADC_CTRL, 0x02u, false);
		return r;
	}
	for (i = 0; i < 12; i++) {
		r = kk_fcp_oku_tek(KK_FCP_REG_ADC_STAT, &st);
		if (!r && (st & 0x01u))
			break;
		msleep(1);
	}
	if (i == 12) {
		(void)kk_fcp_yaz_tek(KK_FCP_REG_ADC_CTRL, 0x02u, false);
		return -ETIMEDOUT;
	}
	r = kk_fcp_oku_tek(KK_FCP_REG_ADC_DATA1, &hi);
	if (!r)
		r = kk_fcp_oku_tek(KK_FCP_REG_ADC_DATA0, &lo);
	(void)kk_fcp_yaz_tek(KK_FCP_REG_ADC_CTRL, 0x02u, false);
	if (r)
		return r;
	raw = (((u32)(hi & 0x0Fu)) << 8) | (u32)lo;
	*vbus_mv = kk_fcp_vbus_adc_mv(raw);
	return (*vbus_mv >= 0) ? 0 : -EIO;
}

static int kk_fcp_cmd_bekle(void)
{
	u8 isr1 = 0, isr2 = 0, irq3 = 0, irq4 = 0;
	int i, r;

	for (i = 0; i < 20; i++) {
		usleep_range(12000, 13000);
		r = kk_fcp_oku_tek(KK_FCP_REG_ISR1, &isr1);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_ISR2, &isr2);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_IRQ3, &irq3);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_IRQ4, &irq4);
		if (r)
			return r;
		if (isr1 || isr2) {
			if ((isr1 & KK_FCP_ISR1_ACK) && (isr1 & KK_FCP_ISR1_CMDCPL) &&
			    !(isr2 & (KK_FCP_ISR2_CRCRX | KK_FCP_ISR2_PARRX)))
				return 0;
			if ((isr1 & KK_FCP_ISR1_NACK) ||
			    (isr2 & (KK_FCP_ISR2_CRCRX | KK_FCP_ISR2_PARRX | KK_FCP_ISR2_PROTSTAT)) ||
			    (irq3 & 0xFFu) || (irq4 & 0xFFu))
				return -EIO;
		}
	}
	return -ETIMEDOUT;
}

static int kk_fcp_slave_oku(u8 saddr, u8 *val)
{
	u8 isr1 = 0, isr2 = 0;
	int den, r;

	for (den = 0; den < 3; den++) {
		r = kk_fcp_oku_tek(KK_FCP_REG_ISR1, &isr1);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_ISR2, &isr2);
		if (!r && isr1)
			r = kk_fcp_yaz_tek(KK_FCP_REG_ISR1, isr1, false);
		if (!r && isr2)
			r = kk_fcp_yaz_tek(KK_FCP_REG_ISR2, isr2, false);
		if (!r)
			r = kk_fcp_yaz_tek(KK_FCP_REG_CMD, KK_FCP_CMD_SBRRD, true);
		if (!r)
			r = kk_fcp_yaz_tek(KK_FCP_REG_ADDR, saddr, true);
		if (!r)
			r = kk_fcp_yaz_tek(KK_FCP_REG_CNTL, KK_FCP_CNTL_ENABLE | KK_FCP_CNTL_SNDCMD, false);
		if (r)
			return r;
		if (!kk_fcp_cmd_bekle())
			return kk_fcp_oku_tek(KK_FCP_REG_RDATA, val);
		/* Kisa FCP restart */
		(void)kk_fcp_yaz_tek(KK_FCP_REG_CNTL, 0x00u, false);
		usleep_range(9000, 10000);
		(void)kk_fcp_yaz_tek(KK_FCP_REG_CNTL, KK_FCP_CNTL_ENABLE, false);
		msleep(30);
	}
	return -EIO;
}

static int kk_fcp_slave_yaz(u8 saddr, u8 val)
{
	u8 isr1 = 0, isr2 = 0;
	int den, r;

	for (den = 0; den < 3; den++) {
		r = kk_fcp_oku_tek(KK_FCP_REG_ISR1, &isr1);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_ISR2, &isr2);
		if (!r && isr1)
			r = kk_fcp_yaz_tek(KK_FCP_REG_ISR1, isr1, false);
		if (!r && isr2)
			r = kk_fcp_yaz_tek(KK_FCP_REG_ISR2, isr2, false);
		if (!r)
			r = kk_fcp_yaz_tek(KK_FCP_REG_CMD, KK_FCP_CMD_SBRWR, true);
		if (!r)
			r = kk_fcp_yaz_tek(KK_FCP_REG_ADDR, saddr, true);
		if (!r)
			r = kk_fcp_yaz_tek(KK_FCP_REG_DATA0, val, true);
		if (!r)
			r = kk_fcp_yaz_tek(KK_FCP_REG_CNTL, KK_FCP_CNTL_ENABLE | KK_FCP_CNTL_SNDCMD, false);
		if (r)
			return r;
		if (!kk_fcp_cmd_bekle())
			return 0;
		(void)kk_fcp_yaz_tek(KK_FCP_REG_CNTL, 0x00u, false);
		usleep_range(9000, 10000);
		(void)kk_fcp_yaz_tek(KK_FCP_REG_CNTL, KK_FCP_CNTL_ENABLE, false);
		msleep(30);
	}
	return -EIO;
}

static bool kk_fcp_gadget_aktif_mi(void)
{
	bool (*gfn)(void *ctx) = READ_ONCE(g_fcp.gadget_fn);
	void *gctx = READ_ONCE(g_fcp.mux_ctx);

	smp_rmb();
	return gfn ? gfn(gctx) : true; /* guvenli varsayilan: bilinmiyorsa kilitli */
}

/* G184-B: D+/D- anahtar + APPLE_DETECT kapat/ac (yalniz tek kullanimlik arm ile acilir) */
static int kk_fcp_mux_ayarla(bool ac, bool dcp_kesin, bool mux_izin)
{
	int (*mfn)(void *ctx, bool ac) = READ_ONCE(g_fcp.mux_fn);
	void *mctx = READ_ONCE(g_fcp.mux_ctx);
	u8 e1_once = 0;
	int r;

	smp_rmb();
	if (!ac) {
		if (!g_fcp.mux_acik)
			return 0;
		if (mfn)
			(void)mfn(mctx, false);
		g_fcp.mux_yazma_izin = true;
		(void)kk_fcp_yaz_maske(KK_FCP_REG_APPLE_DET,
				       KK_FCP_APPLE_DET_BIT,
				       g_fcp.k_e1_once & KK_FCP_APPLE_DET_BIT, true);
		g_fcp.mux_yazma_izin = false;
		g_fcp.mux_acik = false;
		return 0;
	}

	r = kk_fcp_mux_izin(mux_izin, dcp_kesin, kk_fcp_gadget_aktif_mi(), false);
	if (r) {
		g_fcp.mux_red_say++;
		return r;
	}
	if (!mfn) {
		g_fcp.mux_red_say++;
		return -ENODEV;
	}
	r = kk_fcp_oku_tek(KK_FCP_REG_APPLE_DET, &e1_once);
	if (r) {
		g_fcp.mux_red_say++;
		return r;
	}
	g_fcp.k_e1_once = e1_once;
	g_fcp.son_e1_reg = e1_once;
	r = mfn(mctx, true);
	if (r) {
		g_fcp.mux_red_say++;
		return r;
	}
	g_fcp.mux_yazma_izin = true;
	r = kk_fcp_yaz_maske(KK_FCP_REG_APPLE_DET, KK_FCP_APPLE_DET_BIT, 0x00u, true);
	g_fcp.mux_yazma_izin = false;
	if (r) {
		(void)mfn(mctx, false);
		g_fcp.mux_red_say++;
		return r;
	}
	g_fcp.mux_acik = true;
	g_fcp.mux_yazma_say++;
	return 0;
}

/* Faz 5a: 4.9 hi6523_fcp_adapter_detect + 9 V yetenek kontrolu */
static int kk_fcp_algila(bool mux_izin)
{
	u8 st = 0, d60 = 0, id0 = 0, cap = 0, maxv = 0;
	int i, r;

	/* G184-B: mux acilisi (mux_izin=false iken -EPERM doner, 0 mux yazmasi) */
	if (mux_izin) {
		r = kk_fcp_mux_ayarla(true, g_fcp.son_dcp, true);
		if (r)
			return r;
		/* 4.9 hisi_scharger_v300: VDP_SRC + APPLE_DETECT=0 oturmasi icin 100 ms bekle */
		msleep(100);
	} else {
		/* Negatif yol denetimi: kilit aktif, 0 mux yazmasi */
		(void)kk_fcp_mux_ayarla(true, g_fcp.son_dcp, false);
	}

	r = kk_fcp_oku_tek(KK_FCP_REG_STATUIS, &st);
	if (r)
		return r;
	if ((st & KK_FCP_STATUIS_GOOD) != KK_FCP_STATUIS_GOOD) {
		r = kk_fcp_yaz_tek(KK_FCP_REG_CTRL, KK_FCP_CTRL_DET_EN, true);
		if (!r)
			r = kk_fcp_yaz_tek(KK_FCP_REG_CTRL, KK_FCP_CTRL_DET_EN | KK_FCP_CTRL_CMP_EN, true);
		if (r)
			goto temizle;
		for (i = 0; i < 20; i++) {
			r = kk_fcp_oku_tek(KK_FCP_REG_ADAP_CTRL, &d60);
			if (!r && (d60 & 0x01u))
				break;
			msleep(100);
		}
		if (i == 20) {
			r = -ENODEV;
			goto temizle;
		}
		r = kk_fcp_yaz_tek(KK_FCP_REG_CNTL, KK_FCP_CNTL_ENABLE, true);
		if (r)
			goto temizle;
		for (i = 0; i < 20; i++) {
			r = kk_fcp_oku_tek(KK_FCP_REG_STATUIS, &st);
			if (!r && (st & KK_FCP_STATUIS_GOOD) == KK_FCP_STATUIS_GOOD)
				break;
			msleep(100);
		}
		if (i == 20) {
			r = -ENODEV;
			goto temizle;
		}
	}

	/* Adaptor kimligi ve ayrik gerilim yetenegi (5V/9V) */
	r = kk_fcp_slave_oku(KK_FCP_SLAVE_ID0, &id0);
	if (r)
		goto temizle;
	r = kk_fcp_slave_oku(KK_FCP_SLAVE_CAP, &cap);
	if (r || cap < 1 || cap > 2) {
		r = r ? r : -EOPNOTSUPP;
		goto temizle;
	}
	r = kk_fcp_slave_oku((u8)(0x30u + cap), &maxv);
	if (r || maxv < KK_FCP_VOUT_9V) {
		r = r ? r : -EOPNOTSUPP;
		goto temizle;
	}
	pr_info("kk_fcp: FCP adaptor algilandi: id0=0x%02x cap=%u maxv=%u.%uV (9.0V tavan)\n",
		id0, cap, maxv / 10, maxv % 10);
	return 0;

temizle:
	(void)kk_fcp_yaz_tek(KK_FCP_REG_CNTL, 0x00u, false);
	(void)kk_fcp_yaz_tek(KK_FCP_REG_CTRL, 0x00u, false);
	(void)kk_fcp_mux_ayarla(false, false, false);
	return r;
}

static void kk_fcp_sifirla_5v_kilitli(const char *neden, bool kilitle)
{
	u8 chg0 = 0;

	if (!g_fcp.bagli) {
		g_fcp.durum = kilitle ? KK_FCP_KILITLI_5V : KK_FCP_KAPALI_5V;
		g_fcp.oturum_kilitli = kilitle;
		g_fcp.ovp_akim_kuruldu = false;
		g_fcp.son_neden = neden;
		return;
	}

	/* 1) Gecici CHG_EN=0 */
	if (!kk_fcp_oku_tek(KK_FCP_REG_CHG0, &chg0) && (chg0 & KK_HI_CHG_EN))
		(void)kk_fcp_yaz_tek(KK_FCP_REG_CHG0, (u8)(chg0 & ~KK_HI_CHG_EN), false);

	/* 2) FCP adaptor 5 V istegi (basarisiz olsa da master reset devam eder) */
	if (g_fcp.fcp_algilandi) {
		(void)kk_fcp_slave_yaz(KK_FCP_SLAVE_VOUT, KK_FCP_VOUT_5V);
		(void)kk_fcp_slave_yaz(KK_FCP_SLAVE_OUTCTRL, 0x01u);
	}

	/* 3) Akim ve 5 V buck/OVP eski degerlerine donus */
	(void)kk_fcp_yaz_maske(KK_FCP_REG_IIN, 0x7Cu, (u8)(KK_FCP_IIN_5V_KOD << 2), false);
	(void)kk_fcp_yaz_maske(KK_FCP_REG_ICHG, 0x1Fu, KK_FCP_ICHG_5V_KOD, false);
	if (g_fcp.kayit_var) {
		(void)kk_fcp_yaz_maske(KK_FCP_REG_VBUS_VSET, 0x03u, 0x00u, false);
		(void)kk_fcp_yaz_tek(KK_FCP_REG_BUCK_62, g_fcp.k_b62, false);
		(void)kk_fcp_yaz_tek(KK_FCP_REG_BUCK_64, g_fcp.k_b64, false);
		(void)kk_fcp_yaz_tek(KK_FCP_REG_BUCK_71, g_fcp.k_b71, false);
		(void)kk_fcp_yaz_tek(KK_FCP_REG_BUCK_95, g_fcp.k_b95, false);
		(void)kk_fcp_yaz_tek(KK_FCP_REG_OVP, g_fcp.k_ovp_e0, false);
	} else {
		(void)kk_fcp_yaz_maske(KK_FCP_REG_VBUS_VSET, 0x03u, 0x00u, false);
	}

	/* 4) FCP master reset + kapat + soft reset + D+/D- USB PHY geri donus */
	(void)kk_fcp_yaz_tek(KK_FCP_REG_CNTL, KK_FCP_CNTL_ENABLE | KK_FCP_CNTL_MSTR_RST, false);
	msleep(25);
	(void)kk_fcp_yaz_tek(KK_FCP_REG_CNTL, 0x00u, false);
	(void)kk_fcp_yaz_tek(KK_FCP_REG_CTRL, 0x00u, false);
	(void)kk_fcp_yaz_tek(KK_FCP_REG_SOFT_RST, 0x04u, false);
	(void)kk_fcp_mux_ayarla(false, false, false);

	g_fcp.sifirlama_say++;
	g_fcp.oturum_kilitli = kilitle;
	g_fcp.ovp_akim_kuruldu = false;
	g_fcp.fcp_algilandi = false;
	g_fcp.durum = kilitle ? KK_FCP_KILITLI_5V : KK_FCP_KAPALI_5V;
	g_fcp.son_neden = neden;
	pr_info("kk_fcp: 5V sifirlama tamam (neden=%s kilit=%u yazma=%u)\n",
		neden, kilitle, g_fcp.yazma_say);
}

/* 1. adim: 9 V oncesi OVP + buck 9 V + IIN/ICHG <= 2 A */
static int kk_fcp_ovp_akim_kur(void)
{
	u8 chg0 = 0, r95 = 0;
	int r;

	if (!g_fcp.kayit_var) {
		r = kk_fcp_oku_tek(KK_FCP_REG_VER, &g_fcp.chip_ver);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_OVP, &g_fcp.k_ovp_e0);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_VBUS_VSET, &g_fcp.k_vset_a0);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_BUCK_62, &g_fcp.k_b62);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_BUCK_64, &g_fcp.k_b64);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_BUCK_71, &g_fcp.k_b71);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_BUCK_95, &g_fcp.k_b95);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_IIN, &g_fcp.k_iin_60);
		if (!r)
			r = kk_fcp_oku_tek(KK_FCP_REG_ICHG, &g_fcp.k_ichg_91);
		if (r)
			return r;
		g_fcp.kayit_var = true;
	}

	/* Gecici CHG_EN=0 */
	r = kk_fcp_oku_tek(KK_FCP_REG_CHG0, &chg0);
	if (r)
		return r;
	if (chg0 & KK_HI_CHG_EN) {
		r = kk_fcp_yaz_tek(KK_FCP_REG_CHG0, (u8)(chg0 & ~KK_HI_CHG_EN), true);
		if (r)
			return r;
	}

	/* OVP [4:1]=0x02 (4.9 CHG_UVP_OVP_VOLTAGE_MAX) */
	r = kk_fcp_yaz_maske(KK_FCP_REG_OVP, 0x1Eu, 0x04u, true);
	if (r)
		return r;
	/* 9 V buck ayarlari (4.9 hi6523_vbus_init_set VBUS_VSET_9V) */
	r = kk_fcp_yaz_maske(KK_FCP_REG_VBUS_VSET, 0x03u, 0x01u, true);
	if (!r)
		r = kk_fcp_yaz_tek(KK_FCP_REG_BUCK_62, 0x2Cu, true);
	if (!r)
		r = kk_fcp_yaz_tek(KK_FCP_REG_BUCK_64, 0x40u, true);
	if (!r)
		r = kk_fcp_yaz_tek(KK_FCP_REG_BUCK_71, 0x55u, true);
	if (!r) {
		r95 = (g_fcp.chip_ver == 0x00u || g_fcp.chip_ver == 0x10u) ? 0x07u
			: (u8)((g_fcp.k_b95 & ~0x07u) | 0x03u);
		r = kk_fcp_yaz_tek(KK_FCP_REG_BUCK_95, r95, true);
	}
	/* Giris akimi <= 2000 mA (1800 mA), sarj akimi <= 2000 mA (1400 mA) */
	if (!r)
		r = kk_fcp_yaz_maske(KK_FCP_REG_IIN, 0x7Cu, (u8)(KK_FCP_IIN_9V_KOD << 2), true);
	if (!r)
		r = kk_fcp_yaz_maske(KK_FCP_REG_ICHG, 0x1Fu, KK_FCP_ICHG_9V_KOD, true);
	if (r)
		return r;

	g_fcp.ovp_akim_kuruldu = true;
	g_fcp.durum = KK_FCP_HAZIRLA_OVP_AKIM;
	pr_info("kk_fcp: 1. adim OVP + 9V buck + IIN<=2A / ICHG=1400mA kuruldu (ver=0x%02x)\n",
		g_fcp.chip_ver);
	return 0;
}

/* 2. adim: adaptoru 9 V'a cikar + dahili VBUS ADC ile 8500-9500 mV dogrula */
static int kk_fcp_9v_yukselt(void)
{
	u8 geri = 0;
	int i, vmv = 0, r;

	r = kk_fcp_slave_yaz(KK_FCP_SLAVE_VOUT, KK_FCP_VOUT_9V);
	if (!r)
		r = kk_fcp_slave_oku(KK_FCP_SLAVE_VOUT, &geri);
	if (r || geri != KK_FCP_VOUT_9V)
		return r ? r : -EIO;
	r = kk_fcp_slave_yaz(KK_FCP_SLAVE_OUTCTRL, 0x01u);
	if (r)
		return r;

	for (i = 0; i < 10; i++) {
		if (!kk_fcp_vbus_adc_oku(&vmv) &&
		    vmv >= KK_FCP_VBUS_9V_OK_MIN && vmv <= KK_FCP_VBUS_9V_OK_MAX) {
			g_fcp.son_vbus_mv = vmv;
			g_fcp.durum = KK_FCP_AKTIF_9V;
			g_fcp.son_neden = "9v-aktif";
			pr_info("kk_fcp: 9 V AKTIF (vbus_adc=%d mV, %d ms)\n", vmv, i * 100);
			return 0;
		}
		msleep(100);
	}
	pr_warn("kk_fcp: 9 V VBUS ADC dogrulanamadi (son=%d mV) -> 5 V donus\n", vmv);
	return -EIO;
}

static void kk_fcp_telemetri_tazele(struct kk_fcp_girdi *g, bool adc_oku)
{
	u8 s0 = 0, b0 = 0, c1 = 0;
	int vb = 0, vbat = 0, ibat = 0, pil_mc = -999000, chip_mc = -999000, soc_mc = 0;
	bool pil_ok = false, ust_ulasti = false;
	unsigned long sarj_tik = jiffies;
	int r_pil, r_chip, r_soc;

	memset(g, 0, sizeof(*g));
	g->mevcut = g_fcp.durum;
	g->hizli_sarj_istek = g_fcp.hizli_sarj_istek;
	g->oturum_kilitli = g_fcp.oturum_kilitli;
	g->ovp_akim_kuruldu = g_fcp.ovp_akim_kuruldu;
	g->fcp_algilandi = g_fcp.fcp_algilandi;

	if (!kk_sensor_vbus(&vb))
		g->vbus_var = !!vb;
	g->dcp_kesin = g->vbus_var && kk_faz4_dcp_kesin();

	if (g_fcp.bagli && !kk_fcp_oku_tek(KK_FCP_REG_STATUS0, &s0)) {
		g->buck_ok = !!(s0 & 0x80u);
		g->dpm_veya_therm = !!(s0 & (0x04u | 0x02u));
		g_fcp.son_therm = !!(s0 & 0x02u);
		g_fcp.son_dpm = !!(s0 & 0x04u);
	}
	if (g_fcp.bagli && !kk_fcp_oku_tek(KK_FCP_REG_IIN, &b0)) {
		g_fcp.son_iin_ma = kk_hi_iin_ma(b0);
		g->iin_ma = g_fcp.son_iin_ma;
	}
	if (g_fcp.bagli && !kk_fcp_oku_tek(KK_FCP_REG_ICHG, &c1))
		g_fcp.son_ichg_ma = kk_hi_ichg_ma(c1);
	{
		u8 e1 = 0;

		if (g_fcp.bagli && !kk_fcp_oku_tek(KK_FCP_REG_APPLE_DET, &e1))
			g_fcp.son_e1_reg = e1;
	}

	r_pil = kk_sensor_pil(&vbat, &ibat, &pil_mc, &pil_ok);
	if (!r_pil) {
		if (g_fcp.onceki_pil_var) {
			int dv = vbat - g_fcp.onceki_vbat_mv;
			int di = ibat - g_fcp.onceki_ibat_ma;
			int yeni_r = kk_fcp_r_tahmin_guncelle(g_fcp.r_mohm, dv, di);

			if (yeni_r != g_fcp.r_mohm) {
				pr_info("kk_fcp: canli R tahmini %d -> %d mOhm (dv=%d mV di=%d mA)\n",
					g_fcp.r_mohm, yeni_r, dv, di);
				g_fcp.r_mohm = yeni_r;
			}
		}
		g_fcp.onceki_vbat_mv = vbat;
		g_fcp.onceki_ibat_ma = ibat;
		g_fcp.onceki_pil_var = true;
		g->vbat_mv = vbat;
		g->ibat_ma = ibat;
		g->r_mohm = g_fcp.r_mohm;
		g->pil_mc = pil_mc;
		g->pil_sic_gecerli = pil_ok;
		g_fcp.son_vbat_mv = vbat;
		g_fcp.son_ibat_ma = ibat;
		g_fcp.son_pil_mc = pil_mc;
		g_fcp.son_v_dinlenik_mv = kk_fcp_dinlenik_mv(vbat, ibat, g_fcp.r_mohm);
	}
	r_chip = kk_sensor_sarj_sicaklik(&chip_mc);
	if (!r_chip && chip_mc > -40000 && chip_mc < 125000) {
		g->chip_mc = chip_mc;
		g->chip_sic_gecerli = true;
		g_fcp.son_chip_mc = chip_mc;
	}
	{
		bool soc_ok = false;

		r_soc = kk_sensor_soc_max(&soc_mc, &soc_ok);
		if (!r_soc && soc_ok) {
			g->soc_mc = soc_mc;
			g_fcp.son_soc_mc = soc_mc;
		}
	}

	kk_sarj_fcp_bilgi(&ust_ulasti, &sarj_tik);
	g->ust_sinir_ulasti = ust_ulasti;
	g->ust_mv = kk_sarj_ust_mv();
	g_fcp.son_ust_mv = g->ust_mv;

	/* G182-A.2: cekirdek sarj tiki (<=25s) ve etkinse kullanici nabzi (<=20s) */
	if (g->mevcut == KK_FCP_AKTIF_9V || g->mevcut == KK_FCP_HAZIRLA_OVP_AKIM) {
		if (time_after(jiffies, sarj_tik + msecs_to_jiffies(KK_FCP_SARJ_TIK_MAX_MS)))
			g->nabiz_kayip = true;
		if (g_fcp.nabiz_etkin &&
		    time_after(jiffies, g_fcp.nabiz_son + msecs_to_jiffies(KK_FCP_NABIZ_MAX_MS)))
			g->nabiz_kayip = true;
	}

	if (adc_oku && g_fcp.bagli && g->vbus_var) {
		int vmv = -1;

		if (!kk_fcp_vbus_adc_oku(&vmv)) {
			g_fcp.son_vbus_mv = vmv;
			g->vbus_mv = vmv;
		} else {
			g->iletisim_hatasi = true;
		}
	} else {
		g->vbus_mv = g_fcp.son_vbus_mv;
	}

	g_fcp.son_vbus_var = g->vbus_var;
	g_fcp.son_dcp = g->dcp_kesin;
}

static void kk_fcp_iz_fn(struct work_struct *w)
{
	struct kk_fcp_girdi g;
	struct kk_fcp_eylem e;
	enum kk_fcp_arm_eylem arm_e;
	bool aktif_kal, giz_hizli, mux_bu_tur = false;

	mutex_lock(&g_fcp.mtx);
	if (!g_fcp.bagli) {
		mutex_unlock(&g_fcp.mtx);
		return;
	}

	/* Yalniz DCP'de istek aciksa veya 9 V etkinse VBUS ADC oku (SDP'de 0 I2C yazmasi!) */
	kk_fcp_telemetri_tazele(&g, g_fcp.durum == KK_FCP_AKTIF_9V ||
				    g_fcp.durum == KK_FCP_HAZIRLA_OVP_AKIM ||
				    (g_fcp.hizli_sarj_istek && kk_faz4_dcp_kesin()));

	if (g.vbus_var && g.dcp_kesin && g_fcp.mux_arm)
		g_fcp.mux_dcp_goruldu = true;

	/* G184-B.1: tek kullanimlik arm durumu (geriye donuk uyumluluk) */
	arm_e = kk_fcp_mux_arm_karar(g_fcp.mux_arm,
				     g_fcp.mux_arm && time_after(jiffies, g_fcp.mux_arm_son),
				     g.vbus_var, g.dcp_kesin,
				     kk_fcp_gadget_aktif_mi(), g_fcp.mux_dcp_goruldu);
	if (arm_e == KK_FCP_ARM_IPTAL_SURE || arm_e == KK_FCP_ARM_IPTAL_KABLO) {
		g_fcp.mux_arm = false;
		g_fcp.mux_dcp_goruldu = false;
		pr_info("kk_fcp: mux_tek_sefer otomatik 0 (%s)\n",
			arm_e == KK_FCP_ARM_IPTAL_SURE ? "5dk-zaman-asimi" : "kablo-cikti");
	}

	/* Kablo cikinca oturum kilidi, mux, deneme sayaci ve FCP algilama sifirlanir */
	if (!g.vbus_var) {
		(void)kk_fcp_mux_ayarla(false, false, false);
		g_fcp.oturum_kilitli = false;
		g_fcp.fcp_algilandi = false;
		g_fcp.fcp_denendi = false;
		g_fcp.fcp_deneme_say = 0;
		g_fcp.son_vbus_mv = 0;
		if (g_fcp.durum == KK_FCP_KILITLI_5V)
			g_fcp.durum = KK_FCP_KAPALI_5V;
	}

	/* G183-C / G186-C.3 negatif kilit: DCP degilse veya gadget aktifse mux asla acilmaz (0 yazma) */
	if (g_fcp.hizli_sarj_istek && g.vbus_var && !g.dcp_kesin && !g_fcp.fcp_denendi) {
		g_fcp.fcp_denendi = true;
		(void)kk_fcp_mux_ayarla(true, false, true);
	}

	/*
	 * G186-C.1: Ayarlar > Pil anahtari dogrudan calisir (tak-cikar gerekmez).
	 * DCP + gadget=0 + OTG=0 iken takis basina en cok KK_FCP_DENEME_MAX (2) FCP denemesi;
	 * 2 denemede de FCP gelmezse 5 V'ta kalinir (neden=fcp-yok).
	 */
	if (g_fcp.hizli_sarj_istek && g.vbus_var && g.dcp_kesin &&
	    !g_fcp.fcp_algilandi && !g_fcp.oturum_kilitli &&
	    g_fcp.fcp_deneme_say < KK_FCP_DENEME_MAX) {
		bool gadget_aktif = kk_fcp_gadget_aktif_mi();

		if (!gadget_aktif) {
			g_fcp.fcp_deneme_say++;
			g_fcp.fcp_denendi = (g_fcp.fcp_deneme_say >= KK_FCP_DENEME_MAX);
			if (g_fcp.mux_arm) {
				g_fcp.mux_arm = false;
				g_fcp.mux_dcp_goruldu = false;
			}
			mux_bu_tur = true;
			pr_info("kk_fcp: FCP algilama denemesi %u/%u (dogrudan DCP, gadget=0)\n",
				g_fcp.fcp_deneme_say, KK_FCP_DENEME_MAX);
			if (!kk_fcp_algila(mux_bu_tur)) {
				g_fcp.fcp_algilandi = true;
				g.fcp_algilandi = true;
				g_fcp.fcp_denendi = true;
			} else {
				g_fcp.son_neden = (g_fcp.fcp_deneme_say >= KK_FCP_DENEME_MAX) ?
						  "fcp-yok" : "fcp-yeniden-dene";
			}
		} else {
			(void)kk_fcp_mux_ayarla(true, true, true);
		}
	}

	kk_fcp_karar(&g, &e);
	if (g_fcp.hizli_sarj_istek && g.vbus_var && g.dcp_kesin &&
	    !g_fcp.fcp_algilandi && g_fcp.fcp_deneme_say >= KK_FCP_DENEME_MAX &&
	    e.tur == KK_FCP_EYLEM_YOK && !strcmp(e.neden, "kosul-kapali"))
		g_fcp.son_neden = "fcp-yok";
	else
		g_fcp.son_neden = e.neden;

	if (e.tur == KK_FCP_EYLEM_5V_SIFIRLA) {
		kk_fcp_sifirla_5v_kilitli(e.neden, e.kilitle);
	} else if (e.tur == KK_FCP_EYLEM_OVP_VE_AKIM_KUR) {
		if (kk_fcp_ovp_akim_kur())
			kk_fcp_sifirla_5v_kilitli("ovp-akim-hata", true);
	} else if (e.tur == KK_FCP_EYLEM_9V_YUKSELT) {
		if (kk_fcp_9v_yukselt())
			kk_fcp_sifirla_5v_kilitli("9v-yukselt-hata", true);
	}

	giz_hizli = (g_fcp.durum == KK_FCP_AKTIF_9V || g_fcp.durum == KK_FCP_HAZIRLA_OVP_AKIM);
	if (giz_hizli) {
		pr_info("kk_fcp: 9v-iz vbus=%d mV iin=%d mA ichg=%d mA ibat=%d mA vbat=%d mV v_din=%d mV r=%d mOhm ust=%d mV pil=%d mC chip_ch5=%d mC soc=%d mC therm=%u dpm=%u\n",
			g_fcp.son_vbus_mv, g_fcp.son_iin_ma, g_fcp.son_ichg_ma,
			g_fcp.son_ibat_ma, g_fcp.son_vbat_mv, g_fcp.son_v_dinlenik_mv,
			g_fcp.r_mohm, g_fcp.son_ust_mv, g_fcp.son_pil_mc,
			g_fcp.son_chip_mc, g_fcp.son_soc_mc, g_fcp.son_therm, g_fcp.son_dpm);
	}
	aktif_kal = g_fcp.hizli_sarj_istek || giz_hizli || g_fcp.mux_arm;
	mutex_unlock(&g_fcp.mtx);

	if (aktif_kal)
		schedule_delayed_work(&g_fcp.iz, giz_hizli ? KK_FCP_IZ_PERIYOT_AKTIF : KK_FCP_IZ_PERIYOT);
}

static int kk_fcp_reboot_cb(struct notifier_block *nb, unsigned long action, void *data)
{
	kk_fcp_sigorta();
	return NOTIFY_DONE;
}

static struct notifier_block kk_fcp_reboot_nb = {
	.notifier_call = kk_fcp_reboot_cb,
	.priority = 210,	/* kk_sarj kapanis kancasindan (200) once 5 V'a indir */
};

/* ---------------- Dis cekirdek kancalari ---------------- */

int kk_fcp_bagla(struct device *dev, void *ctx,
		 int (*oku)(void *ctx, u8 reg, u8 *val),
		 int (*yaz)(void *ctx, u8 reg, u8 val))
{
	mutex_lock(&g_fcp.mtx);
	g_fcp.arka.dev = dev;
	g_fcp.arka.ctx = ctx;
	g_fcp.arka.oku = oku;
	g_fcp.arka.yaz = yaz;
	g_fcp.bagli = true;
	mutex_unlock(&g_fcp.mtx);
	dev_info(dev, "kk_fcp: hi6523 I2C arka ucu baglandi (varsayilan KAPALI 5V, 0 yazma)\n");
	return 0;
}
EXPORT_SYMBOL_GPL(kk_fcp_bagla);

void kk_fcp_ayir(void)
{
	cancel_delayed_work_sync(&g_fcp.iz);
	mutex_lock(&g_fcp.mtx);
	if (g_fcp.durum == KK_FCP_AKTIF_9V || g_fcp.durum == KK_FCP_HAZIRLA_OVP_AKIM)
		kk_fcp_sifirla_5v_kilitli("surucu-ayrildi", true);
	g_fcp.bagli = false;
	g_fcp.arka.ctx = NULL;
	g_fcp.arka.oku = NULL;
	g_fcp.arka.yaz = NULL;
	mutex_unlock(&g_fcp.mtx);
}
EXPORT_SYMBOL_GPL(kk_fcp_ayir);

void kk_fcp_mux_kaydet(int (*fn)(void *ctx, bool ac), bool (*gadget_fn)(void *ctx), void *ctx)
{
	WRITE_ONCE(g_fcp.mux_ctx, ctx);
	WRITE_ONCE(g_fcp.gadget_fn, gadget_fn);
	smp_wmb();
	WRITE_ONCE(g_fcp.mux_fn, fn);
}
EXPORT_SYMBOL_GPL(kk_fcp_mux_kaydet);

void kk_fcp_mux_birak(void)
{
	WRITE_ONCE(g_fcp.mux_fn, NULL);
	WRITE_ONCE(g_fcp.gadget_fn, NULL);
}
EXPORT_SYMBOL_GPL(kk_fcp_mux_birak);

bool kk_fcp_aktif(void)
{
	enum kk_fcp_durum d = READ_ONCE(g_fcp.durum);

	return d == KK_FCP_HAZIRLA_OVP_AKIM || d == KK_FCP_AKTIF_9V;
}
EXPORT_SYMBOL_GPL(kk_fcp_aktif);

int kk_fcp_ichg_tavan_ma(void)
{
	return kk_fcp_aktif() ? KK_HI_ICHG_FCP_TAVAN : KK_HI_ICHG_TAVAN;
}
EXPORT_SYMBOL_GPL(kk_fcp_ichg_tavan_ma);

void kk_fcp_sigorta(void)
{
	mutex_lock(&g_fcp.mtx);
	g_fcp.hizli_sarj_istek = false;
	g_fcp.mux_arm = false;
	g_fcp.mux_dcp_goruldu = false;
	if (g_fcp.durum == KK_FCP_AKTIF_9V || g_fcp.durum == KK_FCP_HAZIRLA_OVP_AKIM)
		kk_fcp_sifirla_5v_kilitli("sigorta-reboot", true);
	else
		(void)kk_fcp_mux_ayarla(false, false, false);
	mutex_unlock(&g_fcp.mtx);
}
EXPORT_SYMBOL_GPL(kk_fcp_sigorta);

/* ---------------- sysfs (/sys/kernel/kk_fcp/) ---------------- */

static ssize_t hizli_sarj_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%u\n", g_fcp.hizli_sarj_istek ? 1u : 0u);
}

static ssize_t hizli_sarj_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t n)
{
	bool v;
	int r = kstrtobool(buf, &v);

	if (r)
		return r;
	mutex_lock(&g_fcp.mtx);
	g_fcp.hizli_sarj_istek = v;
	if (!v) {
		if (g_fcp.durum == KK_FCP_AKTIF_9V || g_fcp.durum == KK_FCP_HAZIRLA_OVP_AKIM)
			kk_fcp_sifirla_5v_kilitli("kullanici-kapatti", false);
		else
			g_fcp.son_neden = "kapali-5v";
		g_fcp.fcp_denendi = false;
		g_fcp.fcp_deneme_say = 0;
	} else {
		g_fcp.fcp_denendi = false;
		g_fcp.fcp_deneme_say = 0;
		g_fcp.oturum_kilitli = false;
		if (g_fcp.durum == KK_FCP_KILITLI_5V)
			g_fcp.durum = KK_FCP_KAPALI_5V;
		if (g_fcp.nabiz_etkin)
			g_fcp.nabiz_son = jiffies;
		schedule_delayed_work(&g_fcp.iz, 0);
	}
	mutex_unlock(&g_fcp.mtx);
	return n;
}
static struct kobj_attribute hizli_sarj_attr = __ATTR_RW(hizli_sarj);

static ssize_t nabiz_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	unsigned int kalan = 0;
	ssize_t n;

	mutex_lock(&g_fcp.mtx);
	if (g_fcp.nabiz_etkin) {
		unsigned long bitis = g_fcp.nabiz_son + msecs_to_jiffies(KK_FCP_NABIZ_MAX_MS);

		if (time_before(jiffies, bitis))
			kalan = jiffies_to_msecs(bitis - jiffies);
	}
	n = sysfs_emit(buf, "etkin=%u kalan_ms=%u say=%u\n",
		       g_fcp.nabiz_etkin ? 1u : 0u, kalan, g_fcp.nabiz_say);
	mutex_unlock(&g_fcp.mtx);
	return n;
}

static ssize_t nabiz_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t n)
{
	bool v;
	int r = kstrtobool(buf, &v);

	if (r)
		return r;
	mutex_lock(&g_fcp.mtx);
	if (v) {
		g_fcp.nabiz_etkin = true;
		g_fcp.nabiz_son = jiffies;
		g_fcp.nabiz_say++;
	} else {
		g_fcp.nabiz_etkin = false;
	}
	mutex_unlock(&g_fcp.mtx);
	return n;
}
static struct kobj_attribute nabiz_attr = __ATTR_RW(nabiz);

static ssize_t mux_tek_sefer_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	unsigned int kalan = 0;
	ssize_t n;

	mutex_lock(&g_fcp.mtx);
	if (g_fcp.mux_arm && time_before(jiffies, g_fcp.mux_arm_son))
		kalan = jiffies_to_msecs(g_fcp.mux_arm_son - jiffies);
	n = sysfs_emit(buf, "%u kalan_ms=%u dcp_goruldu=%u arm_say=%u\n",
		       g_fcp.mux_arm ? 1u : 0u, kalan,
		       g_fcp.mux_dcp_goruldu ? 1u : 0u, g_fcp.mux_arm_say);
	mutex_unlock(&g_fcp.mtx);
	return n;
}

static ssize_t mux_tek_sefer_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t n)
{
	bool v;
	int r = kstrtobool(buf, &v);

	if (r)
		return r;
	mutex_lock(&g_fcp.mtx);
	if (v) {
		g_fcp.mux_arm = true;
		g_fcp.mux_dcp_goruldu = g_fcp.son_dcp && g_fcp.son_vbus_var;
		g_fcp.mux_arm_son = jiffies + msecs_to_jiffies(KK_FCP_MUX_ARM_MAX_MS);
		g_fcp.mux_arm_say++;
		g_fcp.fcp_denendi = false;
		pr_info("kk_fcp: mux_tek_sefer KURULDU (1 sonraki DCP, 300 sn sinir, 0 yazma)\n");
		schedule_delayed_work(&g_fcp.iz, 0);
	} else {
		g_fcp.mux_arm = false;
		g_fcp.mux_dcp_goruldu = false;
		pr_info("kk_fcp: mux_tek_sefer IPTAL (0)\n");
	}
	mutex_unlock(&g_fcp.mtx);
	return n;
}
/* G184-B.1: YALNIZ root (0600), acilista 0 */
static struct kobj_attribute mux_tek_sefer_attr = __ATTR(mux_tek_sefer, 0600,
							 mux_tek_sefer_show,
							 mux_tek_sefer_store);

static ssize_t durum_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	struct kk_fcp_girdi g;
	const char *et;
	ssize_t n;

	mutex_lock(&g_fcp.mtx);
	/* Salt okuma telemetri tazeleme (hizli_sarj=0 iken 0 I2C yazmasi) */
	kk_fcp_telemetri_tazele(&g, false);
	et = kk_fcp_durum_etiket(g_fcp.durum, g_fcp.son_vbus_var, g_fcp.son_dcp, g_fcp.fcp_algilandi);
	n = sysfs_emit(buf,
		       "durum=%d etiket=%s istek=%u kilit=%u dcp=%u fcp=%u vbus_var=%u vbus_mv=%d "
		       "iin_ma=%d ichg_ma=%d ibat_ma=%d vbat_mv=%d v_dinlenik_mv=%d r_mohm=%d ust_mv=%d "
		       "pil_mc=%d chip_mc=%d soc_mc=%d therm=%u dpm=%u neden=%s "
		       "deneme=%u/%u yazma=%u red=%u geri_hata=%u sifirlama=%u nabiz_say=%u "
		       "mux_arm=%u mux_acik=%u mux_yazma=%u mux_red=%u gadget_kilit=%u e1=0x%02x\n",
		       g_fcp.durum, et, g_fcp.hizli_sarj_istek, g_fcp.oturum_kilitli,
		       g_fcp.son_dcp, g_fcp.fcp_algilandi, g_fcp.son_vbus_var, g_fcp.son_vbus_mv,
		       g_fcp.son_iin_ma, g_fcp.son_ichg_ma, g_fcp.son_ibat_ma, g_fcp.son_vbat_mv,
		       g_fcp.son_v_dinlenik_mv, g_fcp.r_mohm, g_fcp.son_ust_mv,
		       g_fcp.son_pil_mc, g_fcp.son_chip_mc, g_fcp.son_soc_mc,
		       g_fcp.son_therm, g_fcp.son_dpm,
		       g_fcp.son_neden ? g_fcp.son_neden : "-",
		       g_fcp.fcp_deneme_say, KK_FCP_DENEME_MAX,
		       g_fcp.yazma_say, g_fcp.red_say, g_fcp.geri_hata_say,
		       g_fcp.sifirlama_say, g_fcp.nabiz_say,
		       g_fcp.mux_arm ? 1u : 0u, g_fcp.mux_acik ? 1u : 0u,
		       g_fcp.mux_yazma_say, g_fcp.mux_red_say,
		       kk_fcp_gadget_aktif_mi() ? 1u : 0u,
		       g_fcp.son_e1_reg >= 0 ? (u32)g_fcp.son_e1_reg : 0xffu);
	mutex_unlock(&g_fcp.mtx);
	return n;
}
static struct kobj_attribute durum_attr = __ATTR_RO(durum);

static ssize_t vbus_oku_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	int vmv = -1, r;

	mutex_lock(&g_fcp.mtx);
	if (!g_fcp.bagli) {
		mutex_unlock(&g_fcp.mtx);
		return -ENODEV;
	}
	r = kk_fcp_vbus_adc_oku(&vmv);
	if (!r)
		g_fcp.son_vbus_mv = vmv;
	mutex_unlock(&g_fcp.mtx);
	if (r)
		return r;
	return sysfs_emit(buf, "%d\n", vmv);
}
static struct kobj_attribute vbus_oku_attr = __ATTR_RO(vbus_oku);

static ssize_t yazmalar_show(struct kobject *k, struct kobj_attribute *a, char *buf)
{
	u32 i, bas, top;
	ssize_t n = 0;

	mutex_lock(&g_fcp.mtx);
	top = g_fcp.log_i;
	bas = top > KK_FCP_LOG_N ? top - KK_FCP_LOG_N : 0;
	for (i = bas; i < top && n < PAGE_SIZE - 64; i++) {
		const struct kk_fcp_yaz_kayit *r = &g_fcp.log[i % KK_FCP_LOG_N];

		n += sysfs_emit_at(buf, n, "#%u reg=0x%02x %02x->%02x geri=%02x rc=%d\n",
				   i, r->reg, r->once, r->istenen, r->sonra, r->rc);
	}
	mutex_unlock(&g_fcp.mtx);
	return n;
}
static struct kobj_attribute yazmalar_attr = __ATTR_RO(yazmalar);

static struct attribute *kk_fcp_attrs[] = {
	&hizli_sarj_attr.attr,
	&nabiz_attr.attr,
	&mux_tek_sefer_attr.attr,
	&durum_attr.attr,
	&vbus_oku_attr.attr,
	&yazmalar_attr.attr,
	NULL,
};
static const struct attribute_group kk_fcp_grp = { .attrs = kk_fcp_attrs };
static struct kobject *kk_fcp_kobj;

static int __init kk_fcp_init(void)
{
	int r;

	mutex_init(&g_fcp.mtx);
	INIT_DELAYED_WORK(&g_fcp.iz, kk_fcp_iz_fn);
	g_fcp.hizli_sarj_istek = false;
	g_fcp.durum = KK_FCP_KAPALI_5V;
	g_fcp.nabiz_son = jiffies;
	kk_fcp_kobj = kobject_create_and_add("kk_fcp", kernel_kobj);
	if (!kk_fcp_kobj)
		return -ENOMEM;
	r = sysfs_create_group(kk_fcp_kobj, &kk_fcp_grp);
	if (r) {
		kobject_put(kk_fcp_kobj);
		return r;
	}
	register_reboot_notifier(&kk_fcp_reboot_nb);
	pr_info("kk_fcp: Huawei FCP 9 V hazir (varsayilan KAPALI = 5 V, 0 yazma)\n");
	return 0;
}
module_init(kk_fcp_init);

MODULE_DESCRIPTION("Kara Kutu: Huawei FCP 9V hizli sarj surucusu (hi6523 I2C6 0x6B)");
MODULE_LICENSE("GPL");
