/* SPDX-License-Identifier: GPL-2.0 */
/*
 * kk-otg-karar.h (G150 / G149 B1 onayli surum): Kara Kutu USB host (OTG) durum makinesi ve koruma kurallari.
 * Hem cekirdek surucusu (drivers/misc/kk-otg.c) hem kullanici alani birim testi (kk-otg-sahte.c)
 * birebir ayni basligi derler: sinanan kod = cihazdaki kod.
 *
 * G149 B1 baglayici kosullari (tamami burada zorunlu):
 *  - Boost yalniz vbus == 0'da (uclu denetim: sarj_vbus, hi6523 STATUS0 b7, fusb302 STATUS0 b7).
 *  - Akim siniri en dusuk kademe 500 mA (0x80 [4:3] <- 3); baska kademe yok.
 *  - Asiri akim (OCP / otg_on == 0) -> hemen kapat + kilitle, yeniden deneme YOK.
 *  - 6 opt-param (0x6a, 0x6b, 0x81, 0x86, 0x8a, 0x88) yalniz 4.9 lim_set==3 degerleri;
 *    once eskiler okunur ve kaydedilir, kapanista geri yazilir ve HER YAZMA geri okunur.
 *  - Giris onkosullari: pil >= %50, pil < 35 C (<= 35000 mC), SoC < 50 C (<= 50000 mC).
 *  - Calisma kesmesi: pil < %20, vbat < 3450 mV, pil > 40 C, SoC > 60 C, Rd kaybi <= 200 ms.
 *  - Kablo geri takma kilidi: 5 canli geri okuma (0x80 b6==0, STATUS0 b6==0,
 *    Switches0==0x03, Control2 TOGGLE==0, Power==0x01) -> KABLO_GUVENLI=1.
 *  - Yasakli yazmaclar (ASLA okunmaz/yazilmaz): hi6523 0x0C; fusb302 0x3E/0x3F/0x42/0x43.
 */
#ifndef KK_OTG_KARAR_H
#define KK_OTG_KARAR_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/string.h>
#include <linux/kernel.h>
typedef u8  kk_u8;
typedef u32 kk_u32;
#else
#include <stdint.h>
#include <string.h>
#include <stdio.h>
typedef uint8_t  kk_u8;
typedef uint32_t kk_u32;
#endif

/* ---- hi6523 (schargerV300 @0x6b) ---- */
#define KK_HI_STATUS0		0x06u
#define KK_HI_STATUS0_OTG_ON	(1u << 6)
#define KK_HI_STATUS0_BUCK_OK	(1u << 7)
#define KK_HI_STATUS1		0x07u
#define KK_HI_IRQ0_YASAK	0x0Cu

#define KK_HI_OPT_6A		0x6Au
#define KK_HI_OPT_6B		0x6Bu
#define KK_HI_OTG_REG0		0x80u
#define KK_HI_OTG_EN_BIT	(1u << 6)
#define KK_HI_OTG_LIM_MASK	0x18u		/* [4:3] */
#define KK_HI_OTG_LIM_500MA	(3u << 3)	/* kod 3 = 500 mA (en dusuk) */
#define KK_HI_OPT_81		0x81u
#define KK_HI_OPT_86		0x86u
#define KK_HI_OPT_88		0x88u
#define KK_HI_OPT_8A		0x8Au
#define KK_HI_CHG_REG0		0x90u
#define KK_HI_CHG_EN_BIT	(1u << 5)
#define KK_HI_WDT_RST		0xE8u
#define KK_HI_WDT_RST_BIT	(1u << 0)

/* ---- fusb302 (@0x22) ---- */
#define KK_FUSB_DEVID		0x01u
#define KK_FUSB_SWITCHES0	0x02u
#define KK_FUSB_MEASURE		0x04u
#define KK_FUSB_CONTROL0	0x06u
#define KK_FUSB_CONTROL2	0x08u
#define KK_FUSB_POWER		0x0Bu
#define KK_FUSB_RESET		0x0Cu
#define KK_FUSB_STATUS0A	0x3Cu
#define KK_FUSB_STATUS1A	0x3Du
#define KK_FUSB_INTA_YASAK	0x3Eu
#define KK_FUSB_INTB_YASAK	0x3Fu
#define KK_FUSB_STATUS0		0x40u
#define KK_FUSB_STATUS1		0x41u
#define KK_FUSB_INT_YASAK	0x42u
#define KK_FUSB_FIFO_YASAK	0x43u

#define KK_FUSB_SW0_KAPALI	0x03u
#define KK_FUSB_SW0_CC1_SRC	0xC4u
#define KK_FUSB_SW0_CC2_SRC	0xC8u
#define KK_FUSB_MDAC_RD		0x26u	/* ~1.6 V Source Rd esigi (4.9 updateSourceMDACHigh) */
#define KK_FUSB_CTL0_80UA	0x04u	/* HOST_CUR=0b01 (80 uA Default USB), INT_MASK=0 */
#define KK_FUSB_CTL2_DRP_TOG	0x03u	/* MODE=0b01 (DRP), TOGGLE=1 */
#define KK_FUSB_CTL2_DUR	0x02u	/* MODE=0b01, TOGGLE=0 */
#define KK_FUSB_CTL2_TOG_BIT	0x01u
#define KK_FUSB_PWR_ON		0x07u
#define KK_FUSB_PWR_OFF		0x01u
#define KK_FUSB_SW_RES		0x01u

#define KK_FUSB_ST0A_TOGDONE	(1u << 6)
#define KK_FUSB_ST1A_TOGSS_SH	3u
#define KK_FUSB_ST1A_TOGSS_MSK	0x07u
#define KK_FUSB_TOGSS_CC1_RD	0x01u
#define KK_FUSB_TOGSS_CC2_RD	0x02u
#define KK_FUSB_ST0_VBUSOK	(1u << 7)
#define KK_FUSB_ST0_COMP	(1u << 5)
#define KK_FUSB_ST0_BCLVL_MSK	0x03u

/* ---- G149 B1 zorunlu koruma esikleri ---- */
#define KK_OTG_RD_ONAY_SAYI		3	/* >= 3 ardisik 200 ms yoklama = 600 ms */
#define KK_OTG_WDT_ARALIK_MS		8000u	/* <= 10 sn'de bir WDT besleme */
#define KK_OTG_OTURUM_MAKS_MS		(20u * 60u * 1000u)	/* 20 dk */
#define KK_OTG_GIRIS_YUZDE_MIN		50	/* G149 B1: baslamadan pil >= %50 */
#define KK_OTG_GIRIS_VBAT_MIN		3750	/* mV */
#define KK_OTG_GIRIS_PIL_SICAK_MAKS	35000	/* G149 B1: pil < 35 C normal */
#define KK_OTG_GIRIS_SOC_SICAK_MAKS	50000	/* G149 B1: SoC < 50 C normal */
#define KK_OTG_CALIS_YUZDE_MIN		20
#define KK_OTG_CALIS_VBAT_MIN		3450	/* mV */
#define KK_OTG_CALIS_PIL_SICAK_MAKS	40000	/* 40.0 C (mC) */
#define KK_OTG_CALIS_SOC_SICAK_MAKS	60000	/* 60.0 C (mC) */

enum kk_otg_hal {
	KK_OTG_KAPALI = 0,
	KK_OTG_TARIYOR = 1,
	KK_OTG_ACIK = 2,
	KK_OTG_KILITLI = 3,
};

enum kk_otg_neden {
	KK_OTG_N_YOK = 0,
	KK_OTG_N_KULLANICI,
	KK_OTG_N_VBUS_VAR,
	KK_OTG_N_PIL_DUSUK,
	KK_OTG_N_SICAKLIK,
	KK_OTG_N_RD_KAYIP,
	KK_OTG_N_BOOST_HATA,
	KK_OTG_N_I2C_HATA,
	KK_OTG_N_ZAMAN_ASIMI,
	KK_OTG_N_SIGORTA,
};

struct kk_otg_girdi {
	kk_u32 simdi_ms;
	int sarj_vbus;		/* 0 = yok, 1 = var, -1 = bilinmiyor */
	int pil_yuzde;		/* 0..100, -1 = bilinmiyor */
	int vbat_mv;		/* mV, <=0 = bilinmiyor */
	int pil_mc;		/* m°C */
	int soc_mc;		/* m°C */
	int sic_gecerli;	/* 1 = pil+SoC sicaklik gecerli */
};

struct kk_otg_kablo_kontrol {
	int guvenli;		/* 1 = 5/5 donanim geri okumasi TUTTU, 0 = TAKMA */
	int okuma_hata;
	kk_u8 hi_80;
	kk_u8 hi_06;
	kk_u8 fusb_02;
	kk_u8 fusb_08;
	kk_u8 fusb_0b;
};

struct kk_otg_arka {
	void *ctx;
	int (*hi_oku)(void *ctx, kk_u8 reg, kk_u8 *val);
	int (*hi_yaz)(void *ctx, kk_u8 reg, kk_u8 val);
	int (*fusb_oku)(void *ctx, kk_u8 reg, kk_u8 *val);
	int (*fusb_yaz)(void *ctx, kk_u8 reg, kk_u8 val);
	void (*rol_ayarla)(void *ctx, int host);	/* 1 = HOST, 0 = DEVICE */
	void (*sarj_otg_bildir)(void *ctx, int aktif);	/* kk-sarj "OTG var" bayragi */
	void (*log)(void *ctx, const char *satir);	/* her yazma/geri okuma kaydi */
};

struct kk_otg_durum {
	enum kk_otg_hal hal;
	enum kk_otg_neden son_neden;
	int kuru_mod;		/* 1 = Asama 2 (yalniz fusb302 Rd kesfi, boost YASAK) */
	int cc_hat;		/* 0 = yok, 1 = CC1, 2 = CC2 */
	int rd_say;		/* ardisik Rd yoklama sayisi */
	int rd_goruldu_cc;	/* kuru modda onaylanan CC (1/2) */
	int boost_aktif;
	int opt_kayitli;
	kk_u8 opt_eski[6];	/* geri alma icin 0x6a,0x6b,0x81,0x86,0x8a,0x88 eski degerleri */
	kk_u8 otg0_eski;
	kk_u32 oturum_bas_ms;
	kk_u32 son_wdt_ms;
	kk_u32 wdt_besle_say;
	kk_u32 yazma_say;
	kk_u32 geri_alma_hata;
};

static const kk_u8 k_otg_opt_reg[6] = {
	KK_HI_OPT_6A, KK_HI_OPT_6B, KK_HI_OPT_81, KK_HI_OPT_86, KK_HI_OPT_8A, KK_HI_OPT_88
};
static const kk_u8 k_otg_opt_val[6] = {
	0x3Fu, 0x5Cu, 0x5Cu, 0x39u, 0x18u, 0x9Fu	/* lim_set == 3 (500 mA) birebir 4.9 tablosu */
};

/* Derlenmis beyaz listeler (iki kat koruma) */
static inline int kk_otg_hi_oku_izinli(kk_u8 r)
{
	switch (r) {
	case KK_HI_STATUS0: case KK_HI_STATUS1:
	case KK_HI_OPT_6A: case KK_HI_OPT_6B: case KK_HI_OTG_REG0:
	case KK_HI_OPT_81: case KK_HI_OPT_86: case KK_HI_OPT_88: case KK_HI_OPT_8A:
	case KK_HI_CHG_REG0: case KK_HI_WDT_RST:
		return 1;
	default:
		return 0;
	}
}

static inline int kk_otg_hi_yaz_izinli(kk_u8 r)
{
	switch (r) {
	case KK_HI_OPT_6A: case KK_HI_OPT_6B: case KK_HI_OTG_REG0:
	case KK_HI_OPT_81: case KK_HI_OPT_86: case KK_HI_OPT_88: case KK_HI_OPT_8A:
	case KK_HI_CHG_REG0: case KK_HI_WDT_RST:
		return 1;
	default:
		return 0;
	}
}

static inline int kk_otg_fusb_oku_izinli(kk_u8 r)
{
	switch (r) {
	case KK_FUSB_DEVID: case KK_FUSB_SWITCHES0: case KK_FUSB_MEASURE:
	case KK_FUSB_CONTROL0: case KK_FUSB_CONTROL2: case KK_FUSB_POWER:
	case KK_FUSB_STATUS0A: case KK_FUSB_STATUS1A:
	case KK_FUSB_STATUS0: case KK_FUSB_STATUS1:
		return 1;
	default:
		return 0;
	}
}

static inline int kk_otg_fusb_yaz_izinli(kk_u8 r)
{
	switch (r) {
	case KK_FUSB_SWITCHES0: case KK_FUSB_MEASURE: case KK_FUSB_CONTROL0:
	case KK_FUSB_CONTROL2: case KK_FUSB_POWER: case KK_FUSB_RESET:
		return 1;
	default:
		return 0;
	}
}

#define kk_otg_log(a, ...) do { \
	if ((a) && (a)->log) { \
		char _lb[224]; \
		snprintf(_lb, sizeof(_lb), __VA_ARGS__); \
		(a)->log((a)->ctx, _lb); \
	} \
} while (0)

static inline int kk_otg_hi_yaz_dogrula(struct kk_otg_durum *s, const struct kk_otg_arka *a,
					kk_u8 reg, kk_u8 val, const char *etiket)
{
	kk_u8 rb = 0;

	if (!kk_otg_hi_yaz_izinli(reg))
		return -3;
	if (a->hi_yaz(a->ctx, reg, val) != 0)
		return -1;
	if (s)
		s->yazma_say++;
	if (a->hi_oku(a->ctx, reg, &rb) != 0)
		return -1;
	kk_otg_log(a, "hi6523 %s [0x%02x] <- 0x%02x geri=0x%02x %s",
		   etiket ? etiket : "", reg, val, rb, rb == val ? "OK" : "UYUMSUZ");
	return rb == val ? 0 : -2;
}

static inline int kk_otg_fusb_yaz_dogrula(struct kk_otg_durum *s, const struct kk_otg_arka *a,
					  kk_u8 reg, kk_u8 val, const char *etiket)
{
	kk_u8 rb = 0;

	if (!kk_otg_fusb_yaz_izinli(reg))
		return -3;
	if (a->fusb_yaz(a->ctx, reg, val) != 0)
		return -1;
	if (s)
		s->yazma_say++;
	if (a->fusb_oku(a->ctx, reg, &rb) != 0)
		return -1;
	kk_otg_log(a, "fusb302 %s [0x%02x] <- 0x%02x geri=0x%02x %s",
		   etiket ? etiket : "", reg, val, rb, rb == val ? "OK" : "UYUMSUZ");
	return rb == val ? 0 : -2;
}

static inline int kk_otg_uclu_vbus_var(const struct kk_otg_arka *a, const struct kk_otg_girdi *g)
{
	kk_u8 st0 = 0, fst0 = 0;

	if (g->sarj_vbus != 0)	/* 1 = var, -1 = bilinmiyor -> guvenli ret */
		return 1;
	if (a->hi_oku(a->ctx, KK_HI_STATUS0, &st0) != 0)
		return 1;
	if (st0 & KK_HI_STATUS0_BUCK_OK)
		return 1;
	if (a->fusb_oku(a->ctx, KK_FUSB_STATUS0, &fst0) != 0)
		return 1;
	if (fst0 & KK_FUSB_ST0_VBUSOK)
		return 1;
	return 0;
}

static inline int kk_otg_sicaklik_giris_uygun(const struct kk_otg_girdi *g)
{
	if (!g->sic_gecerli)
		return 0;
	return g->pil_mc < KK_OTG_GIRIS_PIL_SICAK_MAKS && g->soc_mc < KK_OTG_GIRIS_SOC_SICAK_MAKS;
}

static inline int kk_otg_sicaklik_calis_uygun(const struct kk_otg_girdi *g)
{
	if (!g->sic_gecerli)
		return 0;
	return g->pil_mc <= KK_OTG_CALIS_PIL_SICAK_MAKS && g->soc_mc <= KK_OTG_CALIS_SOC_SICAK_MAKS;
}

/* G149 B1 kosul 6: Kablo geri takilmadan once 5 donanim geri okumasi */
static inline int kk_otg_kablo_guvenli_kontrol(const struct kk_otg_arka *a,
					       struct kk_otg_kablo_kontrol *out)
{
	memset(out, 0, sizeof(*out));
	if (a->hi_oku(a->ctx, KK_HI_OTG_REG0, &out->hi_80) != 0 ||
	    a->hi_oku(a->ctx, KK_HI_STATUS0, &out->hi_06) != 0 ||
	    a->fusb_oku(a->ctx, KK_FUSB_SWITCHES0, &out->fusb_02) != 0 ||
	    a->fusb_oku(a->ctx, KK_FUSB_CONTROL2, &out->fusb_08) != 0 ||
	    a->fusb_oku(a->ctx, KK_FUSB_POWER, &out->fusb_0b) != 0) {
		out->okuma_hata = 1;
		out->guvenli = 0;
		return -1;
	}
	if (!(out->hi_80 & KK_HI_OTG_EN_BIT) &&
	    !(out->hi_06 & KK_HI_STATUS0_OTG_ON) &&
	    out->fusb_02 == KK_FUSB_SW0_KAPALI &&
	    !(out->fusb_08 & KK_FUSB_CTL2_TOG_BIT) &&
	    out->fusb_0b == KK_FUSB_PWR_OFF) {
		out->guvenli = 1;
	}
	return 0;
}

static inline void kk_otg_boost_kapat_ic(struct kk_otg_durum *s, const struct kk_otg_arka *a)
{
	kk_u8 v = 0, st0 = 0;
	int i;

	if (a->rol_ayarla)
		a->rol_ayarla(a->ctx, 0);
	if (a->hi_oku(a->ctx, KK_HI_OTG_REG0, &v) == 0) {
		if (v & KK_HI_OTG_EN_BIT) {
			if (kk_otg_hi_yaz_dogrula(s, a, KK_HI_OTG_REG0,
						  (kk_u8)(v & ~KK_HI_OTG_EN_BIT), "Y3-kapat") != 0)
				s->geri_alma_hata++;
		}
		if (a->hi_oku(a->ctx, KK_HI_STATUS0, &st0) == 0) {
			kk_otg_log(a, "hi6523 kapat STATUS0=0x%02x otg_on=%u",
				   st0, !!(st0 & KK_HI_STATUS0_OTG_ON));
			if (st0 & KK_HI_STATUS0_OTG_ON)
				s->geri_alma_hata++;
		}
	}
	if (s->opt_kayitli) {
		for (i = 0; i < 6; i++) {
			if (kk_otg_hi_yaz_dogrula(s, a, k_otg_opt_reg[i], s->opt_eski[i], "Y2-geri") != 0)
				s->geri_alma_hata++;
		}
		if (kk_otg_hi_yaz_dogrula(s, a, KK_HI_OTG_REG0,
					  (kk_u8)(s->otg0_eski & ~KK_HI_OTG_EN_BIT), "Y1-geri") != 0)
			s->geri_alma_hata++;
		s->opt_kayitli = 0;
	}
	if (kk_otg_fusb_yaz_dogrula(s, a, KK_FUSB_SWITCHES0, KK_FUSB_SW0_KAPALI, "Y8-geri") != 0)
		s->geri_alma_hata++;
	if (kk_otg_fusb_yaz_dogrula(s, a, KK_FUSB_CONTROL2, KK_FUSB_CTL2_DUR, "Y7-geri") != 0)
		s->geri_alma_hata++;
	if (kk_otg_fusb_yaz_dogrula(s, a, KK_FUSB_POWER, KK_FUSB_PWR_OFF, "Y5-geri") != 0)
		s->geri_alma_hata++;
	s->boost_aktif = 0;
	s->cc_hat = 0;
	s->rd_say = 0;
	s->kuru_mod = 0;
	if (a->sarj_otg_bildir)
		a->sarj_otg_bildir(a->ctx, 0);
}

static inline void kk_otg_kapat(struct kk_otg_durum *s, const struct kk_otg_arka *a,
				enum kk_otg_neden neden, int kilitle)
{
	kk_otg_boost_kapat_ic(s, a);
	s->son_neden = neden;
	s->hal = kilitle ? KK_OTG_KILITLI : KK_OTG_KAPALI;
}

static inline void kk_otg_sigorta(struct kk_otg_durum *s, const struct kk_otg_arka *a)
{
	if (s->hal == KK_OTG_KAPALI && !s->boost_aktif && !s->opt_kayitli)
		return;
	kk_otg_kapat(s, a, KK_OTG_N_SIGORTA, 1);
}

static inline int kk_otg_wdt_besle(struct kk_otg_durum *s, const struct kk_otg_arka *a, kk_u32 simdi_ms)
{
	kk_u8 v = 0;

	if (a->hi_oku(a->ctx, KK_HI_WDT_RST, &v) != 0)
		return -1;
	if (a->hi_yaz(a->ctx, KK_HI_WDT_RST, (kk_u8)(v | KK_HI_WDT_RST_BIT)) != 0)
		return -1;
	s->son_wdt_ms = simdi_ms;
	s->wdt_besle_say++;
	return 0;
}

/* Oturumu baslat (Y4-Y7: fusb302 sifirla + PWR + HOST_CUR + DRP TOGGLE); boost HENUZ acilmaz.
 * kuru=1 -> Asama 2: Rd onayini loglar ama boost ve host rolunu ACMAZ. */
static inline int kk_otg_baslat_kip(struct kk_otg_durum *s, const struct kk_otg_arka *a,
				    const struct kk_otg_girdi *g, int kuru)
{
	kk_u8 devid = 0;

	if (s->hal == KK_OTG_KILITLI)
		return -1;
	if (kk_otg_uclu_vbus_var(a, g)) {
		s->son_neden = KK_OTG_N_VBUS_VAR;
		return -2;
	}
	if (g->pil_yuzde < KK_OTG_GIRIS_YUZDE_MIN || g->vbat_mv < KK_OTG_GIRIS_VBAT_MIN) {
		s->son_neden = KK_OTG_N_PIL_DUSUK;
		return -3;
	}
	if (!kk_otg_sicaklik_giris_uygun(g)) {
		s->son_neden = KK_OTG_N_SICAKLIK;
		return -4;
	}
	/* Y4: SW_RES + O1 DeviceID geri okuma */
	if (a->fusb_yaz(a->ctx, KK_FUSB_RESET, KK_FUSB_SW_RES) != 0 ||
	    a->fusb_oku(a->ctx, KK_FUSB_DEVID, &devid) != 0 || devid == 0) {
		s->son_neden = KK_OTG_N_I2C_HATA;
		return -5;
	}
	s->yazma_say++;
	kk_otg_log(a, "fusb302 Y4-reset [0x0c] <- 0x01 devid=0x%02x", devid);
	/* Y5-Y7 */
	if (kk_otg_fusb_yaz_dogrula(s, a, KK_FUSB_POWER, KK_FUSB_PWR_ON, "Y5-pwr") != 0 ||
	    kk_otg_fusb_yaz_dogrula(s, a, KK_FUSB_CONTROL0, KK_FUSB_CTL0_80UA, "Y6-cur80uA") != 0 ||
	    kk_otg_fusb_yaz_dogrula(s, a, KK_FUSB_CONTROL2, KK_FUSB_CTL2_DRP_TOG, "Y7-drp") != 0) {
		kk_otg_kapat(s, a, KK_OTG_N_I2C_HATA, 1);
		return -6;
	}
	s->hal = KK_OTG_TARIYOR;
	s->kuru_mod = kuru ? 1 : 0;
	s->son_neden = KK_OTG_N_YOK;
	s->cc_hat = 0;
	s->rd_say = 0;
	s->rd_goruldu_cc = 0;
	s->oturum_bas_ms = g->simdi_ms;
	s->son_wdt_ms = g->simdi_ms;
	if (a->sarj_otg_bildir)
		a->sarj_otg_bildir(a->ctx, 1);
	return 0;
}

static inline int kk_otg_baslat(struct kk_otg_durum *s, const struct kk_otg_arka *a, const struct kk_otg_girdi *g)
{
	return kk_otg_baslat_kip(s, a, g, 0);
}

/* Boost acma dizisi (Y8-Y9 -> CHG_EN=0 -> O3 eski opt-param -> Y1 lim=3 -> Y2 opt-param -> Y3 otg_en=1) */
static inline int kk_otg_boost_ac(struct kk_otg_durum *s, const struct kk_otg_arka *a,
				  const struct kk_otg_girdi *g, int cc)
{
	kk_u8 chg0 = 0, otg0 = 0, st0 = 0;
	kk_u8 sw0 = (cc == 1) ? KK_FUSB_SW0_CC1_SRC : KK_FUSB_SW0_CC2_SRC;
	int i;

	if (kk_otg_uclu_vbus_var(a, g)) {
		kk_otg_kapat(s, a, KK_OTG_N_VBUS_VAR, 1);
		return -1;
	}
	/* Y8-Y9: tek CC + MDAC */
	if (kk_otg_fusb_yaz_dogrula(s, a, KK_FUSB_CONTROL2, KK_FUSB_CTL2_DUR, "Y7-dur") != 0 ||
	    kk_otg_fusb_yaz_dogrula(s, a, KK_FUSB_SWITCHES0, sw0, "Y8-cc") != 0 ||
	    kk_otg_fusb_yaz_dogrula(s, a, KK_FUSB_MEASURE, KK_FUSB_MDAC_RD, "Y9-mdac") != 0) {
		kk_otg_kapat(s, a, KK_OTG_N_I2C_HATA, 1);
		return -2;
	}
	/* Mevcut onayli yazma: CHG_EN = 0 */
	if (a->hi_oku(a->ctx, KK_HI_CHG_REG0, &chg0) != 0 ||
	    kk_otg_hi_yaz_dogrula(s, a, KK_HI_CHG_REG0, (kk_u8)(chg0 & ~KK_HI_CHG_EN_BIT), "CHG_EN=0") != 0) {
		kk_otg_kapat(s, a, KK_OTG_N_I2C_HATA, 1);
		return -3;
	}
	/* O3: opt-param ve OTG_REG0 eski degerlerini geri alma icin kaydet + logla */
	if (a->hi_oku(a->ctx, KK_HI_OTG_REG0, &s->otg0_eski) != 0) {
		kk_otg_kapat(s, a, KK_OTG_N_I2C_HATA, 1);
		return -4;
	}
	for (i = 0; i < 6; i++) {
		if (a->hi_oku(a->ctx, k_otg_opt_reg[i], &s->opt_eski[i]) != 0) {
			kk_otg_kapat(s, a, KK_OTG_N_I2C_HATA, 1);
			return -4;
		}
	}
	s->opt_kayitli = 1;
	kk_otg_log(a, "hi6523 O3-eski: 80=%02x 6a=%02x 6b=%02x 81=%02x 86=%02x 8a=%02x 88=%02x",
		   s->otg0_eski, s->opt_eski[0], s->opt_eski[1], s->opt_eski[2],
		   s->opt_eski[3], s->opt_eski[4], s->opt_eski[5]);
	/* Y1: akim siniri kod 3 (500 mA) — enable'dan ONCE */
	otg0 = (kk_u8)((s->otg0_eski & ~(KK_HI_OTG_LIM_MASK | KK_HI_OTG_EN_BIT)) | KK_HI_OTG_LIM_500MA);
	if (kk_otg_hi_yaz_dogrula(s, a, KK_HI_OTG_REG0, otg0, "Y1-500mA") != 0) {
		kk_otg_kapat(s, a, KK_OTG_N_I2C_HATA, 1);
		return -5;
	}
	/* Y2: 6 opt-param yazmaci (lim_set == 3) */
	for (i = 0; i < 6; i++) {
		if (kk_otg_hi_yaz_dogrula(s, a, k_otg_opt_reg[i], k_otg_opt_val[i], "Y2-opt") != 0) {
			kk_otg_kapat(s, a, KK_OTG_N_I2C_HATA, 1);
			return -6;
		}
	}
	/* Y3: boost ac (0x80 b6 <- 1) + STATUS0 b6 otg_on geri okuma */
	if (kk_otg_hi_yaz_dogrula(s, a, KK_HI_OTG_REG0, (kk_u8)(otg0 | KK_HI_OTG_EN_BIT), "Y3-ac") != 0) {
		kk_otg_kapat(s, a, KK_OTG_N_I2C_HATA, 1);
		return -7;
	}
	if (a->hi_oku(a->ctx, KK_HI_STATUS0, &st0) != 0 || !(st0 & KK_HI_STATUS0_OTG_ON)) {
		kk_otg_log(a, "hi6523 Y3-hata STATUS0=0x%02x (otg_on=0) -> kapat+kilitle", st0);
		kk_otg_kapat(s, a, KK_OTG_N_BOOST_HATA, 1);
		return -8;
	}
	kk_otg_log(a, "hi6523 Y3-OK STATUS0=0x%02x otg_on=1 cc=%d", st0, cc);
	(void)kk_otg_wdt_besle(s, a, g->simdi_ms);
	s->boost_aktif = 1;
	s->cc_hat = cc;
	s->hal = KK_OTG_ACIK;
	if (a->rol_ayarla)
		a->rol_ayarla(a->ctx, 1);
	return 0;
}

/* 200 ms periyodik adim */
static inline void kk_otg_adim(struct kk_otg_durum *s, const struct kk_otg_arka *a, const struct kk_otg_girdi *g)
{
	kk_u8 st0 = 0, fst0a = 0, fst1a = 0, fst0 = 0;

	if (s->hal != KK_OTG_TARIYOR && s->hal != KK_OTG_ACIK)
		return;

	/* 20 dk oturum zaman asimi */
	if ((kk_u32)(g->simdi_ms - s->oturum_bas_ms) >= KK_OTG_OTURUM_MAKS_MS) {
		kk_otg_kapat(s, a, KK_OTG_N_ZAMAN_ASIMI, 0);
		return;
	}
	/* Sicaklik koruma (calisma: pil <= 40 C, SoC <= 60 C) */
	if (!kk_otg_sicaklik_calis_uygun(g)) {
		kk_otg_kapat(s, a, KK_OTG_N_SICAKLIK, 1);
		return;
	}
	/* WDT besleme (<= 10 sn) */
	if ((kk_u32)(g->simdi_ms - s->son_wdt_ms) >= KK_OTG_WDT_ARALIK_MS) {
		if (kk_otg_wdt_besle(s, a, g->simdi_ms) != 0) {
			kk_otg_kapat(s, a, KK_OTG_N_I2C_HATA, 1);
			return;
		}
	}

	if (s->hal == KK_OTG_TARIYOR) {
		if (kk_otg_uclu_vbus_var(a, g)) {
			kk_otg_kapat(s, a, KK_OTG_N_VBUS_VAR, 1);
			return;
		}
		if (g->pil_yuzde < KK_OTG_GIRIS_YUZDE_MIN || g->vbat_mv < KK_OTG_GIRIS_VBAT_MIN) {
			kk_otg_kapat(s, a, KK_OTG_N_PIL_DUSUK, 1);
			return;
		}
		if (a->fusb_oku(a->ctx, KK_FUSB_STATUS0A, &fst0a) != 0 ||
		    a->fusb_oku(a->ctx, KK_FUSB_STATUS1A, &fst1a) != 0 ||
		    a->fusb_oku(a->ctx, KK_FUSB_STATUS0, &fst0) != 0) {
			kk_otg_kapat(s, a, KK_OTG_N_I2C_HATA, 1);
			return;
		}
		{
			kk_u8 togss = (kk_u8)((fst1a >> KK_FUSB_ST1A_TOGSS_SH) & KK_FUSB_ST1A_TOGSS_MSK);
			int cc = (togss == KK_FUSB_TOGSS_CC1_RD) ? 1 : ((togss == KK_FUSB_TOGSS_CC2_RD) ? 2 : 0);

			if ((fst0a & KK_FUSB_ST0A_TOGDONE) && cc > 0 && !(fst0 & KK_FUSB_ST0_COMP)) {
				if (s->cc_hat == cc)
					s->rd_say++;
				else {
					s->cc_hat = cc;
					s->rd_say = 1;
				}
				if (s->rd_say >= KK_OTG_RD_ONAY_SAYI) {
					if (s->kuru_mod) {
						if (s->rd_goruldu_cc != cc) {
							s->rd_goruldu_cc = cc;
							kk_otg_log(a, "kuru-mod Rd onaylandi cc=%d (boost ACILMADI)", cc);
						}
					} else {
						(void)kk_otg_boost_ac(s, a, g, cc);
					}
				}
			} else {
				if (s->kuru_mod && s->rd_goruldu_cc) {
					kk_otg_log(a, "kuru-mod Rd ayrildi (eski cc=%d)", s->rd_goruldu_cc);
					s->rd_goruldu_cc = 0;
				}
				s->cc_hat = 0;
				s->rd_say = 0;
			}
		}
		return;
	}

	/* KK_OTG_ACIK: calisma sirasinda surekli koruma yoklamasi */
	if (g->pil_yuzde < KK_OTG_CALIS_YUZDE_MIN || g->vbat_mv < KK_OTG_CALIS_VBAT_MIN) {
		kk_otg_kapat(s, a, KK_OTG_N_PIL_DUSUK, 1);
		return;
	}
	if (a->hi_oku(a->ctx, KK_HI_STATUS0, &st0) != 0 ||
	    a->fusb_oku(a->ctx, KK_FUSB_STATUS0, &fst0) != 0) {
		kk_otg_kapat(s, a, KK_OTG_N_I2C_HATA, 1);
		return;
	}
	/* Dis VBUS geri beslemesi (buck_ok veya sarj_vbus=1) -> hemen kapat + kilitle */
	if (g->sarj_vbus != 0 || (st0 & KK_HI_STATUS0_BUCK_OK)) {
		kk_otg_kapat(s, a, KK_OTG_N_VBUS_VAR, 1);
		return;
	}
	/* Donanim OCP/SCP/UVP/OVP: otg_on beklenmedik sekilde 0 -> hemen kapat + kilitle (yeniden deneme YOK) */
	if (!(st0 & KK_HI_STATUS0_OTG_ON)) {
		kk_otg_log(a, "hi6523 OCP/hata: STATUS0=0x%02x otg_on=0 -> kapat+kilitle (yeniden deneme YOK)", st0);
		kk_otg_kapat(s, a, KK_OTG_N_BOOST_HATA, 1);
		return;
	}
	/* Rd kaybi (CC Open: COMP=1 veya BC_LVL==0) -> <= 1 yoklama (<= 200 ms) hemen kapat */
	if ((fst0 & KK_FUSB_ST0_COMP) || (fst0 & KK_FUSB_ST0_BCLVL_MSK) == 0) {
		kk_otg_kapat(s, a, KK_OTG_N_RD_KAYIP, 0);
		return;
	}
}

#endif /* KK_OTG_KARAR_H */
