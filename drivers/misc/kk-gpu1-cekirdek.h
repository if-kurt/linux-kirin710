/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G64 GPU-1: Mali-G51 guc + yalniz GPU_ID okuma (saf C cekirdek).
 *
 * Bu baslik kernel'den bagimsizdir (yalniz ops yapisi uzerinden donanima erisir); birim testi
 * (work/g64/gpu1/birim) ayni dosyayi KK_GPU1_BIRIM tanimli olarak derler.
 * Her yazma 4.9 kaynagindaki siraya/degere uyar (work/g64/gpu1/TABLO.md); 4.9'da olmayan yazma yok.
 *
 * Akis: S0 okuma -> (S5 kisayol) -> S6 IPC enable (mailbox-14, MANUAL_ACK) -> S7 ack -> S7b durum
 *       -> kapi -> S8 GPU_ID (tek okuma) -> S9 IPC disable (yalniz IPC gonderildiyse, tam bir kez) -> S9b durum.
 */
#ifndef KK_GPU1_CEKIRDEK_H
#define KK_GPU1_CEKIRDEK_H

#ifndef KK_GPU1_BIRIM
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/types.h>
#endif

/* 4.9 hisi_mailbox_dev.c yazmac duzeni (kanal c) */
#define KK_G1_MB_SRC(c)		(((c) << 6) + 0x00)
#define KK_G1_MB_DSET(c)	(((c) << 6) + 0x04)
#define KK_G1_MB_MODE(c)	(((c) << 6) + 0x10)
#define KK_G1_MB_IMASK(c)	(((c) << 6) + 0x14)
#define KK_G1_MB_ICLR(c)	(((c) << 6) + 0x18)
#define KK_G1_MB_SEND(c)	(((c) << 6) + 0x1C)
#define KK_G1_MB_DATA(c, i)	(((c) << 6) + 0x20 + ((i) << 2))
#define KK_G1_MB_LOCK		0xA00
#define KK_G1_MB_IDLE		BIT(4)
#define KK_G1_MB_DEST		BIT(6)
#define KK_G1_MB_ACK		BIT(7)
#define KK_G1_MB_AUTO_ACK	BIT(0)
#define KK_G1_KANAL		14	/* DT mailbox-14: tx, src_bit 1 (AP), des_bit 3 (LPM3), capability 8 */
#define KK_G1_SRC		1
#define KK_G1_DES		3
#define KK_G1_KAPASITE		8
#define KK_G1_GIC_1		0
#define KK_G1_GIC_2		1
#define KK_G1_ACK_MS		300	/* DT timeout 0x12c */
#define KK_G1_MSG_ENABLE	0x30004	/* ip@9 enable {0x30004,0} */
#define KK_G1_MSG_DISABLE	0x30104	/* ip@9 disable {0x30104,0} */

/* crgctrl (0xfff35000) durum yazmaclari (yalniz okuma) */
#define KK_G1_CRG_PERSTAT3	0x03C
#define KK_G1_CRG_PERRSTSTAT3	0x08C
#define KK_G1_CRG_ISOSTAT	0x14C
#define KK_G1_CRG_PERPWRACK	0x15C
#define KK_G1_PM_HV_SONUC	0x2DC	/* pmctrl (0xfff31000), yalniz gunluk */
#define KK_G1_CLK_MASKE		0x00000038	/* b3 aclk_g3d_cfg, b4 clk_g3dmt, b5 aclk_g3d: 1 = acik */
#define KK_G1_RST_MASKE		0x007c001c	/* 1 = reset altinda */
#define KK_G1_ISO_BIT		BIT(5)		/* g3d_iso_en: 1 = izole */
#define KK_G1_ACK_MASKE		0x01F000C0	/* b6,b7, b20-b25 (g3dshpwrack): 1 = guc var (polarite varsayimi) */
#define KK_G1_ACK_BILGI_BIT	BIT(26)		/* g3dcg0en: yalniz gunluk */
#define KK_G1_GPU_ID_URUN	0x7090		/* Mali-G51 (tSIx): GPU_ID >> 16 */
#define KK_G1_GPU_ID_R1P1	0x70901010

struct kk_gpu1_ops {
	u32 (*mb_oku)(void *c, u32 off);
	void (*mb_yaz)(void *c, u32 v, u32 off);
	int (*crg_oku)(void *c, u32 off, u32 *v);
	int (*pm_oku)(void *c, u32 off, u32 *v);
	int (*gpu_id_oku)(void *c, u32 *v);	/* GPU MMIO: yalniz cekirdekteki kapidan sonra, ofset 0 */
	void (*us)(void *c, unsigned int n);	/* kisa bekleme (udelay) */
	void (*ms)(void *c, unsigned int n);	/* uyku (usleep_range) */
	void (*log)(void *c, const char *fmt, ...);
};

struct kk_gpu1_dur {
	u32 clk, rst, iso, ack, frek;	/* ham yazmac degerleri (frek = PMCTRL 0x2DC) */
	int gecerli;
};

struct kk_gpu1 {
	const struct kk_gpu1_ops *op;
	void *c;
	u32 unlock;
	/* sonuc/sayaclar */
	int bitti;		/* dene() tamamlandi */
	int rc;			/* 0 = GPU_ID beklenen, <0 = dur nedeni */
	const char *neden;
	int kisayol;		/* S5: IPC gonderilmedi */
	int gond[2];		/* [0] enable, [1] disable: SEND yazildi mi (0/1) */
	int ipc_ack[2];		/* 1 = beklenen ack alindi */
	u32 ack_e[KK_G1_KAPASITE], ack_d[KK_G1_KAPASITE];
	int kapi;		/* GPU MMIO kapisi acik */
	int mmio_n;		/* gpu_id_oku cagri sayisi */
	int mmio_ihlal;	/* kapi kapaliyken denenen okuma */
	u32 gpu_id;
	int gpu_id_gecerli;
	int dondu;		/* S9b: durum S0'a dondu */
	struct kk_gpu1_dur s0, s7b, s9b;
};

#define KK_G1_LOG(g, ...) ((g)->op->log((g)->c, __VA_ARGS__))

static inline u32 kk_g1_r(struct kk_gpu1 *g, u32 off) { return g->op->mb_oku(g->c, off); }
static inline void kk_g1_w(struct kk_gpu1 *g, u32 v, u32 off) { g->op->mb_yaz(g->c, v, off); }

/* ---------------- S0 / S7b / S9b: yalniz okuma ---------------- */

static int kk_g1_durum_oku(struct kk_gpu1 *g, struct kk_gpu1_dur *d)
{
	int r;

	d->gecerli = 0;
	r = g->op->crg_oku(g->c, KK_G1_CRG_PERSTAT3, &d->clk);
	if (!r)
		r = g->op->crg_oku(g->c, KK_G1_CRG_PERRSTSTAT3, &d->rst);
	if (!r)
		r = g->op->crg_oku(g->c, KK_G1_CRG_ISOSTAT, &d->iso);
	if (!r)
		r = g->op->crg_oku(g->c, KK_G1_CRG_PERPWRACK, &d->ack);
	if (r)
		return r;
	if (g->op->pm_oku(g->c, KK_G1_PM_HV_SONUC, &d->frek))
		d->frek = 0;	/* yalniz gunluk; karara girmez */
	d->gecerli = 1;
	return 0;
}

/* guc/saat/izolasyon/reset hepsi "guclu" mu */
static int kk_g1_guclu(const struct kk_gpu1_dur *d)
{
	return d->gecerli &&
	       !(d->iso & KK_G1_ISO_BIT) &&
	       !(d->rst & KK_G1_RST_MASKE) &&
	       (d->clk & KK_G1_CLK_MASKE) == KK_G1_CLK_MASKE &&
	       (d->ack & KK_G1_ACK_MASKE) == KK_G1_ACK_MASKE;
}

/* S9b karsilastirmasi: karar bitleri S0'la ayni mi */
static int kk_g1_ayni(const struct kk_gpu1_dur *a, const struct kk_gpu1_dur *b)
{
	return a->gecerli && b->gecerli &&
	       (a->clk & KK_G1_CLK_MASKE) == (b->clk & KK_G1_CLK_MASKE) &&
	       (a->rst & KK_G1_RST_MASKE) == (b->rst & KK_G1_RST_MASKE) &&
	       (a->iso & KK_G1_ISO_BIT) == (b->iso & KK_G1_ISO_BIT) &&
	       (a->ack & KK_G1_ACK_MASKE) == (b->ack & KK_G1_ACK_MASKE);
}

static void kk_g1_durum_yaz(struct kk_gpu1 *g, const char *e, const struct kk_gpu1_dur *d)
{
	KK_G1_LOG(g, "kk: gpu: %s: PERSTAT3&0x38=0x%02x PERRSTSTAT3&0x7c001c=0x%08x ISOSTAT.b5=%u PERPWRACK=0x%08x (maske 0x%08x, g3dcg0en=%u) pmctrl2dc[23:16]=0x%02x guclu=%d\n",
		  e, d->clk & KK_G1_CLK_MASKE, d->rst & KK_G1_RST_MASKE, !!(d->iso & KK_G1_ISO_BIT),
		  d->ack, d->ack & KK_G1_ACK_MASKE, !!(d->ack & KK_G1_ACK_BILGI_BIT),
		  (d->frek >> 16) & 0xff, kk_g1_guclu(d));
}

/* ---------------- mailbox-14 senkron IPC (4.9 hisi_mailbox_dev.c, MANUAL_ACK) ---------------- */

/* hisi_mdev_release / refresh: imask_all + set_src */
static void kk_g1_birak(struct kk_gpu1 *g)
{
	kk_g1_w(g, ~0U, KK_G1_MB_IMASK(KK_G1_KANAL));
	kk_g1_w(g, BIT(KK_G1_SRC), KK_G1_MB_SRC(KK_G1_KANAL));
}

/* hisi_mdev_ensure_channel */
static void kk_g1_kanal_hazirla(struct kk_gpu1 *g)
{
	int t, dongu = 300 / 5 + 1000;

	if (kk_g1_r(g, KK_G1_MB_MODE(KK_G1_KANAL)) & KK_G1_MB_IDLE)
		return;
	if (!(kk_g1_r(g, KK_G1_MB_MODE(KK_G1_KANAL)) & KK_G1_MB_ACK)) {
		for (t = 0; t < dongu; t++) {
			if (t < 1000)
				g->op->us(g->c, 5);
			else
				g->op->ms(g->c, 4);
			if (kk_g1_r(g, KK_G1_MB_MODE(KK_G1_KANAL)) & KK_G1_MB_ACK)
				break;
		}
		if (t == dongu)
			KK_G1_LOG(g, "kk: gpu: mailbox-14 ACK beklenirken zaman asimi (mode=0x%08x); 4.9 gibi birakiliyor\n",
				  kk_g1_r(g, KK_G1_MB_MODE(KK_G1_KANAL)));
	}
	kk_g1_birak(g);
}

/* hisi_mdev_unlock: en fazla 3 deneme */
static int kk_g1_kilit_ac(struct kk_gpu1 *g)
{
	int r = 3;

	do {
		kk_g1_w(g, g->unlock, KK_G1_MB_LOCK);
		if (kk_g1_r(g, KK_G1_MB_LOCK) == 0)
			return 0;
		g->op->us(g->c, 10);
	} while (--r);
	return -ENODEV;
}

/* hisi_mdev_occupy: en fazla 10 deneme */
static int kk_g1_isgal(struct kk_gpu1 *g)
{
	int r = 10;

	do {
		if (!(kk_g1_r(g, KK_G1_MB_MODE(KK_G1_KANAL)) & KK_G1_MB_IDLE)) {
			g->op->us(g->c, 1);
		} else {
			kk_g1_w(g, BIT(KK_G1_SRC), KK_G1_MB_SRC(KK_G1_KANAL));
			if (kk_g1_r(g, KK_G1_MB_SRC(KK_G1_KANAL)) & BIT(KK_G1_SRC))
				return 0;
		}
	} while (--r);
	return -ENODEV;
}

/*
 * Bir senkron IPC: hisi_mdev_send_msg + hisi_mailbox send_sync. m0 = mesaj, m1 = 0.
 * Donus: 0 ack tamam; -EBUSY gonderilmedi (kilit/isgal); -ETIMEDOUT gonderildi, ack yok (tekrar yok);
 *        -EPROTO gonderildi, ack hatali. gond[idx] SEND yazilinca 1 olur.
 */
static int kk_g1_ipc(struct kk_gpu1 *g, int idx, u32 m0, u32 *ack)
{
	u32 imask, todo, st;
	int i, t;

	kk_g1_kanal_hazirla(g);
	if (kk_g1_kilit_ac(g)) {
		KK_G1_LOG(g, "kk: gpu: IPC kilidi acilamadi; gonderilmedi\n");
		return -EBUSY;
	}
	if (kk_g1_isgal(g)) {
		KK_G1_LOG(g, "kk: gpu: IPC kanali isgal edilemedi; gonderilmedi\n");
		return -EBUSY;
	}
	/* hisi_mdev_hw_send (MANUAL_ACK: MODE <- 0) */
	kk_g1_w(g, ~0U, KK_G1_MB_IMASK(KK_G1_KANAL));
	kk_g1_w(g, kk_g1_r(g, KK_G1_MB_IMASK(KK_G1_KANAL)) & ~(BIT(KK_G1_SRC) | BIT(KK_G1_DES)), KK_G1_MB_IMASK(KK_G1_KANAL));
	kk_g1_w(g, BIT(KK_G1_DES), KK_G1_MB_DSET(KK_G1_KANAL));
	kk_g1_w(g, 0, KK_G1_MB_MODE(KK_G1_KANAL));
	kk_g1_w(g, m0, KK_G1_MB_DATA(KK_G1_KANAL, 0));
	kk_g1_w(g, 0, KK_G1_MB_DATA(KK_G1_KANAL, 1));
	kk_g1_w(g, BIT(KK_G1_SRC), KK_G1_MB_SEND(KK_G1_KANAL));
	g->gond[idx] = 1;

	/* ack: MODE bit7 yoklamasi, en cok 300 ms, tekrar yok */
	for (t = 0; t < KK_G1_ACK_MS; t++) {
		if (kk_g1_r(g, KK_G1_MB_MODE(KK_G1_KANAL)) & KK_G1_MB_ACK)
			break;
		g->op->ms(g->c, 1);
	}
	if (t == KK_G1_ACK_MS && !(kk_g1_r(g, KK_G1_MB_MODE(KK_G1_KANAL)) & KK_G1_MB_ACK)) {
		KK_G1_LOG(g, "kk: gpu: ACK yok (300 ms; mode=0x%08x); tekrar yok\n", kk_g1_r(g, KK_G1_MB_MODE(KK_G1_KANAL)));
		kk_g1_birak(g);
		return -ETIMEDOUT;
	}
	/* hisi_mdev_receive_msg + hisi_mdev_clr_irq_and_ack */
	for (i = 0; i < KK_G1_KAPASITE; i++)
		ack[i] = kk_g1_r(g, KK_G1_MB_DATA(KK_G1_KANAL, i));
	for (i = 0; i < KK_G1_KAPASITE; i++)
		kk_g1_w(g, 0, KK_G1_MB_DATA(KK_G1_KANAL, i));
	imask = kk_g1_r(g, KK_G1_MB_IMASK(KK_G1_KANAL));
	todo = (BIT(KK_G1_GIC_1) | BIT(KK_G1_GIC_2)) & ~imask;
	kk_g1_w(g, todo, KK_G1_MB_ICLR(KK_G1_KANAL));
	st = kk_g1_r(g, KK_G1_MB_MODE(KK_G1_KANAL));
	if ((st & KK_G1_MB_DEST) && !(st & KK_G1_MB_AUTO_ACK))
		kk_g1_w(g, todo, KK_G1_MB_SEND(KK_G1_KANAL));
	kk_g1_birak(g);	/* hisi_mdev_refresh */
	KK_G1_LOG(g, "kk: gpu: IPC %s ack: %08x %08x\n", idx ? "disable" : "enable", ack[0], ack[1]);
	if (ack[0] != m0 || (ack[1] >> 24) != 0) {
		KK_G1_LOG(g, "kk: gpu: ack hatali (beklenen %08x, ack[1]>>24 sifir)\n", m0);
		return -EPROTO;
	}
	g->ipc_ack[idx] = 1;
	return 0;
}

/* ---------------- GPU MMIO kapisi ---------------- */

static int kk_g1_gpu_id(struct kk_gpu1 *g)
{
	int r;

	if (!g->kapi) {
		g->mmio_ihlal++;
		return -EACCES;
	}
	g->mmio_n++;
	r = g->op->gpu_id_oku(g->c, &g->gpu_id);
	if (!r)
		g->gpu_id_gecerli = 1;
	return r;
}

/* ---------------- S9: kapatma (yalniz enable SEND yazildiysa, tam bir kez) ---------------- */

static void kk_g1_kapat(struct kk_gpu1 *g)
{
	int r, t;

	g->kapi = 0;
	if (g->gond[0] && !g->gond[1]) {
		r = kk_g1_ipc(g, 1, KK_G1_MSG_DISABLE, g->ack_d);
		KK_G1_LOG(g, "kk: gpu: S9 disable gonderildi rc=%d\n", r);
	} else if (g->kisayol) {
		KK_G1_LOG(g, "kk: gpu: S9 atlandi: enable gonderilmedi (S5 kisayol)\n");
	} else {
		KK_G1_LOG(g, "kk: gpu: S9 atlandi: IPC gonderilmedi\n");
	}
	/* S9b: durum S0'a dondu mu (<= 200 ms, 5 ms adim; yalniz okuma) */
	for (t = 0; t < 40; t++) {
		if (!kk_g1_durum_oku(g, &g->s9b) && kk_g1_ayni(&g->s0, &g->s9b))
			break;
		g->op->ms(g->c, 5);
	}
	g->dondu = kk_g1_ayni(&g->s0, &g->s9b);
	kk_g1_durum_yaz(g, "S9b kapatma sonrasi", &g->s9b);
	KK_G1_LOG(g, "kk: gpu: S9b: S0'a %s\n", g->dondu ? "dondu" : "DONMEDI");
}

static void kk_g1_dur(struct kk_gpu1 *g, int rc, const char *neden)
{
	g->rc = rc;
	g->neden = neden;
	KK_G1_LOG(g, "kk: gpu: DUR: %s (rc=%d)\n", neden, rc);
}

/*
 * Tek atis. Donus: 0 = GPU_ID beklenen urun; <0 dur nedeni (g->neden). Kapatma her cikista (IPC gonderildiyse).
 */
static int kk_g1_dene(struct kk_gpu1 *g)
{
	int r, t;

	g->bitti = 0;
	g->rc = 0;
	g->neden = "";
	/* S0 */
	r = kk_g1_durum_oku(g, &g->s0);
	if (r) {
		kk_g1_dur(g, r, "S0 CRG okunamadi");
		goto son;
	}
	kk_g1_durum_yaz(g, "S0 baslangic", &g->s0);
	if (kk_g1_guclu(&g->s0)) {
		/* S5 (B2): zaten guclu; IPC gonderilmez, kapatma da yok */
		g->kisayol = 1;
		KK_G1_LOG(g, "kk: gpu: S5: baslangic zaten guclu; IPC yok\n");
	} else {
		/* S6 + S7 */
		r = kk_g1_ipc(g, 0, KK_G1_MSG_ENABLE, g->ack_e);
		if (r == -EBUSY) {
			kk_g1_dur(g, r, "IPC gonderilemedi");
			goto son;
		}
		if (r == -ETIMEDOUT) {
			kk_g1_dur(g, r, "ack yok");
			goto kapat;
		}
		if (r) {
			kk_g1_dur(g, r, "ack hatali");
			goto kapat;
		}
		/* S7b: <= 50 ms, 1 ms adim, yalniz okuma */
		for (t = 0; t < 50; t++) {
			if (!kk_g1_durum_oku(g, &g->s7b) && kk_g1_guclu(&g->s7b))
				break;
			g->op->ms(g->c, 1);
		}
		kk_g1_durum_yaz(g, "S7b ack sonrasi", &g->s7b);
		if (!kk_g1_guclu(&g->s7b)) {
			kk_g1_dur(g, -EIO, "S7b beklenmedik (saat/izolasyon/reset/guc onayi guclu degil)");
			goto kapat;
		}
	}
	/* S8: kapi + tek GPU_ID okumasi */
	g->kapi = 1;
	r = kk_g1_gpu_id(g);
	g->kapi = 0;
	if (r) {
		kk_g1_dur(g, r, "GPU_ID okunamadi");
		goto kapat;
	}
	KK_G1_LOG(g, "kk: gpu: S8 GPU_ID=0x%08x urun=0x%04x (beklenen 0x%04x, r1p1=0x%08x)\n",
		  g->gpu_id, g->gpu_id >> 16, KK_G1_GPU_ID_URUN, KK_G1_GPU_ID_R1P1);
	if ((g->gpu_id >> 16) != KK_G1_GPU_ID_URUN) {
		kk_g1_dur(g, -ENODEV, "GPU_ID beklenmedik urun");
		goto kapat;
	}
	KK_G1_LOG(g, "kk: gpu: GPU_ID beklenen (Mali-G51 / tSIx)\n");
kapat:
	kk_g1_kapat(g);
son:
	g->bitti = 1;
	KK_G1_LOG(g, "kk: gpu: BITTI rc=%d kisayol=%d enable_gond=%d disable_gond=%d mmio_n=%d mmio_ihlal=%d gpu_id=0x%08x dondu=%d\n",
		  g->rc, g->kisayol, g->gond[0], g->gond[1], g->mmio_n, g->mmio_ihlal, g->gpu_id, g->dondu);
	return g->rc;
}

#endif /* KK_GPU1_CEKIRDEK_H */
