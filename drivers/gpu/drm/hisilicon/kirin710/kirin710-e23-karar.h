/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G87 E2-3: Kirin 710 tam ekran sürücüsü — saf karar mantığı (çekirdek + kullanıcı alanı birimi/koşum).
 * Bütün donanım yazmaları çağıranın TEK yazma işlevinden (k7c_io.wr) geçer; hedef + ofset + değer beyaz listesi burada.
 * Değerler 4.9 kaynağından (K = refs/android_kernel_huawei_kirin710/drivers/video/fbdev/hisi/dss):
 *   LDI    init_ldi (hisi_dpe_utils_dssv320.c:752-790), deinit_ldi (LDI_CTRL b0 <- 0)
 *   DBUF   init_dbuf (hisi_dpe_utils_dssv320.c:633-648)
 *   PHY    mipi_init / mipi_phy_pll_start_enhance_config / mipi_phy_init_config / mipi_config_phy_test_code
 *          (hisi_mipi_dsi_v3xx.c:683-690, 755-824, 856-960); zamanlama kodları work/g86/masa/e23-plan.md §1b
 *   panel  lcdkit BOE NT36682A (work/g87/masa/x3-panel-guc.md): GPIO vsp 35 (gpio4.3), vsn 45 (gpio5.5),
 *          reset 39 (gpio4.7); iovcc = ldo4 (PMIC 0x14 b0, 0x4d = 5); vci (ldo17) 4.9'da AÇILMAZ (TDDI)
 *   arka ışık LM36274: set_brightness 0x04 <- kod & 7, 0x05 <- kod >> 3 (lcdkit_backlight_ic_common.c:211-312);
 *          panel ölçeği -> IC kodu bl_lvl_map + level_map (hisi_blpwm.c:152-170)
 */
#ifndef KIRIN710_E23_KARAR_H
#define KIRIN710_E23_KARAR_H

#include "kirin710-e22-karar.h"

enum k7c_hedef { K7C_DSS, K7C_CRG, K7C_GPIO4, K7C_GPIO5, K7C_LM, K7C_PMIC, K7C_HEDEF_SAYI };
static const char * const k7c_hedef_ad[K7C_HEDEF_SAYI] = { "dss", "crg", "gpio4", "gpio5", "lm36274", "pmic" };

struct k7c_io {
	void *ctx;
	u32 (*rd)(void *ctx, int hedef, u32 of);
	int (*wr)(void *ctx, int hedef, u32 of, u32 val);	/* TEK yazma yeri */
	void (*bekle_us)(void *ctx, unsigned int us);
	void (*log)(void *ctx, const char *s);
};
#define k7c_log(io, ...) do { char _s[200]; snprintf(_s, sizeof(_s), __VA_ARGS__); (io)->log((io)->ctx, _s); } while (0)

/* ---------------- panel zamanlaması (4.9 BOE DT; ek-panel.md §2) ---------------- */
struct k7c_zaman { u32 hact, hfp, hbp, hpw, vact, vfp, vbp, vpw, khz; };
static const struct k7c_zaman k7c_boe = { 1080, 196, 46, 16, 2312, 10, 54, 10, 192000 };
#define K7C_DSI_BIT_MHZ		562u	/* DT dsi-bit-clk 0x232; şerit = 2 x = 1124 Mbit/s istenen */
#define K7C_REF_HZ		19200000u	/* DEFAULT_MIPI_CLK_RATE (hisi_mipi_dsi.h:140) */

/* ---------------- DSS ofsetleri ---------------- */
#define K7C_LDI			0x7d000u
#define K7C_LDI_HRZ0		(K7C_LDI + 0x00)
#define K7C_LDI_HRZ1		(K7C_LDI + 0x04)
#define K7C_LDI_HRZ2		(K7C_LDI + 0x08)
#define K7C_LDI_VRT0		(K7C_LDI + 0x0c)
#define K7C_LDI_VRT1		(K7C_LDI + 0x10)
#define K7C_LDI_VRT2		(K7C_LDI + 0x14)
#define K7C_LDI_PLR		(K7C_LDI + 0x18)
#define K7C_LDI_CTRL		(K7C_LDI + 0x24)
#define K7C_LDI_WORK_MODE	(K7C_LDI + 0x28)
#define K7C_LDI_VINACT		(K7C_LDI + 0x50)
#define K7C_LDI_CMD_EVENT	(K7C_LDI + 0x60)
#define K7C_DBUF		0x6d000u
#define K7C_DSI			0x01000u
#define K7C_PERRSTEN3		0x084u	/* PERI CRG 0xfff35000 */
#define K7C_PERRSTDIS3		0x088u
#define K7C_PRST_DSI0		(1u << 28)

/* LDI değerleri: HRZ0 = hfp | (hbp + hpw - 1) << 16, HRZ2 = hact - 1, VRT0 = vfp | vbp << 16, VRT1 = vpw - 1, VRT2 = vact - 1 */
static inline void k7c_ldi_deger(const struct k7c_zaman *z, u32 v[6])
{
	v[0] = z->hfp | ((z->hbp + z->hpw - 1) << 16);
	v[1] = 0;
	v[2] = z->hact - 1;
	v[3] = z->vfp | (z->vbp << 16);
	v[4] = z->vpw - 1;
	v[5] = z->vact - 1;
}

/* DBUF (init_dbuf yorumlarıyla aynı; G85 cihaz THD_RQOS 0x09c00898 tuttu) */
struct k7c_yd { u32 of, val; };
static const struct k7c_yd k7c_dbuf[] = {
	{ 0x00, 1080u * 2312u },	/* FRM_SIZE 0x2619c0 (G85 cihaz aynı) */
	{ 0x04, 1079 },			/* FRM_HSIZE */
	{ 0x08, 1 },			/* SRAM_VALID_NUM */
	{ 0x18, 0x09c00898 },		/* THD_RQOS */
	{ 0x1c, 0 },			/* THD_WQOS */
	{ 0x20, 0x09c01780 },		/* THD_CG */
	{ 0x24, 0 },			/* THD_OTHER */
	{ 0x48, 0x0acf0734 },		/* THD_FLUX_REQ_BEF */
	{ 0x64, 0x04dc026e },		/* THD_FLUX_REQ_AFT */
	{ 0x68, 0x960 },		/* THD_DFS_OK */
	{ 0x6c, 1 },			/* FLUX_REQ_CTRL */
	{ 0xa8, 0 },			/* THD_RQOS_IDLE */
	{ 0x4c, 1 },			/* DFS_LP_CTRL */
};
#define K7C_DBUF_SAYI	(sizeof(k7c_dbuf) / sizeof(k7c_dbuf[0]))

/* ---------------- DSI PHY (4.9 hesapları) ---------------- */
struct k7c_pll { u32 n, m, div1p, band; u32 serit_khz; };

/* get_dsi_phy_ctrl_v320 (hisi_mipi_dsi_v3xx.c:378-470): lane = 2 * bit; n = 1 ya da 2 (küçük kalan) */
static inline void k7c_pll_hesap(u32 bit_mhz, struct k7c_pll *p)
{
	u64 lane = 2ull * bit_mhz, r[2];
	u32 vco = 1, i;

	p->band = 0;
	if (lane < 320) {
		p->band = 1;
		vco = 4;
	}
	for (i = 0; i < 2; i++)
		r[i] = (((i + 1) * lane * 1000000ull * 1000ull / K7C_REF_HZ) % 1000) * 10 / 1000;
	p->n = r[1] < r[0] ? 2 : 1;
	p->m = (u32)(p->n * lane * vco * 1000000ull / K7C_REF_HZ);
	p->div1p = p->n - 1;
	p->serit_khz = (u32)((u64)p->m * (K7C_REF_HZ / p->n) / vco / 1000);
}

/* zamanlama test kodları (e23-plan §1b; BOE DT clk_post_adjust 0x64): saat 0x20-0x25, veri 0x30-0x37 + i << 4 */
static const u32 k7c_phy_saat[6] = { 0, 40, 17, 10, 34, 12 };
static const u32 k7c_phy_veri[8] = { 0, 0, 17, 10, 14, 13, 3, 4 };

/* PHY zamanlayıcıları (DW get_timing; 4.9 değerleri, cihaz PHY_TMR_CFG 0x00140033 / LPCLK 0x003c004d) */
#define K7C_CLK_HS2LP	60u
#define K7C_CLK_LP2HS	77u
#define K7C_DATA_HS2LP	20u
#define K7C_DATA_LP2HS	51u
#define K7C_ESC_MHZ	20u	/* DW TX_ESC_CLK_DIVISION = (lane_mbps >> 3) / esc + 1 = 140 / 20 + 1 = 8 = 4.9 clk_division */

#define K7C_TST0	(K7C_DSI + 0xb4)
#define K7C_TST1	(K7C_DSI + 0xb8)
#define K7C_RSTZ	(K7C_DSI + 0xa0)

/* 4.9 mipi_config_phy_test_code: CTRL1 <- 0x10000|kod; CTRL0 <- 2; <- 0; CTRL1 <- veri; CTRL0 <- 2; <- 0 */
static inline int k7c_phy_kod(const struct k7c_io *io, u32 kod, u32 veri)
{
	int r = 0;

	r |= io->wr(io->ctx, K7C_DSS, K7C_TST1, 0x10000u | kod);
	r |= io->wr(io->ctx, K7C_DSS, K7C_TST0, 2);
	r |= io->wr(io->ctx, K7C_DSS, K7C_TST0, 0);
	r |= io->wr(io->ctx, K7C_DSS, K7C_TST1, veri);
	r |= io->wr(io->ctx, K7C_DSS, K7C_TST0, 2);
	r |= io->wr(io->ctx, K7C_DSS, K7C_TST0, 0);
	return r;
}

/* mipi_phy_init_config (hisi_mipi_dsi_v3xx.c:755-788) adımı: 1 = 400 Mbit/s başlangıç, 2 = gerçek hız */
static inline int k7c_phy_adim(const struct k7c_io *io, const struct k7c_pll *p, int adim)
{
	int r = k7c_phy_kod(io, 0x13, 0x55);

	r |= k7c_phy_kod(io, 0x14, 0x10 + (p->div1p << 3) + (adim == 2 ? 2 : 0));
	r |= k7c_phy_kod(io, 0x16, adim == 2 ? 0xe0 : 0x60);
	r |= k7c_phy_kod(io, 0x15, p->m);
	r |= k7c_phy_kod(io, 0x1c, 0x25);
	r |= k7c_phy_kod(io, 0x1d, 0x55);
	r |= k7c_phy_kod(io, 0x1e, (3 << 5) + (1 << 4) + (1 << 3) + (p->band << 2) + 1);
	r |= k7c_phy_kod(io, 0x1f, 0x5a);
	return r;
}

/*
 * DW phy_ops.init gövdesi = 4.9'un "TESTCLR ile RSTZ=0xF arası" bloğu (DW zaten RSTZ=0 + TESTCLR yaptı):
 * mask (0x12 <- 0x20, 0x30), PLL step1 (200 MHz) -> RSTZ b0 <- 1 + 100 us -> step2 -> 100 us -> normal 0x14/0x16/0x1f
 * -> zamanlama kodları. RSTZ b0 yazması tek yazma yolundan, okunan değer | 1 (4.9 set_reg).
 */
static inline int k7c_phy_init(const struct k7c_io *io)
{
	struct k7c_pll p1, p2;
	int r, i, j;

	k7c_pll_hesap(200, &p1);
	k7c_pll_hesap(K7C_DSI_BIT_MHZ, &p2);
	r = k7c_phy_kod(io, 0x12, 0x20);
	r |= k7c_phy_kod(io, 0x12, 0x30);
	r |= k7c_phy_adim(io, &p1, 1);
	r |= io->wr(io->ctx, K7C_DSS, K7C_RSTZ, io->rd(io->ctx, K7C_DSS, K7C_RSTZ) | 1);
	io->bekle_us(io->ctx, 100);
	r |= k7c_phy_adim(io, &p2, 2);
	io->bekle_us(io->ctx, 100);
	r |= k7c_phy_kod(io, 0x14, 0x10 + (p2.div1p << 3));
	r |= k7c_phy_kod(io, 0x16, 0x60);
	r |= k7c_phy_kod(io, 0x1f, 0x5a);
	for (i = 0; i < 6; i++)
		r |= k7c_phy_kod(io, 0x20 + i, k7c_phy_saat[i]);
	for (j = 0; j < 4; j++)
		for (i = 0; i < 8; i++)
			r |= k7c_phy_kod(io, 0x30 + (j << 4) + i, k7c_phy_veri[i]);
	return r;
}

/* mask kaldırma (mipi_phy_mask_ctrl(false), hisi_mipi_dsi_v3xx.c:1407): 0x12 <- 0x20, 0x00 */
static inline int k7c_phy_mask_kaldir(const struct k7c_io *io)
{
	return k7c_phy_kod(io, 0x12, 0x20) | k7c_phy_kod(io, 0x12, 0x00);
}

/* ---------------- LDI / DBUF yazma dizileri (4.9 sırası) ---------------- */
static inline int k7c_ldi_kur(const struct k7c_io *io, const struct k7c_zaman *z)
{
	static const u32 of[6] = { K7C_LDI_HRZ0, K7C_LDI_HRZ1, K7C_LDI_HRZ2, K7C_LDI_VRT0, K7C_LDI_VRT1, K7C_LDI_VRT2 };
	u32 v[6], c;
	int i, r = 0;

	for (i = 0; i < (int)K7C_DBUF_SAYI; i++)
		r |= io->wr(io->ctx, K7C_DSS, K7C_DBUF + k7c_dbuf[i].of, k7c_dbuf[i].val);
	k7c_ldi_deger(z, v);
	for (i = 0; i < 6; i++)
		r |= io->wr(io->ctx, K7C_DSS, of[i], v[i]);
	r |= io->wr(io->ctx, K7C_DSS, K7C_LDI_PLR, 0);
	c = io->rd(io->ctx, K7C_DSS, K7C_LDI_CTRL);
	c &= ~((3u << 3) | (1u << 13));		/* bpp 0 (24 bit), bgr 0 */
	r |= io->wr(io->ctx, K7C_DSS, K7C_LDI_CTRL, c);
	r |= io->wr(io->ctx, K7C_DSS, K7C_LDI_VINACT, z->vfp);
	r |= io->wr(io->ctx, K7C_DSS, K7C_LDI_CMD_EVENT, 1);
	return r;
}

/* LDI aç/kapat: LDI_CTRL b0 (single_frame_update / deinit_ldi) */
static inline int k7c_ldi_en(const struct k7c_io *io, int ac)
{
	u32 c = io->rd(io->ctx, K7C_DSS, K7C_LDI_CTRL);

	return io->wr(io->ctx, K7C_DSS, K7C_LDI_CTRL, ac ? (c | 1) : (c & ~1u));
}

/* ---------------- GPIO (PL061; maskeli veri adresi: DATA + (1 << (pin + 2))) ---------------- */
#define K7C_PIN_VSP	3	/* gpio4.3 = gpio 35 */
#define K7C_PIN_RESET	7	/* gpio4.7 = gpio 39 */
#define K7C_PIN_VSN	5	/* gpio5.5 = gpio 45 */
#define K7C_GPIODIR	0x400u
static inline int k7c_gpio(const struct k7c_io *io, int hedef, int pin, int deger)
{
	u32 d = io->rd(io->ctx, hedef, K7C_GPIODIR);
	int r = 0;

	if (!(d & (1u << pin)))
		r |= io->wr(io->ctx, hedef, K7C_GPIODIR, d | (1u << pin));	/* yalnız bu pin çıkış */
	r |= io->wr(io->ctx, hedef, 1u << (pin + 2), deger ? (1u << pin) : 0);
	return r;
}

/* ---------------- panel güç dizileri (x3 §1, §6; beklemeler DT) ---------------- */
#define K7C_PMIC_LDO4_CTRL	0x14u	/* b0 enable (hisi_regulator_spmi.c:125-160) */
#define K7C_PMIC_LDO4_VSET	0x4du	/* [2:0] = 5 -> 1,85 V */

/* açma (G88: rail'e dokunulmaz — iovcc/ldo4 önyükleyicinin bıraktığı gibi AÇIK, ldo17 yok; PMIC yazması E2-4):
 * 4.9 sırası: (vci 3 ms + iovcc 2 ms beklemeleri korunur) -> vsp 4 ms -> vsn 12 ms -> reset H5 L5 H12 -> LP11 5 ms.
 * LM36274 init 4.9'da en başta (13 yazma) — ana hatta önyükleyici değeri korunur (0x02/bias YAZILMAZ). */
static inline int k7c_panel_guc_ac(const struct k7c_io *io)
{
	int r = 0;

	io->bekle_us(io->ctx, 3000 + 2000);
	r |= k7c_gpio(io, K7C_GPIO4, K7C_PIN_VSP, 1);
	io->bekle_us(io->ctx, 4000);
	r |= k7c_gpio(io, K7C_GPIO5, K7C_PIN_VSN, 1);
	io->bekle_us(io->ctx, 12000);
	r |= k7c_gpio(io, K7C_GPIO4, K7C_PIN_RESET, 1);
	io->bekle_us(io->ctx, 5000);
	r |= k7c_gpio(io, K7C_GPIO4, K7C_PIN_RESET, 0);
	io->bekle_us(io->ctx, 5000);
	r |= k7c_gpio(io, K7C_GPIO4, K7C_PIN_RESET, 1);
	io->bekle_us(io->ctx, 12000 + 5000);	/* reset ikinci yüksek 12 ms + delay-af-lp11 5 ms */
	return r;
}

/* kapama (DCS 0x28/0x10 sonrası): 5 ms -> reset 0, 5 ms -> vsn 0 (5) -> vsp 0 (5) -> (iovcc 3 ms beklemesi; rail AÇIK kalır).
 * 4.9 vsn/vsp'yi sonra girişe çevirir (LH:550-575); burada yön değişmez (çıkış 0) — fark listesinde. */
static inline int k7c_panel_guc_kapat(const struct k7c_io *io)
{
	int r = 0;

	io->bekle_us(io->ctx, 5000);
	r |= k7c_gpio(io, K7C_GPIO4, K7C_PIN_RESET, 0);
	io->bekle_us(io->ctx, 5000);
	r |= k7c_gpio(io, K7C_GPIO5, K7C_PIN_VSN, 0);
	io->bekle_us(io->ctx, 5000);
	r |= k7c_gpio(io, K7C_GPIO4, K7C_PIN_VSP, 0);
	io->bekle_us(io->ctx, 5000 + 3000);
	return r;
}

/* ---------------- F12: PLL kilit denetimi (4.9 mipi_init :921-960 yalnız okuma kısmı; DCS'den önce) ---------------- */
#define K7C_PHY_ST		(K7C_DSI + 0xb0)
#define K7C_PHY_KILIT		(1u << 0)
#define K7C_PHY_DURAGAN4	((1u << 4) | (1u << 7) | (1u << 9) | (1u << 11))	/* 4 veri şeridi stopstate */
/* 0 = kilit + 4 şerit durağan; < 0 zaman aşımı (DCS GÖNDERİLMEZ). *st son okunan değer. */
static inline int k7c_pll_denetle(const struct k7c_io *io, unsigned int azami_ms, u32 *st)
{
	unsigned int i;

	for (i = 0; i <= azami_ms; i++) {
		*st = io->rd(io->ctx, K7C_DSS, K7C_PHY_ST);
		if ((*st & K7C_PHY_KILIT) && (*st & K7C_PHY_DURAGAN4) == K7C_PHY_DURAGAN4)
			return 0;
		io->bekle_us(io->ctx, 1000);
	}
	return -1;
}

/* ---------------- 4.9-birebir anahtarı: DW host sabitlerini 4.9 değerlerine çevirir (F1-F9) ----------------
 * Dönüş: yazılacak değer; *atla = 1 ise yazma yapılmaz (4.9'un hiç yazmadığı yazmaç). Yalnız DW host yazmaçları. */
static inline u32 k7c_birebir49(u32 reg, u32 val, int *atla)
{
	*atla = 0;
	switch (reg) {
	case 0x08:	/* CLKMGR: TO_CLK_DIV 8 (4.9 clk_division iki alana) */
		return (val & 0xff) | (8u << 8);
	case 0x18:	/* DPI_LP_CMD_TIM: outvact 4, invact 0 */
		return 0x40000;
	case 0x2c:	/* PCKHDL_CFG: EOTP + BTA (ECC/CRC alım kapalı) */
		return val & 0x5;
	case 0x38:	/* VID_MODE_CFG: LP komut biti (b15) hep 1 (0xbf02) */
		return val | (1u << 15);
	case 0x48:	/* HSA 12 -> 11 */
		return val == 12 ? 11 : val;
	case 0x4c:	/* HBP 34 -> 33 */
		return val == 34 ? 33 : val;
	case 0x50:	/* HLINE 979 -> 978 */
		return val == 979 ? 978 : val;
	case 0x78:	/* TO_CNT_CFG 0 -> 0x7ff */
		return 0x7ff;
	case 0xa4:	/* PHY_IF_CFG stop-wait 0x20 -> 10 */
		return (val & 0xff) | (10u << 8);
	case 0xf4:	/* PHY_TMR_RD 0x2710 -> 0x7fff */
		return 0x7fff;
	case 0x8c: case 0xc4: case 0xc8:	/* BTA_TO, INT_MSK0/1: 4.9 yazmaz */
		*atla = 1;
		return val;
	}
	return val;
}

/* ---------------- arka ışık (LM36274) ---------------- */
#define K7C_BL_PANEL_AZAMI	7020u	/* 4.9 blmax (DT) -> kod 1930 */
#define K7C_BL_KOD_TAVAN	1930u	/* G87 kararı: 4.9 üst tavanı; üstü HER YOLDA reddedilir */
#define K7C_BL_KOD_DOGRUSAL	1433u	/* 0x02 bit3 = 1 (doğrusal, önyükleyici 0x68) iken 21 mA = 1433/2047 x 30 mA */
static const int k7c_level_map[2048] = {
	0, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
	5, 5, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
	6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
	8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 9, 9,
	9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 10, 10, 10, 10, 10,
	10, 10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 11, 11,
	11, 11, 11, 11, 11, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
	12, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 14, 14, 14, 14,
	14, 14, 14, 14, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15, 15, 15,
	15, 15, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17,
	17, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18,
	19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 20, 20, 20, 20, 20, 20,
	20, 20, 20, 21, 21, 21, 21, 21, 21, 21, 21, 21, 22, 22, 22, 22,
	22, 22, 22, 22, 22, 23, 23, 23, 23, 23, 23, 23, 23, 24, 24, 24,
	24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 25, 26, 26,
	26, 26, 26, 26, 26, 26, 27, 27, 27, 27, 27, 27, 27, 28, 28, 28,
	28, 28, 28, 28, 28, 29, 29, 29, 29, 29, 29, 29, 30, 30, 30, 30,
	30, 30, 30, 31, 31, 31, 31, 31, 31, 31, 32, 32, 32, 32, 32, 32,
	32, 33, 33, 33, 33, 33, 33, 33, 34, 34, 34, 34, 34, 34, 34, 35,
	35, 35, 35, 35, 35, 36, 36, 36, 36, 36, 36, 36, 37, 37, 37, 37,
	37, 37, 38, 38, 38, 38, 38, 38, 39, 39, 39, 39, 39, 39, 40, 40,
	40, 40, 40, 40, 41, 41, 41, 41, 41, 41, 42, 42, 42, 42, 42, 42,
	43, 43, 43, 43, 43, 44, 44, 44, 44, 44, 44, 45, 45, 45, 45, 45,
	46, 46, 46, 46, 46, 47, 47, 47, 47, 47, 47, 48, 48, 48, 48, 48,
	49, 49, 49, 49, 49, 50, 50, 50, 50, 50, 51, 51, 51, 51, 51, 52,
	52, 52, 52, 52, 53, 53, 53, 53, 53, 54, 54, 54, 54, 55, 55, 55,
	55, 55, 56, 56, 56, 56, 56, 57, 57, 57, 57, 58, 58, 58, 58, 58,
	59, 59, 59, 59, 60, 60, 60, 60, 61, 61, 61, 61, 61, 62, 62, 62,
	62, 63, 63, 63, 63, 64, 64, 64, 64, 65, 65, 65, 65, 66, 66, 66,
	66, 67, 67, 67, 67, 68, 68, 68, 68, 69, 69, 69, 69, 70, 70, 70,
	70, 71, 71, 71, 71, 72, 72, 72, 72, 73, 73, 73, 74, 74, 74, 74,
	75, 75, 75, 75, 76, 76, 76, 77, 77, 77, 77, 78, 78, 78, 79, 79,
	79, 79, 80, 80, 80, 81, 81, 81, 81, 82, 82, 82, 83, 83, 83, 84,
	84, 84, 84, 85, 85, 85, 86, 86, 86, 87, 87, 87, 88, 88, 88, 88,
	89, 89, 89, 90, 90, 90, 91, 91, 91, 92, 92, 92, 93, 93, 93, 94,
	94, 94, 95, 95, 95, 96, 96, 96, 97, 97, 97, 98, 98, 98, 99, 99,
	99, 100, 100, 101, 101, 101, 102, 102, 102, 103, 103, 103, 104, 104, 104, 105,
	105, 106, 106, 106, 107, 107, 107, 108, 108, 109, 109, 109, 110, 110, 110, 111,
	111, 112, 112, 112, 113, 113, 114, 114, 114, 115, 115, 116, 116, 116, 117, 117,
	118, 118, 118, 119, 119, 120, 120, 120, 121, 121, 122, 122, 122, 123, 123, 124,
	124, 125, 125, 125, 126, 126, 127, 127, 128, 128, 128, 129, 129, 130, 130, 131,
	131, 132, 132, 132, 133, 133, 134, 134, 135, 135, 136, 136, 137, 137, 137, 138,
	138, 139, 139, 140, 140, 141, 141, 142, 142, 143, 143, 144, 144, 145, 145, 146,
	146, 147, 147, 148, 148, 149, 149, 150, 150, 151, 151, 152, 152, 153, 153, 154,
	154, 155, 155, 156, 156, 157, 157, 158, 158, 159, 159, 160, 160, 161, 162, 162,
	163, 163, 164, 164, 165, 165, 166, 166, 167, 168, 168, 169, 169, 170, 170, 171,
	171, 172, 173, 173, 174, 174, 175, 175, 176, 177, 177, 178, 178, 179, 180, 180,
	181, 181, 182, 183, 183, 184, 184, 185, 186, 186, 187, 187, 188, 189, 189, 190,
	191, 191, 192, 192, 193, 194, 194, 195, 196, 196, 197, 198, 198, 199, 200, 200,
	201, 201, 202, 203, 203, 204, 205, 205, 206, 207, 207, 208, 209, 210, 210, 211,
	212, 212, 213, 214, 214, 215, 216, 216, 217, 218, 219, 219, 220, 221, 221, 222,
	223, 224, 224, 225, 226, 227, 227, 228, 229, 230, 230, 231, 232, 233, 233, 234,
	235, 236, 236, 237, 238, 239, 239, 240, 241, 242, 242, 243, 244, 245, 246, 246,
	247, 248, 249, 250, 250, 251, 252, 253, 254, 255, 255, 256, 257, 258, 259, 259,
	260, 261, 262, 263, 264, 265, 265, 266, 267, 268, 269, 270, 271, 271, 272, 273,
	274, 275, 276, 277, 278, 278, 279, 280, 281, 282, 283, 284, 285, 286, 287, 288,
	288, 289, 290, 291, 292, 293, 294, 295, 296, 297, 298, 299, 300, 301, 302, 303,
	304, 305, 306, 307, 308, 308, 309, 310, 311, 312, 313, 314, 315, 316, 317, 318,
	320, 321, 322, 323, 324, 325, 326, 327, 328, 329, 330, 331, 332, 333, 334, 335,
	336, 337, 338, 339, 340, 342, 343, 344, 345, 346, 347, 348, 349, 350, 351, 353,
	354, 355, 356, 357, 358, 359, 360, 362, 363, 364, 365, 366, 367, 369, 370, 371,
	372, 373, 374, 376, 377, 378, 379, 380, 382, 383, 384, 385, 386, 388, 389, 390,
	391, 393, 394, 395, 396, 398, 399, 400, 401, 403, 404, 405, 406, 408, 409, 410,
	412, 413, 414, 416, 417, 418, 419, 421, 422, 423, 425, 426, 427, 429, 430, 432,
	433, 434, 436, 437, 438, 440, 441, 443, 444, 445, 447, 448, 450, 451, 452, 454,
	455, 457, 458, 460, 461, 462, 464, 465, 467, 468, 470, 471, 473, 474, 476, 477,
	479, 480, 482, 483, 485, 486, 488, 489, 491, 492, 494, 495, 497, 499, 500, 502,
	503, 505, 506, 508, 510, 511, 513, 514, 516, 518, 519, 521, 523, 524, 526, 527,
	529, 531, 532, 534, 536, 537, 539, 541, 542, 544, 546, 548, 549, 551, 553, 554,
	556, 558, 560, 561, 563, 565, 567, 569, 570, 572, 574, 576, 577, 579, 581, 583,
	585, 587, 588, 590, 592, 594, 596, 598, 599, 601, 603, 605, 607, 609, 611, 613,
	615, 616, 618, 620, 622, 624, 626, 628, 630, 632, 634, 636, 638, 640, 642, 644,
	646, 648, 650, 652, 654, 656, 658, 660, 662, 664, 666, 668, 670, 673, 675, 677,
	679, 681, 683, 685, 687, 689, 692, 694, 696, 698, 700, 702, 705, 707, 709, 711,
	713, 716, 718, 720, 722, 725, 727, 729, 731, 734, 736, 738, 740, 743, 745, 747,
	750, 752, 754, 757, 759, 761, 764, 766, 769, 771, 773, 776, 778, 781, 783, 785,
	788, 790, 793, 795, 798, 800, 803, 805, 808, 810, 813, 815, 818, 820, 823, 825,
	828, 830, 833, 836, 838, 841, 843, 846, 849, 851, 854, 856, 859, 862, 864, 867,
	870, 872, 875, 878, 881, 883, 886, 889, 892, 894, 897, 900, 903, 905, 908, 911,
	914, 917, 920, 922, 925, 928, 931, 934, 937, 940, 943, 945, 948, 951, 954, 957,
	960, 963, 966, 969, 972, 975, 978, 981, 984, 987, 990, 993, 996, 999, 1002, 1006,
	1009, 1012, 1015, 1018, 1021, 1024, 1028, 1031, 1034, 1037, 1040, 1043, 1047, 1050, 1053, 1056,
	1060, 1063, 1066, 1070, 1073, 1076, 1079, 1083, 1086, 1089, 1093, 1096, 1100, 1103, 1106, 1110,
	1113, 1117, 1120, 1124, 1127, 1130, 1134, 1137, 1141, 1144, 1148, 1152, 1155, 1159, 1162, 1166,
	1169, 1173, 1177, 1180, 1184, 1188, 1191, 1195, 1199, 1202, 1206, 1210, 1213, 1217, 1221, 1225,
	1228, 1232, 1236, 1240, 1244, 1247, 1251, 1255, 1259, 1263, 1267, 1271, 1275, 1278, 1282, 1286,
	1290, 1294, 1298, 1302, 1306, 1310, 1314, 1318, 1322, 1326, 1331, 1335, 1339, 1343, 1347, 1351,
	1355, 1359, 1364, 1368, 1372, 1376, 1381, 1385, 1389, 1393, 1398, 1402, 1406, 1410, 1415, 1419,
	1424, 1428, 1432, 1437, 1441, 1446, 1450, 1454, 1459, 1463, 1468, 1472, 1477, 1481, 1486, 1491,
	1495, 1500, 1504, 1509, 1514, 1518, 1523, 1528, 1532, 1537, 1542, 1546, 1551, 1556, 1561, 1566,
	1570, 1575, 1580, 1585, 1590, 1595, 1600, 1604, 1609, 1614, 1619, 1624, 1629, 1634, 1639, 1644,
	1649, 1654, 1659, 1665, 1670, 1675, 1680, 1685, 1690, 1695, 1701, 1706, 1711, 1716, 1722, 1727,
	1732, 1738, 1743, 1748, 1754, 1759, 1764, 1770, 1775, 1781, 1786, 1792, 1797, 1803, 1808, 1814,
	1819, 1825, 1830, 1836, 1842, 1847, 1853, 1859, 1864, 1870, 1876, 1881, 1887, 1893, 1899, 1905,
	1911, 1916, 1922, 1928, 1934, 1940, 1946, 1952, 1958, 1964, 1970, 1976, 1982, 1988, 1994, 2000,
	2006, 2013, 2019, 2025, 2031, 2037, 2044, 2050, 2056, 2062, 2069, 2075, 2081, 2088, 2094, 2101,
	2107, 2113, 2120, 2126, 2133, 2140, 2146, 2153, 2159, 2166, 2172, 2179, 2186, 2192, 2199, 2206,
	2213, 2219, 2226, 2233, 2240, 2247, 2254, 2261, 2267, 2274, 2281, 2288, 2295, 2302, 2309, 2317,
	2324, 2331, 2338, 2345, 2352, 2359, 2367, 2374, 2381, 2388, 2396, 2403, 2410, 2418, 2425, 2433,
	2440, 2448, 2455, 2463, 2470, 2478, 2485, 2493, 2500, 2508, 2516, 2523, 2531, 2539, 2547, 2554,
	2562, 2570, 2578, 2586, 2594, 2602, 2610, 2618, 2626, 2634, 2642, 2650, 2658, 2666, 2674, 2682,
	2691, 2699, 2707, 2715, 2724, 2732, 2740, 2749, 2757, 2766, 2774, 2782, 2791, 2800, 2808, 2817,
	2825, 2834, 2843, 2851, 2860, 2869, 2878, 2886, 2895, 2904, 2913, 2922, 2931, 2940, 2949, 2958,
	2967, 2976, 2985, 2994, 3003, 3012, 3022, 3031, 3040, 3049, 3059, 3068, 3077, 3087, 3096, 3106,
	3115, 3125, 3134, 3144, 3153, 3163, 3173, 3182, 3192, 3202, 3212, 3221, 3231, 3241, 3251, 3261,
	3271, 3281, 3291, 3301, 3311, 3321, 3331, 3342, 3352, 3362, 3372, 3383, 3393, 3403, 3414, 3424,
	3435, 3445, 3456, 3466, 3477, 3487, 3498, 3509, 3519, 3530, 3541, 3552, 3563, 3573, 3584, 3595,
	3606, 3617, 3628, 3639, 3651, 3662, 3673, 3684, 3695, 3707, 3718, 3729, 3741, 3752, 3764, 3775,
	3787, 3798, 3810, 3821, 3833, 3845, 3856, 3868, 3880, 3892, 3904, 3916, 3928, 3940, 3952, 3964,
	3976, 3988, 4000, 4012, 4025, 4037, 4049, 4062, 4074, 4086, 4099, 4111, 4124, 4137, 4149, 4162,
	4174, 4187, 4200, 4213, 4226, 4239, 4252, 4264, 4278, 4291, 4304, 4317, 4330, 4343, 4356, 4370,
	4383, 4396, 4410, 4423, 4437, 4450, 4464, 4478, 4491, 4505, 4519, 4532, 4546, 4560, 4574, 4588,
	4602, 4616, 4630, 4644, 4658, 4673, 4687, 4701, 4716, 4730, 4744, 4759, 4773, 4788, 4802, 4817,
	4832, 4847, 4861, 4876, 4891, 4906, 4921, 4936, 4951, 4966, 4981, 4996, 5012, 5027, 5042, 5058,
	5073, 5089, 5104, 5120, 5135, 5151, 5167, 5182, 5198, 5214, 5230, 5246, 5262, 5278, 5294, 5310,
	5326, 5343, 5359, 5375, 5392, 5408, 5425, 5441, 5458, 5474, 5491, 5508, 5525, 5541, 5558, 5575,
	5592, 5609, 5626, 5644, 5661, 5678, 5695, 5713, 5730, 5748, 5765, 5783, 5800, 5818, 5836, 5854,
	5871, 5889, 5907, 5925, 5943, 5961, 5980, 5998, 6016, 6035, 6053, 6071, 6090, 6108, 6127, 6146,
	6164, 6183, 6202, 6221, 6240, 6259, 6278, 6297, 6316, 6336, 6355, 6374, 6394, 6413, 6433, 6452,
	6472, 6492, 6512, 6531, 6551, 6571, 6591, 6611, 6632, 6652, 6672, 6692, 6713, 6733, 6754, 6774,
	6795, 6816, 6836, 6857, 6878, 6899, 6920, 6941, 6962, 6984, 7005, 7026, 7048, 7069, 7091, 7112,
	7134, 7156, 7178, 7199, 7221, 7243, 7265, 7288, 7310, 7332, 7354, 7377, 7399, 7422, 7444, 7467,
	7490, 7513, 7536, 7559, 7582, 7605, 7628, 7651, 7674, 7698, 7721, 7745, 7768, 7792, 7816, 7840,
	7863, 7887, 7911, 7936, 7960, 7984, 8008, 8033, 8057, 8082, 8106, 8131, 8156, 8181, 8206, 8231,
	8256, 8281, 8306, 8331, 8357, 8382, 8408, 8433, 8459, 8485, 8511, 8537, 8563, 8589, 8615, 8641,
	8667, 8694, 8720, 8747, 8773, 8800, 8827, 8854, 8881, 8908, 8935, 8962, 8989, 9017, 9044, 9072,
	9100, 9127, 9155, 9183, 9211, 9239, 9267, 9295, 9324, 9352, 9380, 9409, 9438, 9466, 9495, 9524,
	9553, 9582, 9611, 9641, 9670, 9700, 9729, 9759, 9788, 9818, 9848, 9878, 9908, 9938, 9969, 10000,
};

/* bl_lvl_map (hisi_blpwm.c:152-170): level_map[idx] >= level olan ilk idx; büyükse bir eksiği */
static inline int k7c_bl_lvl_map(int level)
{
	int idx;

	if (level < 0 || level > 10000)
		return 0;
	for (idx = 0; idx < 2048; idx++)
		if (k7c_level_map[idx] >= level)
			return k7c_level_map[idx] > level ? idx - 1 : idx;
	return 2047;
}

/* panel ölçeği (0..7020) -> IC kodu; doğrusal kipte 21 mA tavanına kırpılır */
static inline u32 k7c_bl_kod(u32 seviye, int dogrusal)
{
	u32 kod;

	if (seviye > K7C_BL_PANEL_AZAMI)
		seviye = K7C_BL_PANEL_AZAMI;
	kod = (u32)k7c_bl_lvl_map((int)seviye);
	if (dogrusal && kod > K7C_BL_KOD_DOGRUSAL)
		kod = K7C_BL_KOD_DOGRUSAL;
	return kod > K7C_BL_KOD_TAVAN ? K7C_BL_KOD_TAVAN : kod;
}

/* set_brightness: LSB (kod & 7) -> 0x04, MSB (kod >> 3) -> 0x05 */
static inline int k7c_bl_yaz(const struct k7c_io *io, u32 kod)
{
	int r;

	if (kod > K7C_BL_KOD_TAVAN)
		return -1;
	r = io->wr(io->ctx, K7C_LM, 0x04, kod & 7);
	r |= io->wr(io->ctx, K7C_LM, 0x05, kod >> 3);
	return r;
}

/* ---------------- G90: vblank kesmesi (4.9 dss_pdp_isr / dpe_interrupt_*; work/g90/vblank-arastirma.md) ----------
 * Hat: DT pdp = SPI 245 (level-high). Zincir: LDI0 CPU_ITF_INTS/MSK (0x7D248/0x7D24C) -> GLB CPU_PDP_INTS/MSK
 * (0x12224/0x12228) bit 16 ITF0. Yalnız 4.9'un yazdığı dört yazmaç; değerler 4.9 açılış maskelerinin ALT KÜMESİ:
 * 4.9 LDI 0xFFFFFE6D (VSYNC, FRM_END, VACTIVE0_START/END) + GLB 0xEFFE7FFF (DPP, ITF0, MMU) açar; burada yalnız
 * LDI VSYNC (b4) + GLB ITF0 (b16). Kapatma = hepsi maskeli (4.9 dpe_interrupt_mask ~0). INTS W1C: yalnız VSYNC/ITF0
 * silinir; UNFLOW (b2) yapışkan kalır (durum göstergesi, maskeli: kesme üretmez). */
#define K7C_VBL_INTS		0x7d248u
#define K7C_VBL_MSK		0x7d24cu
#define K7C_VBL_GLB_INTS	0x12224u
#define K7C_VBL_GLB_MSK		0x12228u
#define K7C_VBL_VSYNC		(1u << 4)
#define K7C_VBL_BITLER		K7C_VBL_VSYNC
#define K7C_VBL_GLB_ITF0	(1u << 16)
#define K7C_VBL_MSK_ACIK	(~K7C_VBL_VSYNC)		/* 0xffffffef */
#define K7C_VBL_GLB_MSK_ACIK	(~K7C_VBL_GLB_ITF0)		/* 0xfffeffff */
#define K7C_VBL_MSK_KAPALI	0xffffffffu
/* G90 cihaz (W15 ilk açılış): MSK yazmaçlarının uygulanmış genişliği: ~0 yazınca LDI 0x00007fff, GLB 0x7fffffff okunur
 * (önyükleyici değerleri de aynı = hepsi maskeli). Geri okuma bu bitler üzerinde karşılaştırılır; dışındakiler 0 okunmalı. */
#define K7C_VBL_MSK_GENIS	0x00007fffu
#define K7C_VBL_GLB_MSK_GENIS	0x7fffffffu
static inline int k7c_vbl_msk_tuttu(u32 okunan, u32 yazilan, u32 genis)
{
	return (okunan & ~genis) == 0 && (okunan & genis) == (yazilan & genis);
}
#define K7C_VBL_FIRTINA		200u	/* 1 sn'de en çok (beklenen ~60) */
#define K7C_BL_UYANMA		10u	/* G90 varsayılan uyanma seviyesi: kod 75 (G88 ölçümü: "rahat okunuyor") */

/* ---------------- G91: çevirme olayı yalnız donanım yeni adresi aldığında (G90 kararı) ----------------
 * Her vblank'te etkin D2 DATA_ADDR0 (okuma = etkin değer, G86) bekleyen tamponun adresiyle karşılaştırılır:
 * eşitse olay verilir; değilse sonraki vblank'e ertelenir (sayılır). K7C_CEVIRME_SINIR erteleme sonra olay yine
 * verilir ("zorla", sayılır; commit sonsuza dek beklemesin) — gösterge: zorla > 0 incelenir. */
enum { K7C_CEVIR_GONDER, K7C_CEVIR_ERTELE, K7C_CEVIR_ZORLA };
#define K7C_CEVIRME_SINIR	8u	/* ~133 ms */
static inline int k7c_cevirme_karar(u32 etkin, u32 bekleyen, u32 erteleme)
{
	if (etkin == bekleyen)
		return K7C_CEVIR_GONDER;
	return erteleme + 1 >= K7C_CEVIRME_SINIR ? K7C_CEVIR_ZORLA : K7C_CEVIR_ERTELE;
}

/* ---------------- BEYAZ LİSTE (tek yazma işlevi bunu çağırır) ---------------- */
static inline int k7c_dss_izinli(u32 of, u32 val)
{
	u32 i;

	if (of >= K7C_DSI && of < K7C_DSI + 0x100) {
		u32 r = of - K7C_DSI;

		/* DW host + PHY test arayüzü: DW'nin ve 4.9'un yazdığı yazmaçlar; VERSION (0x00), INT_ST (0xbc/0xc0),
		 * PHY_STATUS (0xb0), PKT_STATUS (0x74) yazılmaz */
		return r != 0x00 && r != 0x74 && r != 0xb0 && r != 0xbc && r != 0xc0 && r <= 0xf4;
	}
	if (of >= K7C_LDI && of <= K7C_LDI_CMD_EVENT)
		return of != K7C_LDI + 0x54 && of != K7C_LDI + 0x58;	/* durum yazmaçları yazılmaz */
	for (i = 0; i < K7C_DBUF_SAYI; i++)
		if (of == K7C_DBUF + k7c_dbuf[i].of)
			return val == k7c_dbuf[i].val;
	/* E2-2 kanal/MCTL (adres değişimi) + plane biçimi */
	switch (of) {
	case K7_CTL0_MUTEX:
		return val <= 1;
	case K7_RCH6_FLUSH_EN:
		return val == 1;
	case 0x10128u:		/* MCTL_OV0_FLUSH_EN */
		return val == 0xf;
	case K7_D2_ADDR0:
		return (val & (K7_HIZA - 1)) == 0;	/* çağıran ayrıca havuz sınırını denetler */
	case 0x50008u:		/* DMA_OFT_X1 */
		return val == 0x10d || val == 0x86;
	case K7_D2_CTRL:
		return val == 0x28 || val == 0x00;
	case K7_D2_STRIDE0:	/* G90: tam ekran satırı + en çok 256 B (16 birim) dolgu (64 B hizalı dumb) */
		return (val >= 0x10e && val <= 0x10e + 16) || (val >= 0x87 && val <= 0x87 + 16);
	case K7C_VBL_INTS:
		return val == K7C_VBL_VSYNC;
	case K7C_VBL_GLB_INTS:
		return val == K7C_VBL_GLB_ITF0;
	case K7C_VBL_MSK:
		return val == K7C_VBL_MSK_ACIK || val == K7C_VBL_MSK_KAPALI;
	case K7C_VBL_GLB_MSK:
		return val == K7C_VBL_GLB_MSK_ACIK || val == K7C_VBL_MSK_KAPALI;
	case 0x50104u:		/* DFC_PIX_IN_NUM */
		return val <= 1;
	case K7_D2_DFC_FMT:
		return val == 0xc || val == 0x0;
	}
	return 0;
}

/* GPIO DIR: yalnız panel pinlerinin biti değişebilir (bankadaki öteki kullanıcıların pinleri aynı kalır) */
static inline int k7c_gpio_dir_izinli(int hedef, u32 eski, u32 yeni)
{
	u32 izin = hedef == K7C_GPIO4 ? ((1u << K7C_PIN_VSP) | (1u << K7C_PIN_RESET)) :
		   hedef == K7C_GPIO5 ? (1u << K7C_PIN_VSN) : 0;

	return ((eski ^ yeni) & ~izin) == 0;
}

static inline int k7c_yazma_izinli(int hedef, u32 of, u32 val)
{
	switch (hedef) {
	case K7C_DSS:
		return k7c_dss_izinli(of, val);
	case K7C_CRG:
		return (of == K7C_PERRSTEN3 || of == K7C_PERRSTDIS3) && val == K7C_PRST_DSI0;
	case K7C_GPIO4:
		return of == K7C_GPIODIR ||	/* DIR: çağıran k7c_gpio_dir_izinli ile mevcut değere göre ayrıca denetler */
		       (of == (1u << (K7C_PIN_VSP + 2)) && (val == 0 || val == 1u << K7C_PIN_VSP)) ||
		       (of == (1u << (K7C_PIN_RESET + 2)) && (val == 0 || val == 1u << K7C_PIN_RESET));
	case K7C_GPIO5:
		return of == K7C_GPIODIR || (of == (1u << (K7C_PIN_VSN + 2)) && (val == 0 || val == 1u << K7C_PIN_VSN));
	case K7C_LM:
		return (of == 0x04 && val <= 7) || (of == 0x05 && val <= (K7C_BL_KOD_TAVAN >> 3));
	case K7C_PMIC:
		return 0;	/* G88: rail'e dokunulmaz (E2-4) */
	}
	return 0;
}

#endif
