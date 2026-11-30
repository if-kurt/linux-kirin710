/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G65 GPU-1b: Mali-G51 guc + yalniz GPU_ID okuma (saf C cekirdek; G64 GPU-1'in duzeltilmisi).
 *
 * Bu baslik kernel'den bagimsizdir (yalniz ops yapisi uzerinden donanima erisir); birim testi
 * (work/g65/gpu1b/birim) ayni dosyayi KK_GPU1_BIRIM tanimli olarak derler.
 * Her yazma 4.9 kaynagindaki siraya/degere uyar (work/g65/gpu1b/TABLO.md); 4.9'da olmayan yazma yok.
 *
 * Akis: S0 okuma -> (S5 kisayol) -> [mod 2: S4 hw_vote PMCTRL+0x290] -> S6 IPC enable (mailbox-14, MANUAL_ACK)
 *       -> S7 ack -> S7b durum -> S7c son durum (kapi) -> S8 GPU_ID (tek okuma)
 *       -> S9 IPC disable (yalniz IPC gonderildiyse, tam bir kez) -> S9b durum.
 * Kapi (G65): IPC ack tam (ya da S5 kisayol) VE taze durumda saat b3-5=1, reset b2-4=0, izolasyon b5=0.
 * PERPWRACK ve PERRSTSTAT3 b18-22 (HPM resetleri) kapida YOK (TABLO B1/B2); yalniz gunluk.
 */
#ifndef KK_GPU1_CEKIRDEK_H
#define KK_GPU1_CEKIRDEK_H

#ifndef KK_GPU1_BIRIM
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/stdarg.h>
#include <linux/string.h>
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
#define KK_G1_RST_KAPI		0x0000001c	/* b2 arst_g3d_cfg, b3 arst_g3d, b4 rst_g3dmt: 1 = reset altinda (kapi) */
#define KK_G1_RST_GUNLUK	0x007c001c	/* + b18-22 HPM resetleri: yalniz gunluk ve S9b "S0'a dondu" karsilastirmasi */
#define KK_G1_ISO_BIT		BIT(5)		/* g3d_iso_en: 1 = izole */
/* PERPWRACK (0x15C) kapida yok: g3d ust guc onayi degil (TABLO B2); ham deger gunluge */
#define KK_G1_OY_OFS		0x290		/* pmctrl GPU_TOP_VOTE0 (vote-src-1: rd 0xff, wr_mask 0xff0000) */
#define KK_G1_OY_DEGER		0x00ff0019	/* wr_mask | 25 (413000 kHz / 1000 / ratio 16), 4.9 config_hisilicon.c:743 */
#define KK_G1_OY_FREK		0x19		/* beklenen sonuc [23:16] (S0'da gozlenen) */
#define KK_G1_GPU_ID_URUN	0x7090		/* Mali-G51 (tSIx): GPU_ID >> 16 */
#define KK_G1_GPU_ID_R1P1	0x70901010

#define KK_G1_AYR		3072	/* ayr tamponu (bir ON ~20 satir ~2.2 KB) */

struct kk_gpu1_ops {
	u32 (*mb_oku)(void *c, u32 off);
	void (*mb_yaz)(void *c, u32 v, u32 off);
	int (*crg_oku)(void *c, u32 off, u32 *v);
	int (*pm_oku)(void *c, u32 off, u32 *v);
	int (*pm_yaz)(void *c, u32 off, u32 v);	/* YALNIZ cekirdekteki S4'ten: off=0x290, v=0x00ff0019, en cok 1 (mod 2) */
	int (*gpu_id_oku)(void *c, u32 *v);	/* GPU MMIO: yalniz cekirdekteki kapidan sonra, ofset 0 */
	void (*us)(void *c, unsigned int n);	/* kisa bekleme (udelay) */
	void (*ms)(void *c, unsigned int n);	/* uyku (usleep_range) */
	void (*log)(void *c, const char *fmt, ...);
	u64 (*ns)(void *c);		/* G68: tekduze zaman (ns); adim sureleri icin, NULL olabilir */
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
	int mod;		/* 1 = oy yok; 2 = S4 hw_vote oyu (4.9 sirasi, IPC'den once) */
	int oy_n;		/* pm_yaz cagri sayisi (en cok 1) */
	int oy_yazildi;		/* S4 yazmasi yapildi ve dogrulandi */
	u32 oy_onceki;		/* S4 oncesi 0x290 */
	int kapi;		/* GPU MMIO kapisi acik */
	int mmio_n;		/* gpu_id_oku cagri sayisi */
	int mmio_ihlal;	/* kapi kapaliyken denenen okuma */
	u32 gpu_id;
	int gpu_id_gecerli;
	int dondu;		/* S9b: durum S0'a dondu */
	struct kk_gpu1_dur s0, s7b, s7c, s9b;
	int sessiz;		/* G68: 1 = satirlar yalniz ayr tamponuna girer (hata/DUR'da dokulur); konsol maliyeti yok */
	char ayr[KK_G1_AYR];	/* bu ON/OFF'un ayrintili satirlari */
	int ayr_n;
};

/* G68: log satiri once ayr tamponuna (sessiz modda yalniz oraya); satir <= 255 B */
static void kk_g1_yaz(struct kk_gpu1 *g, const char *f, ...)
{
	char s[256];
	va_list ap;
	int n;

	va_start(ap, f);
	n = vsnprintf(s, sizeof(s), f, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (n >= (int)sizeof(s))
		n = sizeof(s) - 1;
	if (g->ayr_n + n < KK_G1_AYR) {
		memcpy(g->ayr + g->ayr_n, s, n);
		g->ayr_n += n;
		g->ayr[g->ayr_n] = 0;
	}
	if (!g->sessiz)
		g->op->log(g->c, "%s", s);
}

/* sessiz moddan cik: tamponlanmis satirlari satir satir bas (hata/DUR/beklenmedik durum) */
static void kk_g1_dok(struct kk_gpu1 *g, const char *baslik)
{
	char *p = g->ayr, *e;

	if (!g->sessiz)
		return;
	g->sessiz = 0;
	g->op->log(g->c, "kk: gpu: %s (sessiz mod: ayrintili satirlar):\n", baslik);
	while (*p) {
		e = strchr(p, '\n');
		if (e)
			*e = 0;
		g->op->log(g->c, "kk: gpu: ayr| %s\n", p);
		if (!e)
			break;
		p = e + 1;
	}
}

static inline u64 kk_g1_t(struct kk_gpu1 *g) { return g->op->ns ? g->op->ns(g->c) : 0; }

#define KK_G1_LOG(g, ...) kk_g1_yaz((g), __VA_ARGS__)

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

/* saat/izolasyon/GPU-reset hepsi "guclu" mu (PERPWRACK ve b18-22 kapida yok: TABLO B1/B2) */
static int kk_g1_guclu(const struct kk_gpu1_dur *d)
{
	return d->gecerli &&
	       !(d->iso & KK_G1_ISO_BIT) &&
	       !(d->rst & KK_G1_RST_KAPI) &&
	       (d->clk & KK_G1_CLK_MASKE) == KK_G1_CLK_MASKE;
}

/* S9b karsilastirmasi: karar bitleri S0'la ayni mi */
static int kk_g1_ayni(const struct kk_gpu1_dur *a, const struct kk_gpu1_dur *b)
{
	return a->gecerli && b->gecerli &&
	       (a->clk & KK_G1_CLK_MASKE) == (b->clk & KK_G1_CLK_MASKE) &&
	       (a->rst & KK_G1_RST_GUNLUK) == (b->rst & KK_G1_RST_GUNLUK) &&
	       (a->iso & KK_G1_ISO_BIT) == (b->iso & KK_G1_ISO_BIT);
}

static void kk_g1_durum_yaz(struct kk_gpu1 *g, const char *e, const struct kk_gpu1_dur *d)
{
	KK_G1_LOG(g, "kk: gpu: %s: PERSTAT3&0x38=0x%02x PERRSTSTAT3&0x1c=0x%02x (b18-22 HPM: 0x%02x) ISOSTAT.b5=%u PERPWRACK=0x%08x (yalniz gunluk) pmctrl2dc[23:16]=0x%02x guclu=%d\n",
		  e, d->clk & KK_G1_CLK_MASKE, d->rst & KK_G1_RST_KAPI, (d->rst >> 18) & 0x1f, !!(d->iso & KK_G1_ISO_BIT),
		  d->ack, (d->frek >> 16) & 0xff, kk_g1_guclu(d));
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

/*
 * ---------------- S4 (yalniz mod 2): hw_vote GPU frekans oyu ----------------
 * 4.9: kbase_platform_init -> hisi_gpu_devfreq_init -> initial_freq -> hisi_hv_set_freq(gpu_hvdev, 413000)
 * (config_hisilicon.c:781-811,718-748; hw_vote.c:63-82,120-144): PMCTRL+0x290 <- wr_mask(0xff0000) | 25, IPC'den ONCE.
 * Kosullar: sonuc[23:16]==0x19 (S0'da gozlenen LPM3 varsayilani) ve 0x290[7:0]!=0x19; aksi halde yazma yok.
 * Geri alma yok (4.9 de oyu geri almaz: power_off yalniz regulator_disable, config_hisilicon.c:208-221).
 * Donus 0: devam (yazildi ya da atlandi); <0: IPC gonderilmeden DUR.
 */
static int kk_g1_oy(struct kk_gpu1 *g)
{
	u32 oy, sonuc, oy2, sonuc2;

	if (g->op->pm_oku(g->c, KK_G1_OY_OFS, &oy) || g->op->pm_oku(g->c, KK_G1_PM_HV_SONUC, &sonuc)) {
		KK_G1_LOG(g, "kk: gpu: S4 pmctrl 0x290/0x2dc okunamadi; IPC gonderilmeyecek\n");
		return -EIO;
	}
	g->oy_onceki = oy;
	KK_G1_LOG(g, "kk: gpu: S4 hw_vote oncesi: pmctrl290[7:0]=0x%02x pmctrl2dc[23:16]=0x%02x (hedef 0x%02x)\n",
		  oy & 0xff, (sonuc >> 16) & 0xff, KK_G1_OY_FREK);
	if (((sonuc >> 16) & 0xff) != KK_G1_OY_FREK) {
		KK_G1_LOG(g, "kk: gpu: S4 atlandi: sonuc frekansi beklenen degil (tahmin yok); oy yazilmadi\n");
		return 0;
	}
	if ((oy & 0xff) == KK_G1_OY_FREK) {
		KK_G1_LOG(g, "kk: gpu: S4 atlandi: oy zaten 0x%02x; yazma yok\n", KK_G1_OY_FREK);
		return 0;
	}
	g->oy_n++;
	if (g->op->pm_yaz(g->c, KK_G1_OY_OFS, KK_G1_OY_DEGER)) {
		KK_G1_LOG(g, "kk: gpu: S4 oy yazmasi reddedildi/basarisiz; IPC gonderilmeyecek\n");
		return -EIO;
	}
	g->op->us(g->c, 100);
	if (g->op->pm_oku(g->c, KK_G1_OY_OFS, &oy2) || g->op->pm_oku(g->c, KK_G1_PM_HV_SONUC, &sonuc2)) {
		KK_G1_LOG(g, "kk: gpu: S4 geri okuma basarisiz; IPC gonderilmeyecek\n");
		return -EIO;
	}
	KK_G1_LOG(g, "kk: gpu: S4 hw_vote sonrasi: pmctrl290[7:0]=0x%02x pmctrl2dc[23:16]=0x%02x (yazilan 0x%08x)\n",
		  oy2 & 0xff, (sonuc2 >> 16) & 0xff, KK_G1_OY_DEGER);
	if ((oy2 & 0xff) != KK_G1_OY_FREK || ((sonuc2 >> 16) & 0xff) != KK_G1_OY_FREK) {
		KK_G1_LOG(g, "kk: gpu: S4 geri okuma beklenen degil; IPC gonderilmeyecek\n");
		return -EIO;
	}
	g->oy_yazildi = 1;
	return 0;
}

/* ---------------- GPU MMIO kapisi ---------------- */

/*
 * Kapi (yazilimda zorlanir): (S5 kisayol ya da IPC enable ack tam) VE son durum (S7c, taze okuma) guclu:
 * saat b3-5=1, reset b2-4=0, izolasyon b5=0. Kosullardan biri yoksa GPU MMIO okunmaz (mmio_ihlal++).
 */
static int kk_g1_kapi_ac(struct kk_gpu1 *g)
{
	if (!(g->kisayol || g->ipc_ack[0]) || kk_g1_durum_oku(g, &g->s7c) || !kk_g1_guclu(&g->s7c)) {
		g->kapi = 0;
		return 0;
	}
	g->kapi = 1;
	return 1;
}

static int kk_g1_gpu_id(struct kk_gpu1 *g)
{
	int r;

	if (!g->kapi || !(g->kisayol || g->ipc_ack[0]) || !g->s7c.gecerli || !kk_g1_guclu(&g->s7c)) {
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
static int kk_g1_dene(struct kk_gpu1 *g, int mod)
{
	int r, t;

	g->mod = mod;
	g->bitti = 0;
	g->rc = 0;
	g->neden = "";
	if (mod != 1 && mod != 2) {
		kk_g1_dur(g, -EINVAL, "mod 1 ya da 2 degil");
		goto son;
	}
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
		/* S4 (yalniz mod 2): hw_vote oyu, 4.9 sirasi (IPC'den once) */
		if (mod == 2) {
			r = kk_g1_oy(g);
			if (r) {
				kk_g1_dur(g, r, "S4 hw_vote oyu dogrulanamadi");
				goto son;
			}
		}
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
	/* S7c + S8: kapi (ack + taze durum) + tek GPU_ID okumasi */
	if (!kk_g1_kapi_ac(g)) {
		kk_g1_durum_yaz(g, "S7c son durum", &g->s7c);
		kk_g1_dur(g, -EIO, "S7c kapi kapali (ack/saat/reset/izolasyon)");
		goto kapat;
	}
	kk_g1_durum_yaz(g, "S7c son durum", &g->s7c);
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
	KK_G1_LOG(g, "kk: gpu: BITTI rc=%d mod=%d kisayol=%d enable_gond=%d disable_gond=%d oy_n=%d oy_yazildi=%d mmio_n=%d mmio_ihlal=%d gpu_id=0x%08x dondu=%d\n",
		  g->rc, g->mod, g->kisayol, g->gond[0], g->gond[1], g->oy_n, g->oy_yazildi, g->mmio_n, g->mmio_ihlal, g->gpu_id, g->dondu);
	return g->rc;
}

#endif /* KK_GPU1_CEKIRDEK_H */
