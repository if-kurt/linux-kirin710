/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G87 E2-2b: gözsüz güç deneyleri — saf karar mantığı (çekirdek + kullanıcı alanı birimi). YALNIZ test imajı
 * (CONFIG_DRM_KIRIN710_KK_DENEY). Her deney: uygula -> ölç -> OTOMATİK geri al -> geri okuma; underflow her adımda.
 *
 *  a1  panel uykusu: DCS 0x28 (+20 ms) + 0x10 (+70 ms) -> ölç -> 0x11 + 120 ms + 0x29. Arka ışık açık, LDI akar.
 *      Yazma = 4.9 mipi_dsi_swrite (hisi_mipi_dsi_host.c:46-81): yalnız GEN_HDR (DSI+0x6c) <- dtype | data1 << 8.
 *      Komutlar 4.9 BOE DT'sinden (cihaz-fdt.dts BOE düğümü: on 0x11/0x29, off 0x28/0x10); kip LP (CMD_MODE_CFG
 *      0x010f7f00 cihazda; lcdkit_off_cmd = düz lcdkit_dsi_tx, kip değiştirmez: lcdkit_panel.c:131).
 *      Panel durumu okuması = 4.9 ESD/check-reg yolu (lcdkit_dsi_rx: max return packet 1 -> DCS read 0x0a; BOE DT
 *      esd-reg-command 0x0a beklenen 0x9c, mipi-check 0x05 beklenen 0): GEN_HDR <- 0x0137, GEN_HDR <- 0x0a06,
 *      CMD_PKT_STATUS b4 (gen_pld_r_empty) inene dek (<= 35 ms, 4.9 mipi_dsi_read 700 x 50 us) -> GEN_PLD_DATA.
 *      DW INT_ST0/INT_ST1 OKUNMAZ (okununca silinir).
 *  a2  a1 + arka ışık: LM36274 0x04/0x05 <- 0 (önce) ... 0x04 <- 0x04, 0x05 <- 0x9c (sonra; YALNIZ 1252).
 *  d   düşük tazeleme (4.9-ÖTESİ; BOE'de fps-updt-support = 0): LDI VRT_CTRL0 vfp alanı + DSI VID_VFP_LINES birlikte.
 *      DSI VFP 10 bit (4.9 set_reg genişliği, hisi_mipi_dsi_v3xx.c:1073) -> en çok 1023 satır = 42,2 Hz. 50 Hz
 *      (vfp 494) ve 42 Hz (vfp 1023); 40/30 Hz bu yolla OLANAKSIZ (30 Hz altı zaten YOK).
 *  b   D2 RGB565 (tampon 0x19c00000, stride 2160) -> ölç -> ARGB8888 + 0x18c00000.
 *  c   OVL0 katman 0 + D2 yalnız üst çeyrek (1080 x 578), geri kalanı OV arka plan rengi -> ölç -> tam ekran.
 */
#ifndef KIRIN710_E22B_DENEY_H
#define KIRIN710_E22B_DENEY_H

#include "kirin710-e22-karar.h"

/* DSI0 = DSS + 0x1000 (soc_dss_interface.h:464); DW 1.31a yazmaçları (:2992-3060) */
#define K7B_DSI			0x01000u
#define K7B_DSI_MODE_CFG	(K7B_DSI + 0x34)
#define K7B_DSI_VID_MODE_CFG	(K7B_DSI + 0x38)
#define K7B_DSI_VFP		(K7B_DSI + 0x5c)	/* VID_VFP_LINES [9:0] (yazılır) */
#define K7B_DSI_CMD_MODE_CFG	(K7B_DSI + 0x68)
#define K7B_DSI_GEN_HDR		(K7B_DSI + 0x6c)	/* (yazılır) */
#define K7B_DSI_GEN_PLD		(K7B_DSI + 0x70)	/* okuma: alım FIFO'su (yalnız b4 = 0 iken) */
#define K7B_DSI_PKT_ST		(K7B_DSI + 0x74)
#define K7B_DSI_PHY_ST		(K7B_DSI + 0xb0)
#define K7B_ST_CMD_EMPTY	(1u << 0)
#define K7B_ST_CMD_FULL		(1u << 1)
#define K7B_ST_PLDW_EMPTY	(1u << 2)
#define K7B_ST_PLDR_EMPTY	(1u << 4)
#define K7B_ST_RD_BUSY		(1u << 6)
#define K7B_LDI_VRT0		0x7d00cu		/* LDI_VRT_CTRL0 = vfp | vbp << 16 (hisi_dpe_utils_dssv320.c:764) */

/* DSI başlıkları (mipi_dsi_swrite düzeni: dtype | vc << 6 | data1 << 8 | data2 << 16) */
#define K7B_HDR(dt, d1)		((u32)(dt) | ((u32)(d1) << 8))
#define K7B_DCS_W0		0x05u
#define K7B_DCS_R		0x06u
#define K7B_MAX_RET		0x37u
#define K7B_H_OFF		K7B_HDR(K7B_DCS_W0, 0x28)	/* 0x2805 */
#define K7B_H_SLEEP_IN		K7B_HDR(K7B_DCS_W0, 0x10)	/* 0x1005 */
#define K7B_H_SLEEP_OUT		K7B_HDR(K7B_DCS_W0, 0x11)	/* 0x1105 */
#define K7B_H_ON		K7B_HDR(K7B_DCS_W0, 0x29)	/* 0x2905 */
#define K7B_H_MAXRET1		(K7B_MAX_RET | (1u << 8))	/* 0x0137: WC = 1 (mipi_dsi_max_return_packet_size) */
#define K7B_H_RD(r)		K7B_HDR(K7B_DCS_R, r)		/* 0x0a06 / 0x0506 */
#define K7B_PANEL_NORMAL	0x9cu				/* BOE DT esd-value / check-reg-value */

/* tazeleme: piksel 192 MHz, htotal 1338, vtotal = 2376 + vfp (vbp 54 + vpw 10 + 2312) */
#define K7B_VFP_60		10u
#define K7B_VFP_50		494u	/* vtotal 2870 -> 49,998 Hz */
#define K7B_VFP_42		1023u	/* vtotal 3399 -> 42,22 Hz (DSI VFP 10 bit tavanı) */
#define K7B_VBP			54u
#define K7B_VRT0(vfp)		((vfp) | (K7B_VBP << 16))
#define K7B_MHZ_X100(vfp)	((u32)(19200000000ull / (1338ull * (2376u + (vfp)))))	/* Hz x 100 */

static inline int k7b_vfp_izinli(u32 v)
{
	return v == K7B_VFP_60 || v == K7B_VFP_50 || v == K7B_VFP_42;
}

/*
 * b (RGB565) ve c (üst çeyrek) tabloları (work/g87/masa/x1-d2-ov.md; ana oturumda kaynakta denetlendi):
 *  - DMA_CTRL biçim alanı [7:3] (hisi_overlay_utils.c:2668): 0x28 = DMA ARGB_8888 (5), RGB565 = 0.
 *  - DFC_DISP_FMT = dfc_fmt << 1 | uv_swap << 6 | rb_swap << 7 (:2852-2853): 0xc = DFC ARGB_8888 (6), rb_swap 0;
 *    RGB565 = DFC_PIXEL_FORMAT_RGB_565 (0) -> 0x0. DFC_PIX_IN_NUM = (bpp <= 2) (:2824): 0 -> 1.
 *  - DMA_OFT_X1 = genişlik * bpp / 16 - 1: 0x10d -> 0x86; STRIDE0 = stride / 16 (:2677): 0x10e -> 0x87.
 *  - c: OVL katman boyu/bitiş = (x_son - 1) | (y_son - 1) << 16 (:4640-4646, :4677-4684): 0x09070437 -> 0x02410437
 *    (1080 x 578); D2 OFT_Y1 / STRETCH_SIZE_VRT 0x907 -> 0x241; DFC_DISP_SIZE 0x04370907 -> 0x04370241. OV_SIZE,
 *    G87 cihaz: önyükleyici LAYER0_PEPOS'u (0x6003c) 0 bırakıyor (4.9 yazardı); tabloda YOK, dokunulmaz.
 *    DST_ENDPOS, BG_COLOR DEĞİŞMEZ (arka plan görünür). OV0 flush: MCTL_OV0_FLUSH_EN (0x10128) <- 0xf (:4297, :3887).
 *  - 4.9 her karede CH_REG_DEFAULT darbesi + tüm kanal yazmaçlarını yazar; burada YALNIZ değişenler (4.9-dışı fark,
 *    raporda). Uygulamadan önce her girdinin cihazdaki değeri 'eski' ile karşılaştırılır; tutmazsa YAZMA YOK.
 */
struct k7b_yd { u32 of, eski, yeni; };
#define K7B_TAMPON		(K7_FB_ADRES + K7_TAMPON_OFSET)
#define K7B_OV0_FLUSH_EN	0x10128u
#define K7B_B_SAYI		6
static const struct k7b_yd k7b_b_tablo[K7B_B_SAYI] = {
	{ 0x50008u, 0x10du, 0x86u },			/* DMA_OFT_X1 */
	{ 0x5001cu, 0x28u, 0x00u },			/* DMA_CTRL */
	{ 0x50060u, K7_FB_ADRES, K7B_TAMPON },		/* DMA_DATA_ADDR0 (RGB565 tampon) */
	{ 0x50064u, 0x10eu, 0x87u },			/* DMA_STRIDE0 */
	{ 0x50104u, 0x0u, 0x1u },			/* DFC_PIX_IN_NUM */
	{ 0x5010cu, 0xcu, 0x0u },			/* DFC_DISP_FMT */
};
#define K7B_C_SAYI		4
static const struct k7b_yd k7b_c_tablo[K7B_C_SAYI] = {
	{ 0x5000cu, 0x907u, 0x241u },			/* DMA_OFT_Y1 */
	{ 0x50018u, 0x907u, 0x241u },			/* DMA_STRETCH_SIZE_VRT */
	{ 0x50100u, 0x04370907u, 0x04370241u },		/* DFC_DISP_SIZE */
	{ 0x60018u, 0x09070437u, 0x02410437u },		/* OVL0 LAYER0_SIZE */
};

static inline int k7b_tablo_izinli(const struct k7b_yd *t, int n, u32 of, u32 val)
{
	int i;

	for (i = 0; i < n; i++)
		if (t[i].of == of && (val == t[i].eski || val == t[i].yeni))
			return 1;
	return 0;
}

/* Deney beyaz listesi (E2-2 listesine EK; k7_mmio_yaz ikisini birden denetler) */
static inline int k7b_yazma_izinli(u32 of, u32 val)
{
	switch (of) {
	case K7B_DSI_GEN_HDR:
		return val == K7B_H_OFF || val == K7B_H_SLEEP_IN || val == K7B_H_SLEEP_OUT || val == K7B_H_ON ||
		       val == K7B_H_MAXRET1 || val == K7B_H_RD(0x0a) || val == K7B_H_RD(0x05);
	case K7B_DSI_VFP:
		return k7b_vfp_izinli(val);
	case K7B_LDI_VRT0:
		return (val >> 16) == K7B_VBP && k7b_vfp_izinli(val & 0xffff);
	}
	if (of == K7B_OV0_FLUSH_EN)
		return val == 0xfu;
	return k7b_tablo_izinli(k7b_b_tablo, K7B_B_SAYI, of, val) || k7b_tablo_izinli(k7b_c_tablo, K7B_C_SAYI, of, val);
}

/* ---- DSI komut gönderimi ---- */

/* komut FIFO'su boşalana dek (<= 20 ms). 0 = boş. */
static inline int k7b_fifo_bos(const struct k7_io *io)
{
	int i;

	for (i = 0; i < 20; i++) {
		u32 st = io->rd(io->ctx, K7B_DSI_PKT_ST);

		if ((st & K7B_ST_CMD_EMPTY) && (st & K7B_ST_PLDW_EMPTY) && !(st & K7B_ST_RD_BUSY))
			return 0;
		io->bekle(io->ctx, 1);
	}
	return -1;
}

/* tek DCS kısa yazma (4.9 mipi_dsi_swrite) + gönderildi denetimi. 0 = tamam. */
static inline int k7b_dcs(const struct k7_io *io, u32 hdr, unsigned int *yazma)
{
	int r;

	if (k7b_fifo_bos(io)) {
		k7_log(io, "DCS 0x%04x: FIFO bos degil (st 0x%x); yazma yok", hdr, io->rd(io->ctx, K7B_DSI_PKT_ST));
		return -20;
	}
	if (io->wr(io->ctx, K7B_DSI_GEN_HDR, hdr))
		return -21;
	(*yazma)++;
	r = k7b_fifo_bos(io);
	k7_log(io, "YAZMA %u: DSI GEN_HDR <- 0x%04x; gonderim %s (st 0x%x)", *yazma, hdr, r ? "BITMEDI" : "tamam",
	       io->rd(io->ctx, K7B_DSI_PKT_ST));
	return r ? -22 : 0;
}

/* DCS okuma (4.9 ESD yolu). >= 0 bayt, < 0 hata. Alım FIFO'su başta boş değilse dokunulmaz. */
static inline int k7b_dcs_oku(const struct k7_io *io, u32 reg, unsigned int *yazma)
{
	u32 st;
	int i;

	if (k7b_fifo_bos(io) || !(io->rd(io->ctx, K7B_DSI_PKT_ST) & K7B_ST_PLDR_EMPTY)) {
		k7_log(io, "DCS oku 0x%02x: FIFO hazir degil (st 0x%x); yazma yok", reg, io->rd(io->ctx, K7B_DSI_PKT_ST));
		return -30;
	}
	if (io->wr(io->ctx, K7B_DSI_GEN_HDR, K7B_H_MAXRET1))
		return -31;
	(*yazma)++;
	if (io->wr(io->ctx, K7B_DSI_GEN_HDR, K7B_H_RD(reg)))
		return -31;
	(*yazma)++;
	for (i = 0; i < 35; i++) {
		st = io->rd(io->ctx, K7B_DSI_PKT_ST);
		if (!(st & K7B_ST_PLDR_EMPTY))
			return (int)(io->rd(io->ctx, K7B_DSI_GEN_PLD) & 0xff);
		io->bekle(io->ctx, 1);
	}
	k7_log(io, "DCS oku 0x%02x: yanit yok (st 0x%x)", reg, st);
	return -32;
}

/* ---- a1: panel uykusu ---- */
static inline int k7b_a1_uygula(const struct k7_io *io, unsigned int *yazma, int *pm)
{
	int r;

	*pm = k7b_dcs_oku(io, 0x0a, yazma);
	k7_log(io, "a1 once: panel 0x0a = %d (0x%02x; beklenen 0x9c)", *pm, *pm < 0 ? 0 : *pm);
	if (*pm != K7B_PANEL_NORMAL)
		return -40;	/* panel normal değil: uyutma yok */
	r = k7b_dcs(io, K7B_H_OFF, yazma);
	io->bekle(io->ctx, 20);
	if (!r)
		r = k7b_dcs(io, K7B_H_SLEEP_IN, yazma);
	io->bekle(io->ctx, 70);
	*pm = k7b_dcs_oku(io, 0x0a, yazma);
	k7_log(io, "a1 uygulandi: panel 0x0a = %d (0x%02x; uyku: b4 sleep-out 0, b2 display-on 0 beklenir)", *pm,
	       *pm < 0 ? 0 : *pm);
	return r;
}

/* uyandır: 0x11 + 120 ms + 0x29 + 20 ms; panel 0x0a = 0x9c olmalı (bir kez yeniden okunur). 0 = uyandı. */
static inline int k7b_a1_geri(const struct k7_io *io, unsigned int *yazma, int *pm)
{
	int r = k7b_dcs(io, K7B_H_SLEEP_OUT, yazma);

	io->bekle(io->ctx, 120);
	if (!r)
		r = k7b_dcs(io, K7B_H_ON, yazma);
	io->bekle(io->ctx, 20);
	*pm = k7b_dcs_oku(io, 0x0a, yazma);
	if (*pm != K7B_PANEL_NORMAL) {
		io->bekle(io->ctx, 100);
		*pm = k7b_dcs_oku(io, 0x0a, yazma);
	}
	k7_log(io, "a1 geri: panel 0x0a = %d (0x%02x) %s", *pm, *pm < 0 ? 0 : *pm,
	       *pm == K7B_PANEL_NORMAL ? "UYANDI" : "UYANMADI");
	if (r)
		return r;
	return *pm == K7B_PANEL_NORMAL ? 0 : -41;
}

/* ---- d: tazeleme adımı: LDI vfp + DSI VFP; geri okuma 100 ms (>= 4 kare) sonra ---- */
static inline int k7b_vfp_yaz(const struct k7_io *io, u32 vfp, unsigned int *yazma)
{
	u32 gl, gd;

	if (!k7b_vfp_izinli(vfp))
		return -50;
	if (io->wr(io->ctx, K7B_LDI_VRT0, K7B_VRT0(vfp)))
		return -51;
	(*yazma)++;
	if (io->wr(io->ctx, K7B_DSI_VFP, vfp))
		return -52;
	(*yazma)++;
	io->bekle(io->ctx, 100);
	gl = io->rd(io->ctx, K7B_LDI_VRT0);
	gd = io->rd(io->ctx, K7B_DSI_VFP) & 0x3ff;
	k7_log(io, "YAZMA %u-%u: LDI VRT_CTRL0 <- 0x%08x geri 0x%08x %s; DSI VFP <- %u geri %u %s (%u,%02u Hz)", *yazma - 1,
	       *yazma, K7B_VRT0(vfp), gl, gl == K7B_VRT0(vfp) ? "AYNI" : "TUTMADI", vfp, gd, gd == vfp ? "AYNI" : "TUTMADI",
	       K7B_MHZ_X100(vfp) / 100, K7B_MHZ_X100(vfp) % 100);
	return (gl == K7B_VRT0(vfp) && gd == vfp) ? 0 : -53;
}

/* ---- tablo deneyleri (b, c): mutex içinde tablo yazmaları -> RCH6 flush -> mutex bırak; geri okuma kare sonrası ---- */
/* tablonun cihazdaki değerleri beklenen (eski ya da yeni) durumda mı: 0 = hepsi */
static inline int k7b_tablo_denetle(const struct k7_io *io, const struct k7b_yd *t, int n, int yeni)
{
	int i, kac = 0;

	for (i = 0; i < n; i++) {
		u32 g = io->rd(io->ctx, t[i].of), b = yeni ? t[i].yeni : t[i].eski;

		if (g != b) {
			k7_log(io, "denetim: 0x%05x = 0x%08x, beklenen 0x%08x (%s) TUTMADI", t[i].of, g, b, yeni ? "yeni" : "eski");
			kac++;
		}
	}
	return kac;
}

static inline int k7b_tablo_yaz(const struct k7_io *io, const struct k7b_yd *t, int n, int yeni, int ov_flush,
				unsigned int *yazma)
{
	u32 g;
	int i, hata = 0;

	if (yeni && k7b_tablo_denetle(io, t, n, 0))
		return -59;	/* önyükleyici değerleri beklenenden farklı: yazma YOK */
	if (io->rd(io->ctx, K7_CTL0_MUTEX) & 1)
		return -60;
	if (io->wr(io->ctx, K7_CTL0_MUTEX, 1))
		return -61;
	(*yazma)++;
	if (!(io->rd(io->ctx, K7_CTL0_MUTEX) & 1)) {
		hata = -62;
		goto birak;
	}
	for (i = 0; i < n; i++) {
		if (io->wr(io->ctx, t[i].of, yeni ? t[i].yeni : t[i].eski)) {
			hata = -63;
			goto birak;
		}
		(*yazma)++;
	}
	if (ov_flush) {
		if (io->wr(io->ctx, K7B_OV0_FLUSH_EN, 0xf)) {
			hata = -64;
			goto birak;
		}
		(*yazma)++;
	}
	if (io->wr(io->ctx, K7_RCH6_FLUSH_EN, 1)) {
		hata = -64;
		goto birak;
	}
	(*yazma)++;
birak:
	if (io->wr(io->ctx, K7_CTL0_MUTEX, 0))
		return -65;
	(*yazma)++;
	if (io->rd(io->ctx, K7_CTL0_MUTEX) & 1)
		return -66;
	if (hata)
		return hata;
	io->bekle(io->ctx, K7_BEKLE_MS);
	for (i = 0; i < n; i++) {
		g = io->rd(io->ctx, t[i].of);
		k7_log(io, "tablo[%d] 0x%05x <- 0x%08x; geri (kare sonrasi) 0x%08x %s", i, t[i].of, yeni ? t[i].yeni : t[i].eski,
		       g, g == (yeni ? t[i].yeni : t[i].eski) ? "AYNI" : "TUTMADI");
		if (g != (yeni ? t[i].yeni : t[i].eski))
			hata = -67;
	}
	return hata;
}

/* ---- ölçüm istatistiği (mA tamsayı örnekler) ---- */
struct k7b_ist {
	int n;
	long long top, kare;
	int vbat_ilk, vbat_son;
};

static inline void k7b_ist_ekle(struct k7b_ist *s, int ma, int vbat)
{
	if (!s->n)
		s->vbat_ilk = vbat;
	s->vbat_son = vbat;
	s->n++;
	s->top += ma;
	s->kare += (long long)ma * ma;
}

/* ortalama x10 ve standart sapma x10 (tamsayı; karekök Newton) */
static inline void k7b_ist_sonuc(const struct k7b_ist *s, long *ort10, long *sd10)
{
	long long v, x, y;

	*ort10 = *sd10 = 0;
	if (s->n <= 0)
		return;
	*ort10 = (long)(s->top * 10 / s->n);
	v = (s->kare * 100 - s->top * s->top * 100 / s->n) / (s->n > 1 ? s->n - 1 : 1);
	if (v <= 0)
		return;
	x = v;
	y = (x + 1) / 2;
	while (y < x) {
		x = y;
		y = (x + v / x) / 2;
	}
	*sd10 = (long)x;
}

/* şarj penceresi algısı (G45 ölçüm düzeni: ACL'de ibat farkı = sistem farkı): ibat <= -25 mA üç ardışık örnek, öncesinde
 * en az 5 örnek ibat > -12 (dinlenme). Dönüş 1 = pencere yeni başladı. */
struct k7b_pencere { int dinlenik, sarj; };

static inline int k7b_pencere_adim(struct k7b_pencere *p, int ibat)
{
	if (ibat > -12) {
		p->dinlenik++;
		p->sarj = 0;
		return 0;
	}
	if (ibat <= -25) {
		if (p->dinlenik >= 5 && ++p->sarj >= 3) {
			p->dinlenik = 0;
			p->sarj = 0;
			return 1;
		}
		return 0;
	}
	p->sarj = 0;
	return 0;
}

#endif
