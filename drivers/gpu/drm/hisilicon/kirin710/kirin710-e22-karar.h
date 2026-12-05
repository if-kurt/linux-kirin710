/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G86 E2-2: Kirin 710 DSS devralma — saf karar mantığı (çekirdek + kullanıcı alanı birimi).
 *
 * Önyükleyici hattı: RCH6/D2 -> OV0 katman 0 -> CTL0 -> DBUF0 -> LDI0 -> DSI0 (video). Tek değişiklik D2 tarama adresi.
 * Yazma dizisi = 4.9 mutex yolunun (hisi_overlay_online.c:712-838, cmdlist kapalıyken) adres alt kümesi:
 *   MCTL_CTL0 MUTEX <- 1 (hisi_dss_mctl_mutex_lock, hisi_overlay_utils.c:4026)
 *   D2 DMA_DATA_ADDR0 <- adres (hisi_dss_rdma_set_reg, :1758; 32 bit fiziksel bayt adresi, DMA_ADDR_ALIGN 16)
 *   MCTL_SYS RCH6_FLUSH_EN <- 1 (hisi_dss_mctl_sys_ch_set_reg, :4005; chn_flush_en b0 = 1, :4191)
 *   MCTL_CTL0 MUTEX <- 0 (hisi_dss_mctl_mutex_unlock, :4045)
 * 4.9'un ardından yaptığı single_frame_update (LDI_CTRL b0 <- 1) YAPILMAZ: video kipinde LDI_CTRL b0 zaten 1 (G85
 * okuması 0xec1) ve G86 kuralı LDI'ye yazmayı yasaklar. Beyaz liste yalnız bu üç ofset ve iki adres değeri.
 */
#ifndef KIRIN710_E22_KARAR_H
#define KIRIN710_E22_KARAR_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/kernel.h>
#else
#include <stdint.h>
#include <stdio.h>
typedef uint32_t u32;
typedef uint64_t u64;
#endif

/* önyükleyici / simplefb tamponu ve geometri (G85 cihaz okuması; ana hat DTB framebuffer@18c00000) */
#define K7_FB_ADRES		0x18c00000u
#define K7_GEN			1080u
#define K7_YUK			2312u
#define K7_STRIDE		4320u
#define K7_BOY			(K7_STRIDE * K7_YUK)	/* 0x986700 */
#define K7_HIZA			16u			/* DMA_ADDR_ALIGN = 128 bit (soc_dss_interface.h:1375) */
#define K7_TAMPON_OFSET		0x1000000u		/* logo-buffer (48 MB, no-map) içinde 16 MB: simplefb'nin 9,5 MB'ının ötesi */

/* DSS tabanına göre ofsetler (soc_dss_interface.h: MCTL_SYS 0x10000, CTL0 0x10800, D2 DMA 0x50000, LDI0 0x7d000) */
#define K7_CTL0_EN		0x10800u	/* MCTL_CTL_EN */
#define K7_CTL0_MUTEX		0x10804u	/* MCTL_CTL_MUTEX (yazılır) */
#define K7_CTL0_MUTEX_RCH6	0x10848u	/* MCTL_CTL_MUTEX_RCH6 */
#define K7_CTL0_STATUS		0x10868u	/* MCTL_CTL_STATUS (4.9 okur) */
#define K7_RCH6_FLUSH_EN	0x10118u	/* MCTL_RCH6_FLUSH_EN (yazılır) */
#define K7_RCH6_OV_OEN		0x10178u	/* MCTL_RCH6_OV_OEN */
#define K7_D2_CTRL		0x5001cu	/* DMA_CTRL */
#define K7_D2_ADDR0		0x50060u	/* DMA_DATA_ADDR0 (yazılır) */
#define K7_D2_STRIDE0		0x50064u	/* DMA_STRIDE0 (16 B birim) */
#define K7_D2_DFC_SIZE		0x50100u	/* DFC_DISP_SIZE */
#define K7_D2_DFC_FMT		0x5010cu	/* DFC_DISP_FMT */
#define K7_LDI0_CTRL		0x7d024u	/* LDI_CTRL */
#define K7_LDI0_INTS		0x7d248u	/* LDI_CPU_ITF_INTS: ham, yazmayla silinir (silinmez: okunur) */
#define K7_BIT_UNFLOW		(1u << 2)	/* BIT_LDI_UNFLOW (soc_dss_interface.h:418) */
#define K7_BEKLE_MS		50u		/* 60 Hz'te 3 kare */

/* Tampon adresi: hizalı, 32 bit, ayrılmış bölgenin içinde, simplefb tamponuyla çakışmıyor */
static inline int k7_tampon_ok(u64 rbase, u64 rboy, u64 adr, u64 boy)
{
	if (!boy || (adr & (K7_HIZA - 1)) || (adr & 0xfff))
		return 0;
	if (adr < rbase || adr + boy > rbase + rboy || adr + boy > 0x100000000ull)
		return 0;
	if (adr < (u64)K7_FB_ADRES + K7_BOY && adr + boy > K7_FB_ADRES)
		return 0;
	return 1;
}

/* devralınan hat önyükleyicinin bıraktığıyla BİREBİR mi (yalnız adres değişecek) */
struct k7_durum {
	u32 ctl0_en, mutex, mutex_rch6, status, flush, oen, ctrl, addr, stride, dfc_size, dfc_fmt, ldi_ctrl, ints;
};

static inline const char *k7_geometri_neden(const struct k7_durum *d, u32 tampon)
{
	if (d->ctl0_en != 1)
		return "ctl0_en";
	if (d->mutex_rch6 != 1)
		return "ctl0_mutex_rch6";
	if (!d->oen)
		return "rch6_ov_oen";
	if ((d->stride & 0xfffff) * 16u != K7_STRIDE)
		return "stride";
	if (d->dfc_size != (((K7_GEN - 1) << 16) | (K7_YUK - 1)))
		return "dfc_size";
	if (d->dfc_fmt != 0xc)
		return "dfc_fmt";
	if (!(d->ldi_ctrl & 1))
		return "ldi_en";
	if (d->addr != K7_FB_ADRES && d->addr != tampon)
		return "addr";
	return NULL;
}

/* Yazma beyaz listesi: üç ofset, sabit değerler */
static inline int k7_yazma_izinli(u32 of, u32 val, u32 tampon)
{
	switch (of) {
	case K7_CTL0_MUTEX:
		return val == 0 || val == 1;
	case K7_RCH6_FLUSH_EN:
		return val == 1;
	case K7_D2_ADDR0:
		return val == K7_FB_ADRES || (tampon && val == tampon);
	}
	return 0;
}

struct k7_io {
	void *ctx;
	u32 (*rd)(void *ctx, u32 of);
	int (*wr)(void *ctx, u32 of, u32 val);	/* tek yazma yeri; beyaz liste orada da denetlenir */
	void (*bekle)(void *ctx, unsigned int ms);
	void (*log)(void *ctx, const char *s);
};

#define K7_LOGN 200
#define k7_log(io, ...) do { char _s[K7_LOGN]; snprintf(_s, sizeof(_s), __VA_ARGS__); (io)->log((io)->ctx, _s); } while (0)

/* mutex al -> ADDR0 -> FLUSH -> mutex bırak; her yazma geri okunur. 0 = tamam. Kilit alındıysa her yolda bırakılır. */
static inline int k7_adres_yaz(const struct k7_io *io, u32 hedef, u32 tampon, unsigned int *yazma)
{
	u32 g;
	int hata = 0;

	if (!k7_yazma_izinli(K7_D2_ADDR0, hedef, tampon))
		return -1;
	if (io->rd(io->ctx, K7_CTL0_MUTEX) & 1) {
		k7_log(io, "DUR: CTL0 mutex zaten tutulu; yazma yok");
		return -2;
	}
	if (io->wr(io->ctx, K7_CTL0_MUTEX, 1))
		return -3;
	(*yazma)++;
	g = io->rd(io->ctx, K7_CTL0_MUTEX);
	k7_log(io, "YAZMA %u: CTL0 MUTEX <- 1; geri 0x%x %s", *yazma, g, (g & 1) ? "AYNI" : "TUTMADI");
	if (!(g & 1)) {
		hata = -4;
		goto birak;
	}
	if (io->wr(io->ctx, K7_D2_ADDR0, hedef)) {
		hata = -5;
		goto birak;
	}
	(*yazma)++;
	g = io->rd(io->ctx, K7_D2_ADDR0);
	k7_log(io, "YAZMA %u: D2 ADDR0 <- 0x%08x; geri (hemen) 0x%08x", *yazma, hedef, g);
	if (io->wr(io->ctx, K7_RCH6_FLUSH_EN, 1)) {
		hata = -6;
		goto birak;
	}
	(*yazma)++;
	k7_log(io, "YAZMA %u: RCH6_FLUSH_EN <- 1; geri 0x%x", *yazma, io->rd(io->ctx, K7_RCH6_FLUSH_EN));
birak:
	if (io->wr(io->ctx, K7_CTL0_MUTEX, 0))
		return -7;
	(*yazma)++;
	g = io->rd(io->ctx, K7_CTL0_MUTEX);
	k7_log(io, "YAZMA %u: CTL0 MUTEX <- 0; geri 0x%x %s", *yazma, g, (g & 1) ? "TUTMADI" : "AYNI");
	if (g & 1)
		return -8;
	return hata;
}

struct k7_olcum {
	u32 ints_once, ints_sonra, st_once, st_sonra, addr_sonra;
};

/* hedef adrese geç ve doğrula: ADDR0 kare sonrası = hedef, underflow biti yeni yükselmedi */
static inline int k7_gec(const struct k7_io *io, u32 hedef, u32 tampon, unsigned int *yazma, struct k7_olcum *m)
{
	int r;

	m->ints_once = io->rd(io->ctx, K7_LDI0_INTS);
	m->st_once = io->rd(io->ctx, K7_CTL0_STATUS);
	r = k7_adres_yaz(io, hedef, tampon, yazma);
	io->bekle(io->ctx, K7_BEKLE_MS);
	m->addr_sonra = io->rd(io->ctx, K7_D2_ADDR0);
	m->ints_sonra = io->rd(io->ctx, K7_LDI0_INTS);
	m->st_sonra = io->rd(io->ctx, K7_CTL0_STATUS);
	k7_log(io, "olcum hedef=0x%08x: ADDR0 %ums sonra 0x%08x %s; LDI INTS 0x%08x -> 0x%08x (unflow b2 %u -> %u); CTL0 STATUS 0x%x -> 0x%x",
	       hedef, K7_BEKLE_MS, m->addr_sonra, m->addr_sonra == hedef ? "AYNI" : "TUTMADI", m->ints_once, m->ints_sonra,
	       !!(m->ints_once & K7_BIT_UNFLOW), !!(m->ints_sonra & K7_BIT_UNFLOW), m->st_once, m->st_sonra);
	if (r)
		return r;
	if (m->addr_sonra != hedef)
		return -10;
	if ((m->ints_sonra & K7_BIT_UNFLOW) && !(m->ints_once & K7_BIT_UNFLOW))
		return -11;
	return 0;
}

/* ÇEVİR: tampon adresine; hata -> otomatik geri çevirme. Dönüş: 0 tamam, <0 hata (geri çevirme sonucu *geri_r'de). */
static inline int k7_cevir(const struct k7_io *io, u32 tampon, unsigned int *yazma, struct k7_olcum *m, int *geri_r)
{
	struct k7_olcum mg;
	int r;

	*geri_r = 0;
	r = k7_gec(io, tampon, tampon, yazma, m);
	if (!r)
		return 0;
	k7_log(io, "CEVIR HATA %d -> otomatik GERI CEVIR (0x%08x)", r, K7_FB_ADRES);
	*geri_r = k7_gec(io, K7_FB_ADRES, tampon, yazma, &mg);
	k7_log(io, "otomatik geri cevirme %s (%d)", *geri_r ? "BASARISIZ" : "tamam", *geri_r);
	return r;
}

static inline int k7_geri(const struct k7_io *io, u32 tampon, unsigned int *yazma, struct k7_olcum *m)
{
	return k7_gec(io, K7_FB_ADRES, tampon, yazma, m);
}

#endif
