/* SPDX-License-Identifier: GPL-2.0 */
/*
 * kk-bt-karar.h (G153-B): Hi1102 BFGX UART4 (0xfdf01000, /dev/ttyAMA4) kapisi
 * karar mantigi ve derlenmis W1-W5 beyaz listesi.
 *
 * Kaynak: 4.9 canli DT (work/g17/dt/canli.dts:5969-5986, 10400-10459) +
 *         onayli tablo (work/g152/bt/BT-ONAY-TABLOSU.md W1-W6).
 *
 * Guvenlik garantileri:
 *  - Acilista SIFIR yazma; yalniz CRG (+0x28, +0x2c, +0x80, +0xf4),
 *    IOMG (0xe896c074..+0x0c) ve IOCG (0xe896c87c..+0x0c) okunur.
 *  - 0xfdf01000 (UART4) yazmaclarina W2+W3 geri okuma dogrulamasi
 *    (PERCLKEN2 b14==1 && PERSTAT2 b14==1 && PERRSTSTAT2 b14==0) gecmeden
 *    OKUMA BILE YOKTUR (SError / Kural 29 korumasi).
 *  - Hi1102 ortak guc pini (gpio3.6), PMIC 0x3E ve gpio28 (W7) bu surucude YOKTUR.
 *  - Her yazma "yalniz ...sa" kapisiyla yapilir, geri okunur, hata olursa ters
 *    sirada geri alinir.
 */
#ifndef KK_BT_KARAR_H
#define KK_BT_KARAR_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/kernel.h>
typedef u32 kk_bt_u32;
typedef u64 kk_bt_u64;
#else
#include <stdint.h>
#include <stdio.h>
typedef uint32_t kk_bt_u32;
typedef uint64_t kk_bt_u64;
#endif

#define KK_BT_CRG_TABAN		0xfff35000ULL
#define KK_BT_PMX_TABAN		0xe896c074ULL	/* gpio041..044 IOMG +0x74..+0x80 */
#define KK_BT_CFG_TABAN		0xe896c87cULL	/* gpio041..044 IOCG +0x7c..+0x88 */
#define KK_BT_UART_TABAN	0xfdf01000ULL	/* PL011 UART4 */

#define KK_BT_CRG_BOY		0x0f8u		/* +0x0f4 dahil */
#define KK_BT_PIN_BOY		0x010u		/* 4 x 4 B */

/* PERI CRG 0xfff35000 ofsetleri (hepsi daha once guvenle okunmus tekil ofsetler) */
#define KK_BT_PEREN2		0x020u
#define KK_BT_PERDIS2		0x024u
#define KK_BT_PERCLKEN2		0x028u
#define KK_BT_PERSTAT2		0x02cu
#define KK_BT_PERRSTEN2		0x078u
#define KK_BT_PERRSTDIS2	0x07cu
#define KK_BT_PERRSTSTAT2	0x080u
#define KK_BT_CLKMUX_UARTH	0x0acu
#define KK_BT_CLKDIV_UARTH	0x0b0u
#define KK_BT_CLKGT_UARTH	0x0f4u

#define KK_BT_UART4_BIT		0x00004000u	/* BIT(14): clk_uart4 / pclk_uart4 / rst */
#define KK_BT_CLKGT_BIT		0x00000800u	/* BIT(11): clkgt_uarth */
#define KK_BT_CLKGT_AC		0x08000800u	/* hiword mask b27 | val b11 = 1 */
#define KK_BT_CLKGT_KAPA	0x08000000u	/* hiword mask b27 | val b11 = 0 */

#define KK_BT_CLKDIV_MASKE	0x0000f000u	/* [15:12]: clkdiv_uarth (div = val + 1) */
#define KK_BT_CLKDIV_SHIFT	12u
#define KK_BT_CLKDIV_HEDEF	2u		/* /3: 327.6 MHz / 3 = 109.2 MHz */
#define KK_BT_CLKDIV_HIWORD	0xf0000000u	/* hiword mask [31:28] */
#define KK_BT_CLKDIV_YAZ(d)	(KK_BT_CLKDIV_HIWORD | (((d) & 0xfu) << KK_BT_CLKDIV_SHIFT))

#define KK_BT_CLKMUX_BIT	0x00000010u	/* BIT(4): 0=19.2 MHz, 1=clkdiv_uarth (109.2 MHz) */
#define KK_BT_CLKMUX_AC		0x00100010u	/* hiword mask b20 | val b4 = 1 */
#define KK_BT_CLKMUX_KAPA	0x00100000u	/* hiword mask b20 | val b4 = 0 */

#define KK_BT_PMX_GPIO		0u
#define KK_BT_PMX_UART4		1u
#define KK_BT_CFG_TX_CTS_RTS	0x10u		/* gpio041, 042, 044: drive 0x10, pull yok */
#define KK_BT_CFG_RX		0x11u		/* gpio043 (+0x84, idx 2): drive 0x10 + pullup */
#define KK_BT_CFG_MASKE		0x7fu		/* gecerli IOCG alt bitleri */

enum { KK_BT_B_CRG = 0, KK_BT_B_PMX = 1, KK_BT_B_CFG = 2 };

/* Hangi adimlari biz degistirdik (geri alma icin) */
#define KK_BT_ACTI_W1		(1u << 0)
#define KK_BT_ACTI_W2		(1u << 1)
#define KK_BT_ACTI_W3		(1u << 2)
#define KK_BT_ACTI_W1B		(1u << 12)
#define KK_BT_ACTI_W1C		(1u << 13)
#define KK_BT_ACTI_W4_SHIFT	4
#define KK_BT_ACTI_W5_SHIFT	8

struct kk_bt_oku {
	kk_bt_u32 clken2;
	kk_bt_u32 stat2;
	kk_bt_u32 rst2;
	kk_bt_u32 clkmux;
	kk_bt_u32 clkdiv;
	kk_bt_u32 clkgt;
	kk_bt_u32 pmx[4];
	kk_bt_u32 cfg[4];
};

struct kk_bt_kayit {
	kk_bt_u32 biz_actik;
	kk_bt_u32 ilk_div;
	int ilk_div_gecerli;
	kk_bt_u32 ilk_cfg[4];
	int ilk_cfg_gecerli[4];
};

static inline kk_bt_u32 kk_bt_cfg_hedef(int i)
{
	return (i == 2) ? KK_BT_CFG_RX : KK_BT_CFG_TX_CTS_RTS;
}

static inline int kk_bt_taban_ok(kk_bt_u64 crg, kk_bt_u64 crg_boy,
				 kk_bt_u64 pmx, kk_bt_u64 pmx_boy,
				 kk_bt_u64 cfg, kk_bt_u64 cfg_boy,
				 kk_bt_u64 uart)
{
	if (crg_boy < KK_BT_CRG_BOY || pmx_boy < KK_BT_PIN_BOY || cfg_boy < KK_BT_PIN_BOY)
		return 0;
	return crg == KK_BT_CRG_TABAN && pmx == KK_BT_PMX_TABAN &&
	       cfg == KK_BT_CFG_TABAN && uart == KK_BT_UART_TABAN;
}

/* UART4 (0xfdf01000) yazmaclarina erisim kapisi: W2+W3 dogrulanmadan OKUMA BILE YOK */
static inline int kk_bt_uart_okunur(kk_bt_u32 clken2, kk_bt_u32 stat2, kk_bt_u32 rst2)
{
	return (clken2 & KK_BT_UART4_BIT) &&
	       (stat2 & KK_BT_UART4_BIT) &&
	       !(rst2 & KK_BT_UART4_BIT);
}

/* On denetim: pmx beklenmedik bir islevdeyse (0 veya 1 disi) HICBIR YAZMA YAPILMAZ */
static inline int kk_bt_on_denetim(const struct kk_bt_oku *o)
{
	int i;

	for (i = 0; i < 4; i++) {
		if (o->pmx[i] != KK_BT_PMX_GPIO && o->pmx[i] != KK_BT_PMX_UART4)
			return -1;
	}
	return 0;
}

/*
 * DERLENMIS W1b/W1c/W1-W5 BEYAZ LISTESI:
 *  - CRG: +0xb0 <- 0xf0002000 (hedef /3) VEYA kayitli ilk [15:12] (geri alma);
 *         +0xac <- 0x00100010 | 0x00100000;
 *         +0xf4 <- 0x08000800 | 0x08000000; +0x20/+0x24/+0x78/+0x7c <- BIT(14)
 *  - PMX: +0/4/8/12 <- 0 | 1
 *  - CFG: +0/4/8/12 <- hedef (0x10 / 0x11) VEYA kayitli ilk deger (geri alma)
 */
static inline int kk_bt_yazma_izinli(int blok, kk_bt_u32 off, kk_bt_u32 val,
				     const struct kk_bt_kayit *kay)
{
	int idx;

	if (blok == KK_BT_B_CRG) {
		if (off == KK_BT_CLKDIV_UARTH) {
			if (val == KK_BT_CLKDIV_YAZ(KK_BT_CLKDIV_HEDEF))
				return 1;
			if (kay && kay->ilk_div_gecerli &&
			    val == KK_BT_CLKDIV_YAZ(kay->ilk_div))
				return 1;
			return 0;
		}
		if (off == KK_BT_CLKMUX_UARTH)
			return val == KK_BT_CLKMUX_AC || val == KK_BT_CLKMUX_KAPA;
		if (off == KK_BT_CLKGT_UARTH)
			return val == KK_BT_CLKGT_AC || val == KK_BT_CLKGT_KAPA;
		if (off == KK_BT_PEREN2 || off == KK_BT_PERDIS2 ||
		    off == KK_BT_PERRSTEN2 || off == KK_BT_PERRSTDIS2)
			return val == KK_BT_UART4_BIT;
		return 0;
	}
	if ((off & 3u) != 0 || off >= KK_BT_PIN_BOY)
		return 0;
	idx = (int)(off >> 2);
	if (blok == KK_BT_B_PMX)
		return val == KK_BT_PMX_UART4 || val == KK_BT_PMX_GPIO;
	if (blok == KK_BT_B_CFG) {
		if (val == kk_bt_cfg_hedef(idx))
			return 1;
		if (kay && kay->ilk_cfg_gecerli[idx] && val == kay->ilk_cfg[idx] &&
		    (val & ~KK_BT_CFG_MASKE) == 0u)
			return 1;
		return 0;
	}
	return 0;
}

struct kk_bt_io {
	void *ctx;
	kk_bt_u32 (*rd)(void *ctx, int blok, kk_bt_u32 off);
	void (*wr)(void *ctx, int blok, kk_bt_u32 off, kk_bt_u32 val);
	void (*log)(void *ctx, const char *satir);
};

#define kk_bt_log(io, ...) do { \
	if ((io) && (io)->log) { \
		char _s[224]; \
		snprintf(_s, sizeof(_s), __VA_ARGS__); \
		(io)->log((io)->ctx, _s); \
	} \
} while (0)

static inline int kk_bt_yaz(const struct kk_bt_io *io, int blok, kk_bt_u32 off,
			    kk_bt_u32 val, const struct kk_bt_kayit *kay,
			    unsigned int *yazma)
{
	if (!kk_bt_yazma_izinli(blok, off, val, kay))
		return -1;
	io->wr(io->ctx, blok, off, val);
	(*yazma)++;
	return 0;
}

/* Ters sirada geri alma: W3 -> W2 -> W1 -> W4 -> W5 */
static inline int kk_bt_geri_al(const struct kk_bt_io *io, struct kk_bt_kayit *kay,
				unsigned int *yazma)
{
	kk_bt_u32 once, sonra;
	int i, hata = 0;

	if (kay->biz_actik & KK_BT_ACTI_W3) {
		once = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERRSTSTAT2);
		if (!(once & KK_BT_UART4_BIT)) {
			if (kk_bt_yaz(io, KK_BT_B_CRG, KK_BT_PERRSTEN2,
				      KK_BT_UART4_BIT, kay, yazma))
				hata = -1;
			else {
				sonra = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERRSTSTAT2);
				kk_bt_log(io, "GERI W3: PERRSTEN2 <- 0x%08x; PERRSTSTAT2 0x%08x -> 0x%08x",
					  KK_BT_UART4_BIT, once, sonra);
				if (!(sonra & KK_BT_UART4_BIT))
					hata = -3;
			}
		}
		kay->biz_actik &= ~KK_BT_ACTI_W3;
	}
	if (kay->biz_actik & KK_BT_ACTI_W2) {
		once = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERSTAT2);
		if (once & KK_BT_UART4_BIT) {
			if (kk_bt_yaz(io, KK_BT_B_CRG, KK_BT_PERDIS2,
				      KK_BT_UART4_BIT, kay, yazma))
				hata = -1;
			else {
				sonra = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERSTAT2);
				kk_bt_log(io, "GERI W2: PERDIS2 <- 0x%08x; PERSTAT2 0x%08x -> 0x%08x",
					  KK_BT_UART4_BIT, once, sonra);
				if (sonra & KK_BT_UART4_BIT)
					hata = -2;
			}
		}
		kay->biz_actik &= ~KK_BT_ACTI_W2;
	}
	if (kay->biz_actik & KK_BT_ACTI_W1) {
		once = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKGT_UARTH);
		if (once & KK_BT_CLKGT_BIT) {
			if (kk_bt_yaz(io, KK_BT_B_CRG, KK_BT_CLKGT_UARTH,
				      KK_BT_CLKGT_KAPA, kay, yazma))
				hata = -1;
			else {
				sonra = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKGT_UARTH);
				kk_bt_log(io, "GERI W1: CLKGT_UARTH <- 0x%08x; 0x%08x -> 0x%08x",
					  KK_BT_CLKGT_KAPA, once, sonra);
				if (sonra & KK_BT_CLKGT_BIT)
					hata = -1;
			}
		}
		kay->biz_actik &= ~KK_BT_ACTI_W1;
	}
	/* W1c ve W1b geri alma: saat kapisi (W1) artik kapali */
	if (kay->biz_actik & KK_BT_ACTI_W1C) {
		once = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKMUX_UARTH);
		if (once & KK_BT_CLKMUX_BIT) {
			if (kk_bt_yaz(io, KK_BT_B_CRG, KK_BT_CLKMUX_UARTH,
				      KK_BT_CLKMUX_KAPA, kay, yazma))
				hata = -13;
			else {
				sonra = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKMUX_UARTH);
				kk_bt_log(io, "GERI W1c: CLKMUX_UARTH <- 0x%08x; 0x%08x -> 0x%08x",
					  KK_BT_CLKMUX_KAPA, once, sonra);
				if (sonra & KK_BT_CLKMUX_BIT)
					hata = -13;
			}
		}
		kay->biz_actik &= ~KK_BT_ACTI_W1C;
	}
	if (kay->biz_actik & KK_BT_ACTI_W1B) {
		once = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKDIV_UARTH);
		if (kay->ilk_div_gecerli &&
		    ((once & KK_BT_CLKDIV_MASKE) >> KK_BT_CLKDIV_SHIFT) != kay->ilk_div) {
			kk_bt_u32 w = KK_BT_CLKDIV_YAZ(kay->ilk_div);
			if (kk_bt_yaz(io, KK_BT_B_CRG, KK_BT_CLKDIV_UARTH,
				      w, kay, yazma))
				hata = -12;
			else {
				sonra = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKDIV_UARTH);
				kk_bt_log(io, "GERI W1b: CLKDIV_UARTH <- 0x%08x; 0x%08x -> 0x%08x",
					  w, once, sonra);
				if (((sonra & KK_BT_CLKDIV_MASKE) >> KK_BT_CLKDIV_SHIFT) != kay->ilk_div)
					hata = -12;
			}
		}
		kay->biz_actik &= ~KK_BT_ACTI_W1B;
	}
	for (i = 3; i >= 0; i--) {
		kk_bt_u32 bit = 1u << (KK_BT_ACTI_W4_SHIFT + i);
		kk_bt_u32 off = (kk_bt_u32)(i * 4);

		if (!(kay->biz_actik & bit))
			continue;
		once = io->rd(io->ctx, KK_BT_B_PMX, off);
		if (once != KK_BT_PMX_GPIO) {
			if (kk_bt_yaz(io, KK_BT_B_PMX, off, KK_BT_PMX_GPIO, kay, yazma))
				hata = -4;
			else {
				sonra = io->rd(io->ctx, KK_BT_B_PMX, off);
				kk_bt_log(io, "GERI W4[%d]: iomg +0x%x <- 0; 0x%x -> 0x%x",
					  i, 0x74u + off, once, sonra);
				if (sonra != KK_BT_PMX_GPIO)
					hata = -4;
			}
		}
		kay->biz_actik &= ~bit;
	}
	for (i = 3; i >= 0; i--) {
		kk_bt_u32 bit = 1u << (KK_BT_ACTI_W5_SHIFT + i);
		kk_bt_u32 off = (kk_bt_u32)(i * 4);

		if (!(kay->biz_actik & bit))
			continue;
		once = io->rd(io->ctx, KK_BT_B_CFG, off);
		if (kay->ilk_cfg_gecerli[i] && once != kay->ilk_cfg[i]) {
			if (kk_bt_yaz(io, KK_BT_B_CFG, off, kay->ilk_cfg[i], kay, yazma))
				hata = -5;
			else {
				sonra = io->rd(io->ctx, KK_BT_B_CFG, off);
				kk_bt_log(io, "GERI W5[%d]: iocg +0x%x <- 0x%x; 0x%x -> 0x%x",
					  i, 0x7cu + off, kay->ilk_cfg[i], once, sonra);
				if (sonra != kay->ilk_cfg[i])
					hata = -5;
			}
		}
		kay->biz_actik &= ~bit;
	}
	return hata;
}

/* W1b -> W1c (kapi kapaliyken) -> W1 -> W2 -> W3 -> W4 -> W5 sirayla, geri okumali */
static inline int kk_bt_hazirla(const struct kk_bt_io *io, const struct kk_bt_oku *o,
				struct kk_bt_kayit *kay, unsigned int *yazma)
{
	kk_bt_u32 once, sonra, clken2, stat2, rst2, gt;
	int i, r = 0;

	if (kk_bt_on_denetim(o) != 0)
		return -1;

	/* W1b ve W1c yalniz saat kapisi (clkgt_uarth b11) KAPALIYKEN uygulanir (G154-B kosulu) */
	gt = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKGT_UARTH);

	/* W1b: clkdiv_uarth +0xb0 [15:12] <- 2 (/3 = 109.2 MHz), yalniz farkliysa */
	once = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKDIV_UARTH);
	if (((once & KK_BT_CLKDIV_MASKE) >> KK_BT_CLKDIV_SHIFT) != KK_BT_CLKDIV_HEDEF) {
		if (gt & KK_BT_CLKGT_BIT) {
			r = -12;
			goto geri;
		}
		kay->ilk_div = (once & KK_BT_CLKDIV_MASKE) >> KK_BT_CLKDIV_SHIFT;
		kay->ilk_div_gecerli = 1;
		if (kk_bt_yaz(io, KK_BT_B_CRG, KK_BT_CLKDIV_UARTH,
			      KK_BT_CLKDIV_YAZ(KK_BT_CLKDIV_HEDEF), kay, yazma)) {
			r = -13;
			goto geri;
		}
		kay->biz_actik |= KK_BT_ACTI_W1B;
		sonra = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKDIV_UARTH);
		kk_bt_log(io, "W1b YAZMA %u: CRG +0xb0 <- 0x%08x; 0x%08x -> 0x%08x",
			  *yazma, KK_BT_CLKDIV_YAZ(KK_BT_CLKDIV_HEDEF), once, sonra);
		if (((sonra & KK_BT_CLKDIV_MASKE) >> KK_BT_CLKDIV_SHIFT) != KK_BT_CLKDIV_HEDEF) {
			r = -14;
			goto geri;
		}
	}

	/* W1c: clkmux_uarth +0xac b4 <- 1 (clkdiv_uarth 109.2 MHz), yalniz b4 == 0 ise */
	once = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKMUX_UARTH);
	if (!(once & KK_BT_CLKMUX_BIT)) {
		if (gt & KK_BT_CLKGT_BIT) {
			r = -15;
			goto geri;
		}
		if (kk_bt_yaz(io, KK_BT_B_CRG, KK_BT_CLKMUX_UARTH,
			      KK_BT_CLKMUX_AC, kay, yazma)) {
			r = -16;
			goto geri;
		}
		kay->biz_actik |= KK_BT_ACTI_W1C;
		sonra = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKMUX_UARTH);
		kk_bt_log(io, "W1c YAZMA %u: CRG +0xac <- 0x%08x; 0x%08x -> 0x%08x",
			  *yazma, KK_BT_CLKMUX_AC, once, sonra);
		if (!(sonra & KK_BT_CLKMUX_BIT)) {
			r = -17;
			goto geri;
		}
	}

	/* W1: clkgt_uarth (yalniz b11 == 0 ise; W1b+W1c sonrasi) */
	once = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKGT_UARTH);
	if (!(once & KK_BT_CLKGT_BIT)) {
		if (kk_bt_yaz(io, KK_BT_B_CRG, KK_BT_CLKGT_UARTH,
			      KK_BT_CLKGT_AC, kay, yazma)) {
			r = -10;
			goto geri;
		}
		kay->biz_actik |= KK_BT_ACTI_W1;
		sonra = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_CLKGT_UARTH);
		kk_bt_log(io, "W1 YAZMA %u: CRG +0xf4 <- 0x%08x; 0x%08x -> 0x%08x",
			  *yazma, KK_BT_CLKGT_AC, once, sonra);
		if (!(sonra & KK_BT_CLKGT_BIT)) {
			r = -11;
			goto geri;
		}
	}

	/* W2: PEREN2 b14 (yalniz PERSTAT2 b14 == 0 veya PERCLKEN2 b14 == 0 ise) */
	once = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERSTAT2);
	clken2 = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERCLKEN2);
	if (!(once & KK_BT_UART4_BIT) || !(clken2 & KK_BT_UART4_BIT)) {
		if (kk_bt_yaz(io, KK_BT_B_CRG, KK_BT_PEREN2,
			      KK_BT_UART4_BIT, kay, yazma)) {
			r = -20;
			goto geri;
		}
		kay->biz_actik |= KK_BT_ACTI_W2;
		clken2 = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERCLKEN2);
		sonra = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERSTAT2);
		kk_bt_log(io, "W2 YAZMA %u: PEREN2 <- 0x%08x; PERCLKEN2=0x%08x PERSTAT2 0x%08x -> 0x%08x",
			  *yazma, KK_BT_UART4_BIT, clken2, once, sonra);
		if (!(clken2 & KK_BT_UART4_BIT) || !(sonra & KK_BT_UART4_BIT)) {
			r = -21;
			goto geri;
		}
	}

	/* W3: PERRSTDIS2 b14 (yalniz PERRSTSTAT2 b14 == 1 ise) */
	once = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERRSTSTAT2);
	if (once & KK_BT_UART4_BIT) {
		if (kk_bt_yaz(io, KK_BT_B_CRG, KK_BT_PERRSTDIS2,
			      KK_BT_UART4_BIT, kay, yazma)) {
			r = -30;
			goto geri;
		}
		kay->biz_actik |= KK_BT_ACTI_W3;
		sonra = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERRSTSTAT2);
		kk_bt_log(io, "W3 YAZMA %u: PERRSTDIS2 <- 0x%08x; PERRSTSTAT2 0x%08x -> 0x%08x",
			  *yazma, KK_BT_UART4_BIT, once, sonra);
		if (sonra & KK_BT_UART4_BIT) {
			r = -31;
			goto geri;
		}
	}

	/* W4: IOMG gpio041..044 <- 1 (yalniz mevcut 0 ise; 0/1 disi -> DUR) */
	for (i = 0; i < 4; i++) {
		kk_bt_u32 off = (kk_bt_u32)(i * 4);

		once = io->rd(io->ctx, KK_BT_B_PMX, off);
		if (once == KK_BT_PMX_UART4)
			continue;
		if (once != KK_BT_PMX_GPIO) {
			r = -40;
			goto geri;
		}
		if (kk_bt_yaz(io, KK_BT_B_PMX, off, KK_BT_PMX_UART4, kay, yazma)) {
			r = -41;
			goto geri;
		}
		kay->biz_actik |= 1u << (KK_BT_ACTI_W4_SHIFT + i);
		sonra = io->rd(io->ctx, KK_BT_B_PMX, off);
		kk_bt_log(io, "W4[%d] YAZMA %u: iomg +0x%x <- 1; 0x%x -> 0x%x",
			  i, *yazma, 0x74u + off, once, sonra);
		if (sonra != KK_BT_PMX_UART4) {
			r = -42;
			goto geri;
		}
	}

	/* W5: IOCG gpio041..044 <- hedef (0x10 / +0x84: 0x11), yalniz farkliysa */
	for (i = 0; i < 4; i++) {
		kk_bt_u32 off = (kk_bt_u32)(i * 4);
		kk_bt_u32 hedef = kk_bt_cfg_hedef(i);

		once = io->rd(io->ctx, KK_BT_B_CFG, off);
		if (once == hedef)
			continue;
		if ((once & ~KK_BT_CFG_MASKE) != 0u) {
			r = -50;
			goto geri;
		}
		kay->ilk_cfg[i] = once;
		kay->ilk_cfg_gecerli[i] = 1;
		if (kk_bt_yaz(io, KK_BT_B_CFG, off, hedef, kay, yazma)) {
			r = -51;
			goto geri;
		}
		kay->biz_actik |= 1u << (KK_BT_ACTI_W5_SHIFT + i);
		sonra = io->rd(io->ctx, KK_BT_B_CFG, off);
		kk_bt_log(io, "W5[%d] YAZMA %u: iocg +0x%x <- 0x%x; 0x%x -> 0x%x",
			  i, *yazma, 0x7cu + off, hedef, once, sonra);
		if (sonra != hedef) {
			r = -52;
			goto geri;
		}
	}

	/* Son kontrol: UART4 saat ve reset dogrulamasi */
	clken2 = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERCLKEN2);
	stat2  = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERSTAT2);
	rst2   = io->rd(io->ctx, KK_BT_B_CRG, KK_BT_PERRSTSTAT2);
	if (!kk_bt_uart_okunur(clken2, stat2, rst2)) {
		r = -60;
		goto geri;
	}
	return 0;

geri:
	kk_bt_geri_al(io, kay, yazma);
	return r;
}

#endif /* KK_BT_KARAR_H */
