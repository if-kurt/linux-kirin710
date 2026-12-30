/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G181-C / G182-A: Huawei FCP 9 V hizli sarj (hi6523 I2C6 0x6B)
 * saf karar motoru ve beyaz listeli yazmac denetimi.
 *
 * Hedef adaptor: Huawei HW-090200EH0 (5 V 2 A / 9 V 2 A, USB-A).
 * Kaynak bit alanlari: 4.9 soc_schargerV300_interface.h & hisi_scharger_v300.{c,h}
 * Kurallar:
 *  - Varsayilan 5 V (hizli_sarj_istek=0 -> 0 FCP yazmasi).
 *  - 12 V (0xA0[1:0]==2 veya slave 0x2C > 90) kod duzeyinde -EPERM.
 *  - Giris akimi <= 2000 mA (0x60 [6:2] <= 14), sarj akimi <= 2000 mA (0x91 [4:0] <= 14),
 *    VTERM (0x92) ve IRQ0 (0x0C) KESIN YASAK.
 *  - Once OVP + akim sinirlari + buck 9 V kurulur, SONRA adaptor 9 V'a cikarilir.
 *  - Pil 10-40 C disi, sarj yongasi > 55 C (HKADC ch5 veya STATUS0 therm), SoC >= 60 C,
 *    ust sarj siniri, VBUS 8-9.8 V disi, cekirdek nabzi kesilmesi, hata, kablo cikisi,
 *    iletisim kopmasi veya reboot -> aninda 5 V sifirlama + oturum kilidi.
 */
#ifndef KK_FCP_KARAR_H
#define KK_FCP_KARAR_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/errno.h>
#else
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
typedef uint8_t u8;
typedef uint32_t u32;
#endif

/* hi6523 (I2C6 0x6B) FCP, ADC ve 9 V buck yazmaclari (4.9 soc_schargerV300_interface.h) */
#define KK_FCP_REG_VER		0x00u	/* salt okuma: cip surumu */
#define KK_FCP_REG_STATUS0	0x06u	/* salt okuma: b7=buck_ok b2=dpm b1=therm */
#define KK_FCP_REG_STATUIS	0x20u	/* salt okuma: b0=attach, [7:6]=dvc (SLAVE_GOOD=0xC1) */
#define KK_FCP_REG_CNTL		0x21u	/* F2: b0=sndcmd, b2=mstr_rst, b3=enable */
#define KK_FCP_REG_CMD		0x24u	/* F3: 0x0C=SBRRD, 0x0B=SBRWR */
#define KK_FCP_REG_ADDR		0x27u	/* F3: slave yazmac adresi */
#define KK_FCP_REG_DATA0	0x28u	/* F3: slave yazma verisi */
#define KK_FCP_REG_ISR1		0x39u	/* F4: W1C (b7=cmdcpl b6=ack b4=nack b3=crcpar) */
#define KK_FCP_REG_ISR2		0x3Au	/* F4: W1C (b4=crcrx b3=parrx b1=protstat) */
#define KK_FCP_REG_IRQ3		0x3Du	/* salt okuma: FCP hand fail */
#define KK_FCP_REG_IRQ4		0x3Eu	/* salt okuma: FCP enable hand fail */
#define KK_FCP_REG_CTRL		0x43u	/* F1: b2=fcp_cmp_en, b3=fcp_det_en */
#define KK_FCP_REG_ADAP_CTRL	0x45u	/* salt okuma: b0=fcp_set_d60m_r */
#define KK_FCP_REG_RDATA	0x47u	/* salt okuma: slave okuma verisi */
#define KK_FCP_REG_SOFT_RST	0x52u	/* F5: b2=soft_rst (0x04) */
#define KK_FCP_REG_IIN		0x60u	/* F12: [6:2] IIN <= 2000 mA (kod <= 14) */
#define KK_FCP_REG_BUCK_62	0x62u	/* F11: 9V/5V buck ayari */
#define KK_FCP_REG_BUCK_64	0x64u	/* F11: 9V/5V buck ayari */
#define KK_FCP_REG_BUCK_71	0x71u	/* F11: 9V/5V buck ayari */
#define KK_FCP_REG_VBUS_RDY	0x7Cu	/* salt okuma: b7=vbus_adc_rdy */
#define KK_FCP_REG_CHG0		0x90u	/* F14: b5=CHG_EN */
#define KK_FCP_REG_ICHG		0x91u	/* F13: [4:0] ICHG <= 2000 mA (kod <= 14) */
#define KK_FCP_REG_VTERM	0x92u	/* YASAK: VTERM asla degistirilmez */
#define KK_FCP_REG_BUCK_95	0x95u	/* F11: 9V/5V buck ayari */
#define KK_FCP_REG_VBUS_VSET	0xA0u	/* F10: [1:0] 0=5V, 1=9V (2=12V YASAK) */
#define KK_FCP_REG_ADC_CTRL	0xB0u	/* F8: [1:0]=ch(2=VBUS), b4=hkadc_en */
#define KK_FCP_REG_ADC_START	0xB1u	/* F8: b0=hkadc_start (yalniz 0x01) */
#define KK_FCP_REG_ADC_STAT	0xB2u	/* salt okuma: b0=hkadc_valid */
#define KK_FCP_REG_ADC_DATA1	0xB3u	/* salt okuma: [3:0] ust 4 bit */
#define KK_FCP_REG_ADC_DATA0	0xB4u	/* salt okuma: [7:0] alt 8 bit */
#define KK_FCP_REG_OVP		0xE0u	/* F9: [4:1] UVP/OVP ayari */
#define KK_FCP_REG_APPLE_DET	0xE1u	/* G183-C M1: b2=APPLE_DETECT (calisma zamaninda KAPALI) */
#define KK_FCP_APPLE_DET_BIT	0x04u

/*
 * G184-B: D+/D- FCP anahtar/izolasyon kapisi (M1: hi6523 0xE1 b2 + M2-M5: otg_bc).
 * Acilista 0; yalniz root'un kurdugu tek kullanimlik /sys/kernel/kk_fcp/mux_tek_sefer
 * anahtariyla bir sonraki DCP takisinda tek deneme (5 dk zaman asimi, otomatik 0).
 */
#define KK_FCP_MUX_ARM_MAX_MS	300000u	/* 5 dk (300 sn) icinde DCP gelmezse otomatik 0 */

enum kk_fcp_arm_eylem {
	KK_FCP_ARM_YOK = 0,
	KK_FCP_ARM_BEKLE,		/* kurulu, DCP takilmasi bekleniyor (0 yazma) */
	KK_FCP_ARM_TETIKLE_TUKET,	/* DCP geldi + gadget yok -> tek deneme ve hemen 0 */
	KK_FCP_ARM_IPTAL_SURE,		/* 5 dk doldu -> otomatik 0 */
	KK_FCP_ARM_IPTAL_KABLO,		/* DCP sonrasi kablo cikti -> otomatik 0 */
};

static inline enum kk_fcp_arm_eylem kk_fcp_mux_arm_karar(bool armed, bool suresi_doldu,
							 bool vbus_var, bool dcp_kesin,
							 bool gadget_aktif, bool dcp_goruldu)
{
	if (!armed)
		return KK_FCP_ARM_YOK;
	if (suresi_doldu)
		return KK_FCP_ARM_IPTAL_SURE;
	if (!vbus_var)
		return dcp_goruldu ? KK_FCP_ARM_IPTAL_KABLO : KK_FCP_ARM_BEKLE;
	if (dcp_kesin && !gadget_aktif)
		return KK_FCP_ARM_TETIKLE_TUKET;
	return KK_FCP_ARM_BEKLE;
}

/* Bit maskeleri (4.9 soc_schargerV300_interface.h birebir) */
#define KK_FCP_CNTL_SNDCMD	0x01u
#define KK_FCP_CNTL_MSTR_RST	0x04u
#define KK_FCP_CNTL_ENABLE	0x08u
#define KK_FCP_CTRL_CMP_EN	0x04u
#define KK_FCP_CTRL_DET_EN	0x08u
#define KK_FCP_STATUIS_GOOD	0xC1u
#define KK_FCP_ISR1_ACK		0x40u
#define KK_FCP_ISR1_CMDCPL	0x80u
#define KK_FCP_ISR1_NACK	0x10u
#define KK_FCP_ISR1_CRCPAR	0x08u
#define KK_FCP_ISR2_PROTSTAT	0x02u
#define KK_FCP_ISR2_PARRX	0x08u
#define KK_FCP_ISR2_CRCRX	0x10u

/* FCP komut ve slave yazmac sabitleri */
#define KK_FCP_CMD_SBRWR	0x0Bu
#define KK_FCP_CMD_SBRRD	0x0Cu
#define KK_FCP_SLAVE_ID0	0x04u
#define KK_FCP_SLAVE_CAP	0x21u
#define KK_FCP_SLAVE_MAXPWR	0x22u
#define KK_FCP_SLAVE_OUTCTRL	0x2Bu
#define KK_FCP_SLAVE_VOUT	0x2Cu	/* 0.1 V adim: 50=5V, 90=9V, >90 YASAK */
#define KK_FCP_VOUT_5V		50u
#define KK_FCP_VOUT_9V		90u

/* Guvenlik sinirlari */
#define KK_FCP_PIL_ALT_MC	10000	/* 10.0 C */
#define KK_FCP_PIL_UST_MC	40000	/* 40.0 C */
#define KK_FCP_CHIP_UST_MC	55000	/* 55.0 C: sarj yongasi sicaklik esigi (G182-A.1) */
#define KK_FCP_SOC_UST_MC	60000	/* 60.0 C */
#define KK_FCP_VBAT_UST_MV	4300	/* G186-C.2: yuk altindaki anlik sert sinir (VTERM 4350 altinda) */
#define KK_FCP_R_VARSAYILAN_MOHM 170	/* G185 canli DEMAX pil+serit olcumu (~162-175 mOhm) */
#define KK_FCP_R_MIN_MOHM	50
#define KK_FCP_R_MAX_MOHM	350
#define KK_FCP_DENEME_MAX	2u	/* G186-C.1: takis basina en cok 2 FCP denemesi */
#define KK_FCP_VBUS_9V_MIN_MV	8000
#define KK_FCP_VBUS_9V_MAX_MV	9800
#define KK_FCP_VBUS_9V_OK_MIN	8500
#define KK_FCP_VBUS_9V_OK_MAX	9500
#define KK_FCP_IIN_MAX_MA	2000
#define KK_FCP_ICHG_MAX_MA	2000
#define KK_FCP_NABIZ_MAX_MS	20000u	/* 20 sn cekirdek/kullanici nabiz zaman asimi (G182-A.2) */

/*
 * G186-C.2: Dinlenmis pil gerilimi kestirimi.
 * ibat_ma: + desarj, - sarj (coul olcum isareti).
 * Sarj sirasinda ibat_ma < 0 oldugundan v_dinlenik = vbat - |ibat| * R = vbat + ibat * R / 1000.
 */
static inline int kk_fcp_dinlenik_mv(int vbat_mv, int ibat_ma, int r_mohm)
{
	int r = (r_mohm >= KK_FCP_R_MIN_MOHM && r_mohm <= KK_FCP_R_MAX_MOHM) ?
		r_mohm : KK_FCP_R_VARSAYILAN_MOHM;

	return vbat_mv + (ibat_ma * r) / 1000;
}

/*
 * G186-C.2: Akim adimindan (|dibat| >= 300 mA) canli R (mOhm) tahmini.
 * Ornek: ibat 0 -> -1391 mA (dibat=-1391), vbat 3955 -> 4180 (dvbat=+225) => R = 225000/1391 = 161 mOhm.
 */
static inline int kk_fcp_r_tahmin_guncelle(int r_mevcut, int dvbat_mv, int dibat_ma)
{
	int r_base = (r_mevcut >= KK_FCP_R_MIN_MOHM && r_mevcut <= KK_FCP_R_MAX_MOHM) ?
		     r_mevcut : KK_FCP_R_VARSAYILAN_MOHM;
	int abs_di = dibat_ma < 0 ? -dibat_ma : dibat_ma;
	int r_ornek;

	if (abs_di < 300)
		return r_base;
	r_ornek = (-dvbat_mv * 1000) / dibat_ma;
	if (r_ornek < KK_FCP_R_MIN_MOHM || r_ornek > KK_FCP_R_MAX_MOHM)
		return r_base;
	return (r_base * 3 + r_ornek) / 4;
}

/* hi6523 0x60 [6:2] IIN kod tavan degeri: kod 14 = 2000 mA */
#define KK_FCP_IIN_KOD_MAX	14u
/* hi6523 0x91 [4:0] ICHG kod tavan degeri: kod 14 = 2000 mA (kk_hi_ichg_ma: 1000+200*(14-9)=2000) */
#define KK_FCP_ICHG_KOD_MAX	14u

enum kk_fcp_durum {
	KK_FCP_KAPALI_5V = 0,
	KK_FCP_HAZIRLA_OVP_AKIM,
	KK_FCP_AKTIF_9V,
	KK_FCP_KILITLI_5V,
};

enum kk_fcp_eylem_tur {
	KK_FCP_EYLEM_YOK = 0,
	KK_FCP_EYLEM_OVP_VE_AKIM_KUR,	/* 1. adim: once OVP + buck + IIN/ICHG <= 2A */
	KK_FCP_EYLEM_9V_YUKSELT,	/* 2. adim: FCP VOUT=90 + VBUS ADC dogrula */
	KK_FCP_EYLEM_5V_SIFIRLA,	/* Aninda 5 V'a don + FCP reset */
};

struct kk_fcp_girdi {
	enum kk_fcp_durum mevcut;
	bool hizli_sarj_istek;	/* Ayarlar > Pil secimi (varsayilan false) */
	bool vbus_var;		/* PMIC VBUS=1 */
	bool dcp_kesin;		/* BC1.2 kesin DCP */
	bool fcp_algilandi;	/* FCP ping + 9V yetenek dogrulandi */
	bool ovp_akim_kuruldu;	/* 1. adim tamamlandi */
	bool oturum_kilitli;	/* hata sonrasi kablo cikana dek 5 V kilidi */
	bool pil_sic_gecerli;
	int pil_mc;
	bool chip_sic_gecerli;	/* HKADC ch5 sarj yongasi NTC (G182-A.1) */
	int chip_mc;
	int soc_mc;
	int vbat_mv;
	int ibat_ma;		/* G186-C.2: + desarj, - sarj */
	int r_mohm;		/* G186-C.2: canli R tahmini (0 -> varsayilan 170 mOhm) */
	int ust_mv;		/* G186-C.2: aktif kip ust OCV siniri (Sunucu 3929 / Mobil 4284; 0 -> atla) */
	int vbus_mv;		/* 9V aktifken ADC okumasi */
	int iin_ma;		/* 9V aktifken okunan IIN siniri (<= 2000 mA) */
	bool ust_sinir_ulasti;	/* sarj politikasi ust banda ulasti */
	bool dpm_veya_therm;
	bool buck_ok;
	bool nabiz_kayip;	/* cekirdek veya kullanici nabzi zaman asimi (G182-A.2) */
	bool iletisim_hatasi;
	bool geri_okuma_hatasi;
	bool reboot_istegi;
};

struct kk_fcp_eylem {
	enum kk_fcp_eylem_tur tur;
	bool kilitle;
	const char *neden;
};

static inline bool kk_fcp_slave_addr_izinli(u8 saddr)
{
	if (saddr == KK_FCP_SLAVE_ID0 || saddr == KK_FCP_SLAVE_CAP ||
	    saddr == KK_FCP_SLAVE_MAXPWR || saddr == KK_FCP_SLAVE_OUTCTRL ||
	    saddr == KK_FCP_SLAVE_VOUT)
		return true;
	if (saddr >= 0x30u && saddr <= 0x3Fu)
		return true;
	return false;
}

static inline int kk_fcp_mux_izin(bool mux_etkin, bool dcp_kesin,
				  bool gadget_yapilandirildi, bool otg_aktif)
{
	if (!mux_etkin)
		return -EPERM;
	if (otg_aktif)
		return -EPERM;
	if (gadget_yapilandirildi)
		return -EBUSY;
	if (!dcp_kesin)
		return -EPERM;
	return 0;
}

static inline bool kk_fcp_yaz_izinli_reg(u8 reg)
{
	switch (reg) {
	case KK_FCP_REG_CTRL:
	case KK_FCP_REG_CNTL:
	case KK_FCP_REG_CMD:
	case KK_FCP_REG_ADDR:
	case KK_FCP_REG_DATA0:
	case KK_FCP_REG_ISR1:
	case KK_FCP_REG_ISR2:
	case KK_FCP_REG_SOFT_RST:
	case KK_FCP_REG_ADC_CTRL:
	case KK_FCP_REG_ADC_START:
	case KK_FCP_REG_OVP:
	case KK_FCP_REG_VBUS_VSET:
	case KK_FCP_REG_BUCK_62:
	case KK_FCP_REG_BUCK_64:
	case KK_FCP_REG_BUCK_71:
	case KK_FCP_REG_BUCK_95:
	case KK_FCP_REG_CHG0:
	case KK_FCP_REG_IIN:
	case KK_FCP_REG_ICHG:
		return true;
	case KK_FCP_REG_APPLE_DET:
		return true;
	default:
		return false;
	}
}

static inline int kk_fcp_yaz_denetle_mux(u8 reg, u8 val, u8 son_slave_addr, bool mux_izin)
{
	switch (reg) {
	case KK_FCP_REG_CTRL:
		/* b2=fcp_cmp_en, b3=fcp_det_en */
		return (val & ~(KK_FCP_CTRL_CMP_EN | KK_FCP_CTRL_DET_EN)) ? -EPERM : 0;
	case KK_FCP_REG_CNTL:
		/* b0=sndcmd, b2=mstr_rst, b3=enable */
		return (val & ~(KK_FCP_CNTL_SNDCMD | KK_FCP_CNTL_MSTR_RST | KK_FCP_CNTL_ENABLE)) ? -EPERM : 0;
	case KK_FCP_REG_CMD:
		return (val == KK_FCP_CMD_SBRRD || val == KK_FCP_CMD_SBRWR) ? 0 : -EPERM;
	case KK_FCP_REG_ADDR:
		return kk_fcp_slave_addr_izinli(val) ? 0 : -EPERM;
	case KK_FCP_REG_DATA0:
		if (son_slave_addr == KK_FCP_SLAVE_VOUT)
			return (val == KK_FCP_VOUT_5V || val == KK_FCP_VOUT_9V) ? 0 : -EPERM;
		if (son_slave_addr == KK_FCP_SLAVE_OUTCTRL)
			return (val == 0x01u) ? 0 : -EPERM;
		return -EPERM;
	case KK_FCP_REG_ISR1:
	case KK_FCP_REG_ISR2:
		return 0;
	case KK_FCP_REG_SOFT_RST:
		return (val == 0x04u) ? 0 : -EPERM;
	case KK_FCP_REG_ADC_CTRL:
		return (val & ~0x1Fu) ? -EPERM : 0;
	case KK_FCP_REG_ADC_START:
		return (val == 0x01u) ? 0 : -EPERM;
	case KK_FCP_REG_OVP:
		/* [4:1] <= 0x02 (0x04 shifted) veya acilis degeri <= 0x04 */
		return ((val & 0x1Eu) <= 0x04u) ? 0 : -EPERM;
	case KK_FCP_REG_VBUS_VSET:
		/* [1:0]: 0=5V, 1=9V; 2=12V KESIN YASAK */
		return ((val & 0x03u) <= 1u) ? 0 : -EPERM;
	case KK_FCP_REG_BUCK_62:
	case KK_FCP_REG_BUCK_64:
	case KK_FCP_REG_BUCK_71:
	case KK_FCP_REG_BUCK_95:
	case KK_FCP_REG_CHG0:
		return 0;
	case KK_FCP_REG_IIN:
		return (((val >> 2) & 0x1Fu) <= KK_FCP_IIN_KOD_MAX) ? 0 : -EPERM;
	case KK_FCP_REG_ICHG:
		return ((val & 0x1Fu) <= KK_FCP_ICHG_KOD_MAX) ? 0 : -EPERM;
	case KK_FCP_REG_APPLE_DET:
		return mux_izin ? 0 : -EPERM;
	default:
		/* 0x92 VTERM, 0x0C IRQ0 ve liste disi tum adresler RED */
		return -EPERM;
	}
}

static inline int kk_fcp_yaz_denetle(u8 reg, u8 val, u8 son_slave_addr)
{
	return kk_fcp_yaz_denetle_mux(reg, val, son_slave_addr, false);
}

static inline int kk_fcp_vbus_adc_mv(u32 raw12)
{
	/* 4.9 hisi_scharger_v300.c:2015: raw * 2000 * 7 / 4096 */
	if (raw12 > 4095u)
		return -1;
	return (int)((raw12 * 14000u) / 4096u);
}

static inline const char *kk_fcp_durum_etiket(enum kk_fcp_durum d, bool vbus_var, bool dcp_kesin, bool fcp_algilandi)
{
	if (!vbus_var)
		return "ADAPTOR_YOK";
	if (d == KK_FCP_AKTIF_9V)
		return "9V";
	if (dcp_kesin && fcp_algilandi)
		return "FCP_9V_HAZIR";
	return "5V";
}

static inline void kk_fcp_karar(const struct kk_fcp_girdi *g, struct kk_fcp_eylem *e)
{
	bool aktif = (g->mevcut == KK_FCP_HAZIRLA_OVP_AKIM || g->mevcut == KK_FCP_AKTIF_9V);

	e->tur = KK_FCP_EYLEM_YOK;
	e->kilitle = false;
	e->neden = "5v-bekle";

	/* 1) Acil 5 V sifirlama kosullari (her zaman 1. oncelik) */
	if (g->reboot_istegi) {
		e->tur = aktif ? KK_FCP_EYLEM_5V_SIFIRLA : KK_FCP_EYLEM_YOK;
		e->kilitle = true;
		e->neden = "reboot";
		return;
	}
	if (!g->vbus_var) {
		e->tur = aktif ? KK_FCP_EYLEM_5V_SIFIRLA : KK_FCP_EYLEM_YOK;
		e->kilitle = false;	/* kablo cikinca oturum kilidi temizlenir */
		e->neden = "kablo-cikti";
		return;
	}
	if (g->nabiz_kayip) {
		e->tur = aktif ? KK_FCP_EYLEM_5V_SIFIRLA : KK_FCP_EYLEM_YOK;
		e->kilitle = true;
		e->neden = "nabiz-kesildi";
		return;
	}
	if (g->iletisim_hatasi || g->geri_okuma_hatasi) {
		e->tur = aktif ? KK_FCP_EYLEM_5V_SIFIRLA : KK_FCP_EYLEM_YOK;
		e->kilitle = true;
		e->neden = g->geri_okuma_hatasi ? "geri-okuma-hatasi" : "iletisim-hatasi";
		return;
	}
	if (!g->buck_ok || g->dpm_veya_therm) {
		e->tur = aktif ? KK_FCP_EYLEM_5V_SIFIRLA : KK_FCP_EYLEM_YOK;
		e->kilitle = true;
		e->neden = "dpm-therm-buck";
		return;
	}
	if (g->mevcut == KK_FCP_AKTIF_9V &&
	    (g->vbus_mv < KK_FCP_VBUS_9V_MIN_MV || g->vbus_mv > KK_FCP_VBUS_9V_MAX_MV)) {
		e->tur = KK_FCP_EYLEM_5V_SIFIRLA;
		e->kilitle = true;
		e->neden = "vbus-aralik-disi";
		return;
	}
	if (g->mevcut == KK_FCP_AKTIF_9V && g->iin_ma > KK_FCP_IIN_MAX_MA) {
		e->tur = KK_FCP_EYLEM_5V_SIFIRLA;
		e->kilitle = true;
		e->neden = "iin-esik-asimi";
		return;
	}
	if (!g->chip_sic_gecerli || g->chip_mc >= KK_FCP_CHIP_UST_MC) {
		e->tur = aktif ? KK_FCP_EYLEM_5V_SIFIRLA : KK_FCP_EYLEM_YOK;
		e->kilitle = false;
		e->neden = "sarj-cipi-sicak";
		return;
	}
	if (!g->pil_sic_gecerli || g->pil_mc < KK_FCP_PIL_ALT_MC ||
	    g->pil_mc > KK_FCP_PIL_UST_MC || g->soc_mc >= KK_FCP_SOC_UST_MC) {
		e->tur = aktif ? KK_FCP_EYLEM_5V_SIFIRLA : KK_FCP_EYLEM_YOK;
		e->kilitle = false;
		e->neden = "sicaklik-disi";
		return;
	}
	{
		int v_din = kk_fcp_dinlenik_mv(g->vbat_mv, g->ibat_ma, g->r_mohm);

		if (g->ust_sinir_ulasti || (g->ust_mv > 0 && v_din >= g->ust_mv) ||
		    g->vbat_mv >= KK_FCP_VBAT_UST_MV) {
			e->tur = aktif ? KK_FCP_EYLEM_5V_SIFIRLA : KK_FCP_EYLEM_YOK;
			e->kilitle = false;
			e->neden = "ust-sinir-5v";
			return;
		}
	}
	if (!g->hizli_sarj_istek || !g->dcp_kesin || !g->fcp_algilandi) {
		e->tur = aktif ? KK_FCP_EYLEM_5V_SIFIRLA : KK_FCP_EYLEM_YOK;
		e->kilitle = false;
		e->neden = "kosul-kapali";
		return;
	}
	if (g->oturum_kilitli || g->mevcut == KK_FCP_KILITLI_5V) {
		e->tur = KK_FCP_EYLEM_YOK;
		e->kilitle = true;
		e->neden = "oturum-kilitli";
		return;
	}

	/* 2) Guvenli 9 V gecis sirasi: ONCE OVP + akim sinirlari, SONRA 9 V */
	if (g->mevcut == KK_FCP_KAPALI_5V) {
		e->tur = KK_FCP_EYLEM_OVP_VE_AKIM_KUR;
		e->neden = "once-ovp-akim";
		return;
	}
	if (g->mevcut == KK_FCP_HAZIRLA_OVP_AKIM) {
		if (!g->ovp_akim_kuruldu) {
			e->tur = KK_FCP_EYLEM_OVP_VE_AKIM_KUR;
			e->neden = "ovp-akim-bekle";
		} else {
			e->tur = KK_FCP_EYLEM_9V_YUKSELT;
			e->neden = "fcp-9v-yukselt";
		}
		return;
	}
	/* AKTIF_9V: tum kosullar saglam, devam */
	e->neden = "9v-aktif";
}

#endif /* KK_FCP_KARAR_H */
