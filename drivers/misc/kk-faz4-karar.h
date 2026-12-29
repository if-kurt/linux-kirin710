/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G156-C (Faz 4, 5 V adaptor tanima): SAF KARAR, BEYAZ LISTE ve BC1.2 SIRA mantigi.
 * Donanim erisimi yoktur; okuma/yazma/uyku cagiranin verdigi geri cagirmalarla yapilir.
 * Ayni dosya hem cekirdekte hem kullanici alani birim/mutasyon testinde derlenir.
 *
 * Onayli kurallar (G156-C):
 *  1. BC1.2 yazmalari (B1-B3): otg_bc 0xff200000 +0x24 (b0), +0x28 (b9|b10), +0x2C (b1-b4);
 *     salt okuma +0x44 (b2, b4). Her yazma geri okumali; cikista/hatada BC_CTRL3=0 temiz donus.
 *  2. hi6523 0x60 [6:2] (I1): RMW maske 0x7c (b7 ve [1:0] korunur).
 *     - SDP, CDP, UNKNOWN, YOK, belirsiz, OTG, cakisma -> 470 mA (kod 2; 0x60 yazmasi YOK!).
 *     - Yalniz kesin DCP (5 V adaptor) -> kademeli 470 (2) -> 1000 (4) -> 1500 (9) -> 2000 (14) mA;
 *       her kademede >= 2 sn DPM=0 ve buck_ok=1 onayi. En cok 2000 mA (4.9 DCP tavan degeri).
 *  3. Anlik VBUS cokme korumasi (<= 1 sn): STATUS0 b2 (DPM=1) veya b7 (buck_ok=0) veya PMIC VBUS=0
 *     ilk goruldugu tikte derhal 470 mA (kod 2) ve oturum boyu yukseltme kilidi.
 *  4. Cikar-tak (4.9 esdegeri): 2 ardisik VBUS=0 -> oturum sifirla (tip=YOK, vbus_kesildi=1);
 *     yeni VBUS=1 aninda (yalniz vbus_kesildi==1 iken ve OTG kapaliyken) tek kez BC1.2 tetiklenir.
 *     Bagli bir USB oturumunda BC yazmaclarina dokunulmaz.
 *  5. Yalniz 5 V: FCP/SCP veya yuksek gerilim pazarligi yoktur; ICHG/VTERM/sicaklik sigortasi degismez.
 */
#ifndef KK_FAZ4_KARAR_H
#define KK_FAZ4_KARAR_H

#include "kk-hi6523.h"

/* ---------------- sarj tipleri ---------------- */
#define KK_F4_YOK		0
#define KK_F4_SDP		1
#define KK_F4_CDP		2
#define KK_F4_DCP		3
#define KK_F4_UNKNOWN		4

static inline const char *kk_f4_tip_ad(int t)
{
	switch (t) {
	case KK_F4_SDP: return "SDP";
	case KK_F4_CDP: return "CDP";
	case KK_F4_DCP: return "DCP";
	case KK_F4_UNKNOWN: return "UNKNOWN";
	default: return "YOK";
	}
}

/* ---------------- hi6523 0x60 [6:2] IIN kodlari ---------------- */
#define KK_F4_KOD_470		2
#define KK_F4_KOD_1000		4
#define KK_F4_KOD_1500		9
#define KK_F4_KOD_2000		14
#define KK_F4_IIN_MASKE		0x7c
#define KK_F4_IIN_KAYMA		2
#define KK_F4_NONE		(-1)

#define KK_F4_KADEME_BEKLE_SN	2	/* kademeli yukseltme arasi temiz izleme (sn) */
#define KK_F4_HATA_KILIT	3	/* 3 ardisik yazma hatasinda kalici 470 kilidi */
#define KK_F4_BUCK_BEKLE_MAX	8	/* G183-D: ilk takista buck_ok=0 bekleme (8 x 250 ms = 2 sn) */
#define KK_F4_BUCK_TIK_MS	250	/* G183-D: gecici buck_ok=0 yeniden okuma araligi (ms) */

/* STATUS0 (0x06) bitleri */
#define KK_F4_S0_DPM		0x04
#define KK_F4_S0_BUCK_OK	0x80

struct kk_f4_ayar {
	int dcp_tavan_ma;	/* 1500 veya 2000 (en cok 2000 mA = 4.9 DCP) */
};

static inline int kk_f4_kod_ma(int kod)
{
	return kk_hi_iin_ma((unsigned char)((kod & 0x1f) << KK_F4_IIN_KAYMA));
}

/* Politika duzeyi kod beyaz listesi: yalniz {2, 4, 9, 14} ve <= dcp_tavan_ma (en cok 2000) */
static inline int kk_f4_kod_izinli(int kod, const struct kk_f4_ayar *a)
{
	int tavan = a ? a->dcp_tavan_ma : 1500;

	if (tavan > 2000)
		tavan = 2000;
	if (tavan < 470)
		tavan = 470;
	switch (kod) {
	case KK_F4_KOD_470: return 1;
	case KK_F4_KOD_1000: return tavan >= 1000;
	case KK_F4_KOD_1500: return tavan >= 1500;
	case KK_F4_KOD_2000: return tavan >= 2000;
	default: return 0;
	}
}

/* Arka uc duzeyi ikinci beyaz liste: 0x60 [6:2] yalniz {2, 4, 9, 14} */
static inline int kk_f4_deger_izinli(unsigned int v)
{
	switch ((v & KK_F4_IIN_MASKE) >> KK_F4_IIN_KAYMA) {
	case KK_F4_KOD_470:
	case KK_F4_KOD_1000:
	case KK_F4_KOD_1500:
	case KK_F4_KOD_2000:
		return 1;
	default:
		return 0;
	}
}

static inline unsigned char kk_f4_yaz_deger(unsigned char eski, int kod)
{
	return (unsigned char)((eski & ~KK_F4_IIN_MASKE) | ((kod << KK_F4_IIN_KAYMA) & KK_F4_IIN_MASKE));
}

/* Bir sonraki kademe kodu: 470 -> 1000 -> 1500 -> 2000 (tavana kadar) */
static inline int kk_f4_sonraki_kod(int mevcut_ma, const struct kk_f4_ayar *a)
{
	if (mevcut_ma < 1000 && kk_f4_kod_izinli(KK_F4_KOD_1000, a))
		return KK_F4_KOD_1000;
	if (mevcut_ma < 1500 && kk_f4_kod_izinli(KK_F4_KOD_1500, a))
		return KK_F4_KOD_1500;
	if (mevcut_ma < 2000 && kk_f4_kod_izinli(KK_F4_KOD_2000, a))
		return KK_F4_KOD_2000;
	return KK_F4_NONE;
}

/* ---------------- IIN durum makinesi (1 sn tik) ---------------- */
struct kk_f4_durum {
	int vbus;		/* oturum acik (VBUS var) */
	int vbus_kesildi;	/* en az 2 ardisik VBUS=0 goruldu -> yeni VBUS=1'de BC tetiklenebilir */
	int sifir_say;		/* ardisik VBUS=0 okuma sayaci */
	int bc_tip;		/* bu oturumun BC1.2 sonucu */
	int vbus_dustu;		/* oturumda tek tiklik VBUS dusmesi: oturum boyu 470 */
	int dpm_kilit;		/* oturumda DPM=1 veya buck_ok=0 goruldu: oturum boyu 470 */
	int kademe_sn;		/* son kademede temiz gecen saniye */
	int hata_say;		/* ardisik yazma/geri okuma hatasi */
	int yukselt_yasak;	/* yazma hatasi sonrasi oturum boyu yukseltme yasak */
	int kilit;		/* kalici 470 kilidi (3 ardisik hata) */
	int buck_oturdu;	/* G183-D: bu oturumda en az bir kez buck_ok=1 goruldu */
	int buck_bekle_say;	/* G183-D: ilk takista gecici buck_ok=0 okuma sayaci */
};

struct kk_f4_girdi {
	int pmic_vbus;		/* PMIC 0x06 b1: 1/0, okunamadi -1 */
	int status0;		/* hi6523 0x06: 0..255, okunamadi -1 */
	int otg2;		/* hi6523 0x8E: 0..255, okunamadi -1 */
	int bc_yeni;		/* glue'dan gelen taze BC1.2 sonucu; yok -1 */
	int sarj;		/* politika SARJ penceresinde (yukseltme ertelenir) */
	int otg_aktif;		/* OTG host/boost aktif (BC ve yukseltme yasak) */
	int mevcut_ma;		/* 0x60 simdiki mA; okunamadi -1 */
};

#define KK_F4_OLAY_YOK		0
#define KK_F4_OLAY_TAKMA	1
#define KK_F4_OLAY_CIKARMA	2
#define KK_F4_OLAY_DPM		3
#define KK_F4_OLAY_KILIT	4
#define KK_F4_OLAY_BC_ISTEK	5

struct kk_f4_cikti {
	int hedef_kod;		/* istenen IIN kodu */
	int tavan_ma;		/* sarj parametre kapisi IIN tavani (mA) */
	int yaz_kod;		/* bu tikte 0x60'a yazilacak kod; yazma yok = KK_F4_NONE */
	int bc_tetikle;		/* 1 = yeni VBUS takildi (vbus_kesildi sonrasi), BC1.2 kosulabilir */
	int hizli_tik_ms;	/* G183-D: >0 ise bir sonraki tik bu ms sonra (250 ms buck_ok=0) */
	int olay;
	const char *neden;
};

static inline void kk_f4_oturum_sifirla(struct kk_f4_durum *d)
{
	d->vbus = 0;
	d->bc_tip = KK_F4_YOK;
	d->vbus_dustu = 0;
	d->dpm_kilit = 0;
	d->kademe_sn = 0;
	d->yukselt_yasak = 0;
	d->buck_oturdu = 0;
	d->buck_bekle_say = 0;
}

static inline void kk_f4_tik(struct kk_f4_durum *d, const struct kk_f4_ayar *a,
			     const struct kk_f4_girdi *g, struct kk_f4_cikti *c)
{
	int kod = KK_F4_KOD_470;
	int s0 = g->status0;
	int mevcut = g->mevcut_ma;
	int hedef_ma;

	c->olay = KK_F4_OLAY_YOK;
	c->neden = "varsayilan 470";
	c->yaz_kod = KK_F4_NONE;
	c->bc_tetikle = 0;
	c->hizli_tik_ms = 0;

	if (g->otg_aktif) {
		c->neden = "otg aktif (470)";
		goto son;
	}
	if (d->kilit) {
		c->neden = "kilit (3 ardisik yazma hatasi)";
		goto son;
	}
	if (g->pmic_vbus < 0) {
		c->neden = "pmic vbus okunamadi";
		goto son;
	}
	if (g->pmic_vbus == 0) {
		d->sifir_say++;
		d->vbus_dustu = 1;
		d->kademe_sn = 0;
		c->neden = "vbus yok";
		if (d->sifir_say >= 2) {
			d->vbus_kesildi = 1;
			if (d->vbus) {
				kk_f4_oturum_sifirla(d);
				c->olay = KK_F4_OLAY_CIKARMA;
				c->neden = "cikarma (2 ardisik vbus=0)";
			}
		}
		goto son;
	}

	/* PMIC VBUS == 1 */
	if (d->sifir_say)
		d->sifir_say = 0;

	if (!d->vbus) {
		kk_f4_oturum_sifirla(d);
		d->vbus = 1;
		if (g->bc_yeni >= 0) {
			d->bc_tip = g->bc_yeni;
			d->vbus_kesildi = 0;
			c->olay = KK_F4_OLAY_TAKMA;
		} else if (d->vbus_kesildi) {
			/* Cikar-tak: yeni fiziksel takma -> cagiran BC1.2 kosturabilir */
			d->vbus_kesildi = 0;
			c->bc_tetikle = 1;
			c->olay = KK_F4_OLAY_BC_ISTEK;
			c->neden = "yeni vbus: bc1.2 bekleniyor";
			goto son;
		} else {
			c->olay = KK_F4_OLAY_TAKMA;
		}
	} else if (g->bc_yeni >= 0 && d->bc_tip == KK_F4_YOK) {
		d->bc_tip = g->bc_yeni;
	}

	/*
	 * G183-D: Ilk takista gecici buck_ok=0 (<= 2 sn, 8 x 250 ms) sirasinda IIN karari
	 * verilmez ve dpm_kilit konmaz; buck_ok=1 olunca normal rampa baslar.
	 * Oturumda buck_ok bir kez 1 olduktan sonra dusus veya > 2 sn buck_ok=0 -> aninda 470 kilit.
	 */
	if (s0 < 0 || !(s0 & KK_F4_S0_BUCK_OK)) {
		if (s0 >= 0 && !d->buck_oturdu && d->buck_bekle_say < KK_F4_BUCK_BEKLE_MAX) {
			d->buck_bekle_say++;
			d->kademe_sn = 0;
			c->hizli_tik_ms = KK_F4_BUCK_TIK_MS;
			c->neden = "ilk takis buck_ok=0 bekleniyor";
			goto son;
		}
		if (d->bc_tip == KK_F4_DCP && !d->dpm_kilit) {
			d->dpm_kilit = 1;
			c->olay = KK_F4_OLAY_DPM;
		}
		c->neden = "buck_ok=0 veya okunamadi (470)";
		goto son;
	}
	d->buck_oturdu = 1;
	d->buck_bekle_say = 0;
	if (s0 & KK_F4_S0_DPM) {
		if (!d->dpm_kilit) {
			d->dpm_kilit = 1;
			c->olay = KK_F4_OLAY_DPM;
		}
		d->kademe_sn = 0;
		c->neden = "dpm=1 vbus cokmesi (470 kilit)";
		goto son;
	}
	if (g->otg2 < 0 || ((g->otg2 >> 1) & 0xf) < 4) {
		c->neden = "vindpm < 4 veya okunamadi (470)";
		goto son;
	}
	if (d->vbus_dustu) {
		c->neden = "vbus dustu (oturum boyu 470)";
		goto son;
	}
	if (d->dpm_kilit) {
		c->neden = "dpm kilidi (oturum boyu 470)";
		goto son;
	}
	if (d->yukselt_yasak) {
		c->neden = "yazma hatasi sonrasi yukseltme yasak";
		goto son;
	}

	/* Tip karari: SDP / CDP / UNKNOWN / YOK -> 470 mA (0x60 yazmasi YOK!) */
	if (d->bc_tip != KK_F4_DCP) {
		switch (d->bc_tip) {
		case KK_F4_SDP: c->neden = "SDP 470 (yazma yok)"; break;
		case KK_F4_CDP: c->neden = "CDP 470 (PC siniri, yazma yok)"; break;
		case KK_F4_UNKNOWN: c->neden = "UNKNOWN 470 (yazma yok)"; break;
		default: c->neden = "BC yok 470"; break;
		}
		goto son;
	}

	/* Yalniz kesin DCP (5 V duvar adaptoru): kademeli 470 -> 1000 -> 1500 -> 2000 mA */
	{
		int tavan = (a && a->dcp_tavan_ma >= 470) ? a->dcp_tavan_ma : 1500;
		int cur = (mevcut >= 470) ? mevcut : 470;
		int sonraki;

		if (tavan > 2000)
			tavan = 2000;
		sonraki = kk_f4_sonraki_kod(cur, a);
		if (sonraki != KK_F4_NONE) {
			d->kademe_sn++;
			if (d->kademe_sn >= KK_F4_KADEME_BEKLE_SN) {
				kod = sonraki;
				d->kademe_sn = 0;
				c->neden = (kod == KK_F4_KOD_1000) ? "DCP kademe 1000" :
					   (kod == KK_F4_KOD_1500) ? "DCP kademe 1500" :
					   "DCP kademe 2000";
			} else {
				/* Henuz mevcut kademede bekle */
				kod = (cur >= 2000) ? KK_F4_KOD_2000 :
				      (cur >= 1500) ? KK_F4_KOD_1500 :
				      (cur >= 1000) ? KK_F4_KOD_1000 : KK_F4_KOD_470;
				c->neden = "DCP kademe dogrulama beklemesi";
			}
		} else {
			/* Tavana ulasildi */
			kod = (tavan >= 2000 && cur >= 2000) ? KK_F4_KOD_2000 :
			      (tavan >= 1500 && cur >= 1500) ? KK_F4_KOD_1500 :
			      (tavan >= 1000 && cur >= 1000) ? KK_F4_KOD_1000 : KK_F4_KOD_470;
			c->neden = "DCP tavan kararli";
		}
	}

son:
	if (!kk_f4_kod_izinli(kod, a))
		kod = KK_F4_KOD_470;
	if (g->pmic_vbus <= 0 || g->otg_aktif)
		kod = KK_F4_KOD_470;
	c->hedef_kod = kod;
	hedef_ma = kk_f4_kod_ma(kod);
	/* Sarj parametre kapisi tavani: yukseltme/mevcut arasinda en fazla DCP tavanina kadar */
	c->tavan_ma = (mevcut > hedef_ma && d->bc_tip == KK_F4_DCP && !d->dpm_kilit && !d->vbus_dustu) ?
		      mevcut : hedef_ma;
	if (c->tavan_ma > 2000)
		c->tavan_ma = 2000;
	if (mevcut < 0)
		return;
	if (hedef_ma <= 470 && mevcut <= 470)
		return;		/* 470 -> 470: 0x60 yazmasi KESINLIKLE YOK */
	if (hedef_ma < mevcut) {
		c->yaz_kod = kod;	/* dusurme her zaman (SARJ sirasinda bile aninda) */
	} else if (hedef_ma > mevcut) {
		if (g->sarj)
			c->neden = "sarj penceresinde yukseltme ertelendi";
		else
			c->yaz_kod = kod;
	}
}

static inline void kk_f4_yazma_sonuc(struct kk_f4_durum *d, int ok)
{
	if (ok) {
		d->hata_say = 0;
		return;
	}
	d->hata_say++;
	d->yukselt_yasak = 1;
	if (d->hata_say >= KK_F4_HATA_KILIT)
		d->kilit = 1;
}

/* ---------------- BC1.2 (4.9 hisi_usb2_bc.c detect_charger_type) ---------------- */
#define KK_F4_BC_CTRL3		0x24
#define KK_F4_BC_CTRL4		0x28
#define KK_F4_BC_CTRL5		0x2c
#define KK_F4_BC_STS2		0x44
#define KK_F4_BC3_MODE		(1u << 0)
#define KK_F4_BC4_DMPD		(1u << 9)	/* bc_dmpulldown */
#define KK_F4_BC4_SUSPENDM	(1u << 10)	/* bc_suspendm */
#define KK_F4_BC5_CHRG_SEL	(1u << 1)
#define KK_F4_BC5_SRC_EN	(1u << 2)	/* bc_vdat_src_en */
#define KK_F4_BC5_DET_EN	(1u << 3)	/* bc_vdat_det_en */
#define KK_F4_BC5_DCD_EN	(1u << 4)
#define KK_F4_BC5_MASKE		(KK_F4_BC5_CHRG_SEL | KK_F4_BC5_SRC_EN | KK_F4_BC5_DET_EN | KK_F4_BC5_DCD_EN)
#define KK_F4_BC4_MASKE		(KK_F4_BC4_DMPD | KK_F4_BC4_SUSPENDM)
#define KK_F4_STS2_FS_VPLUS	(1u << 2)
#define KK_F4_STS2_CHG_DET	(1u << 4)
#define KK_F4_DCD_ZAMAN_MS	900
#define KK_F4_DCD_ART		10

static inline int kk_f4_bc_yazma_izinli(unsigned int off, unsigned int maske)
{
	if (!maske)
		return 0;
	switch (off) {
	case KK_F4_BC_CTRL3: return !(maske & ~KK_F4_BC3_MODE);
	case KK_F4_BC_CTRL4: return !(maske & ~KK_F4_BC4_MASKE);
	case KK_F4_BC_CTRL5: return !(maske & ~KK_F4_BC5_MASKE);
	default: return 0;
	}
}

static inline int kk_f4_bc_okuma_izinli(unsigned int off)
{
	return off == KK_F4_BC_CTRL3 || off == KK_F4_BC_CTRL4 ||
	       off == KK_F4_BC_CTRL5 || off == KK_F4_BC_STS2;
}

struct kk_f4_bc_io {
	void *ctx;
	unsigned int (*rd)(void *ctx, unsigned int off);
	void (*wr)(void *ctx, unsigned int off, unsigned int val);
	void (*ms)(void *ctx, unsigned int ms);
	unsigned int (*now_ms)(void *ctx);
	int dcp_kapat;		/* 1 = DCP'de de BC_CTRL3=0 temiz donus (varsayilan 1) */
};

#define KK_F4_BC_IZ_N	40
struct kk_f4_bc_ozet {
	int tip;
	int hata;
	int yazma, red;
	unsigned int sure_ms;
	unsigned int iz_off[KK_F4_BC_IZ_N], iz_val[KK_F4_BC_IZ_N];
	unsigned int iz_n;
	unsigned int son[3];	/* bitiste CTRL3, CTRL4, CTRL5 */
};

static inline int kk_f4_bc_yaz(const struct kk_f4_bc_io *io, struct kk_f4_bc_ozet *z,
			       unsigned int off, unsigned int maske, unsigned int val)
{
	unsigned int eski, yeni, geri;

	if (!kk_f4_bc_yazma_izinli(off, maske)) {
		z->red++;
		z->hata = 1;
		return -1;
	}
	eski = io->rd(io->ctx, off);
	yeni = (eski & ~maske) | (val & maske);
	if (yeni != eski) {
		io->wr(io->ctx, off, yeni);
		if (z->iz_n < KK_F4_BC_IZ_N) {
			z->iz_off[z->iz_n] = off;
			z->iz_val[z->iz_n] = yeni;
			z->iz_n++;
		}
		z->yazma++;
	}
	geri = io->rd(io->ctx, off);
	if ((geri & maske) != (val & maske)) {
		z->hata = 1;
		return -1;
	}
	return 0;
}

static inline void kk_f4_bc_temizle(const struct kk_f4_bc_io *io, struct kk_f4_bc_ozet *z)
{
	kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL5, KK_F4_BC5_MASKE, 0);
	kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL4, KK_F4_BC4_MASKE, KK_F4_BC4_SUSPENDM);
	kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL3, KK_F4_BC3_MODE, 0);
}

static inline int kk_f4_bc_kos(const struct kk_f4_bc_io *io, struct kk_f4_bc_ozet *z)
{
	unsigned int t0, i = 0;
	int tip = KK_F4_YOK;

	z->tip = KK_F4_YOK;
	z->hata = z->yazma = z->red = 0;
	z->iz_n = 0;
	t0 = io->now_ms(io->ctx);

	/* (1) BC modunu ac */
	if (kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL3, KK_F4_BC3_MODE, KK_F4_BC3_MODE))
		goto iptal;
	/* (2) suspendm=0, dmpulldown=1 */
	if (kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL4, KK_F4_BC4_MASKE, KK_F4_BC4_DMPD))
		goto iptal;
	/* (3) DCD ac */
	if (kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL5, KK_F4_BC5_DCD_EN, KK_F4_BC5_DCD_EN))
		goto iptal;
	/* (4) DCD: 50 ms bekle, 10 ardisik fs_vplus==0 (900 ms zaman asimi -> UNKNOWN) */
	{
		unsigned int bas = io->now_ms(io->ctx);

		io->ms(io->ctx, 50);
		while (i < KK_F4_DCD_ART) {
			if (!(io->rd(io->ctx, KK_F4_BC_STS2) & KK_F4_STS2_FS_VPLUS))
				i++;
			else if (i)
				i = 0;
			io->ms(io->ctx, 1);
			if (io->now_ms(io->ctx) - bas > KK_F4_DCD_ZAMAN_MS) {
				tip = KK_F4_UNKNOWN;
				break;
			}
		}
	}
	/* (5) DCD kapat */
	if (kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL5, KK_F4_BC5_DCD_EN, 0))
		goto iptal;
	/* (6) Primary detection: chrg_sel=0, src=1, det=1; 40 ms; chg_det==0 -> SDP */
	if (tip == KK_F4_YOK) {
		if (kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL5,
				 KK_F4_BC5_CHRG_SEL | KK_F4_BC5_SRC_EN | KK_F4_BC5_DET_EN,
				 KK_F4_BC5_SRC_EN | KK_F4_BC5_DET_EN))
			goto iptal;
		io->ms(io->ctx, 40);
		if (!(io->rd(io->ctx, KK_F4_BC_STS2) & KK_F4_STS2_CHG_DET))
			tip = KK_F4_SDP;
		if (kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL5, KK_F4_BC5_SRC_EN | KK_F4_BC5_DET_EN, 0))
			goto iptal;
	}
	/* (7) Secondary detection: chrg_sel=1, src=1, det=1; 40 ms; chg_det==0 -> CDP, ==1 -> DCP */
	if (tip == KK_F4_YOK) {
		if (kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL5,
				 KK_F4_BC5_CHRG_SEL | KK_F4_BC5_SRC_EN | KK_F4_BC5_DET_EN,
				 KK_F4_BC5_CHRG_SEL | KK_F4_BC5_SRC_EN | KK_F4_BC5_DET_EN))
			goto iptal;
		io->ms(io->ctx, 40);
		tip = (io->rd(io->ctx, KK_F4_BC_STS2) & KK_F4_STS2_CHG_DET) ? KK_F4_DCP : KK_F4_CDP;
		if (kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL5,
				 KK_F4_BC5_CHRG_SEL | KK_F4_BC5_SRC_EN | KK_F4_BC5_DET_EN, 0))
			goto iptal;
	}
	/* (8) Normal moda donus: varsayilan (dcp_kapat=1) her tipte temiz BC_CTRL3=0 */
	if (tip == KK_F4_DCP && !io->dcp_kapat) {
		if (kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL5,
				 KK_F4_BC5_CHRG_SEL | KK_F4_BC5_SRC_EN | KK_F4_BC5_DET_EN,
				 KK_F4_BC5_SRC_EN | KK_F4_BC5_DET_EN))
			goto iptal;
	} else {
		if (kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL4, KK_F4_BC4_MASKE, KK_F4_BC4_SUSPENDM))
			goto iptal;
		io->ms(io->ctx, 10);
		if (kk_f4_bc_yaz(io, z, KK_F4_BC_CTRL3, KK_F4_BC3_MODE, 0))
			goto iptal;
	}
	z->tip = tip;
	goto bitti;
iptal:
	kk_f4_bc_temizle(io, z);
	tip = KK_F4_UNKNOWN;
	z->tip = tip;
bitti:
	z->sure_ms = io->now_ms(io->ctx) - t0;
	z->son[0] = io->rd(io->ctx, KK_F4_BC_CTRL3);
	z->son[1] = io->rd(io->ctx, KK_F4_BC_CTRL4);
	z->son[2] = io->rd(io->ctx, KK_F4_BC_CTRL5);
	return tip;
}

#endif /* KK_FAZ4_KARAR_H */
