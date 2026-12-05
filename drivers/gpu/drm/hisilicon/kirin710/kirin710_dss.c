// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G86 E2-2: Kirin 710 DSS — önyükleyici hattını OLDUĞU GİBİ devralma + ilk DSS yazması ("ilk ışık").
 *
 * Devralınan hat (G84/G85 cihaz okumaları): RCH6/D2 (0x18c00000, 4320 B, DFC 0xc) -> OV0 katman 0 -> CTL0 -> DBUF0 ->
 * LDI0 -> DSI0 (DW 1.31a, video). Mode set YOK; LDI/DSI/panel/güç/LM36274'e dokunulmaz.
 *
 * DRM iskeleti: drm_device + tek CRTC + tek primary plane oluşturulur ama KAYDEDİLMEZ (encoder/connector = DSI köprüsü
 * E2-3'te). Kayıt olmadığı için fbdev/kullanıcı alanı commit yapamaz: donanıma giden tek yol sysfs tetikleri.
 *
 * Tampon: ana hat DTB'sindeki "logo-buffer" ayrılmış bölgesi (no-map, 48 MB; simplefb yalnız ilk 0x986700'ünü kullanır)
 * içinde +16 MB'den 0x986700 B. Çekirdekte CMA yok (CONFIG_CMA kapalı); bölge fiziksel ardışık, 4 GB altında ve
 * Linux ayırıcısının dışında. SMMU önyükleyicide atlatılıyor (SCR glb_bypass = 1): D2 fiziksel adres okur.
 *
 * sysfs (platform aygıtı): durum (canlı okuma, bekçili), cevir <- 1, geri <- 1. Otomatik çevirme YOK (çökme olursa yeni
 * açılış tekrarlamasın). Çevirme hatası -> otomatik geri çevirme; sürücü kaldırılırken çevrilmişse geri çevrilir; geri
 * çevirme başarısızsa tampon eşlemesi BIRAKILMAZ (DMA okumaya devam edebilir).
 * Bütün DSS yazmaları tek işlevde (k7_mmio_yaz) ve kirin710-e22-karar.h beyaz listesiyle sınırlı.
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>

#include <drm/drm_atomic_helper.h>
#include <drm/drm_crtc.h>
#include <drm/drm_drv.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_managed.h>
#include <drm/drm_mode_config.h>
#include <drm/drm_plane.h>

#include "kirin710-e22-karar.h"
#if IS_ENABLED(CONFIG_DRM_KIRIN710_KK_DENEY)
#include <linux/kthread.h>
#include "kirin710-e22b-deney.h"
#define K7_DENEY 1
static inline int k7_deney_izinli(u32 of, u32 val) { return k7b_yazma_izinli(of, val); }
#else
#define K7_DENEY 0
static inline int k7_deney_izinli(u32 of, u32 val) { return 0; }
#endif

#define K7_DSS_BOY	0x81000
#define K7_DSS_MIN	(K7_LDI0_INTS + 4)

struct k7 {
	struct drm_device drm;
	struct drm_plane plane;
	struct drm_crtc crtc;
	struct device *dev;
	void __iomem *dss, *crg, *media1;
	void __iomem *tampon;		/* write-combine eşleme */
	u32 tampon_adr;
	struct mutex kilit;
	bool cevrildi, kilitli;		/* kilitli: geri çevirme başarısız -> başka yazma yok, tampon bırakılmaz */
	unsigned int yazma;
	char son[320];
#if K7_DENEY
	void __iomem *gpio4, *gpio5;
	char dn_tur[4];
	bool dn_aktif, dn_iptal;	/* dn_aktif: deney iş parçacığı sürüyor; cevir/geri/yeni deney reddedilir */
	char dn_son[512];
#endif
};

static void k7_logf(void *ctx, const char *s)
{
	struct k7 *k = ctx;

	dev_info(k->dev, "kk: dss: %s\n", s);
}

static u32 k7_rd(void *ctx, u32 of)
{
	struct k7 *k = ctx;

	if (WARN_ON_ONCE(of + 4 > K7_DSS_BOY))
		return 0xdeadbeef;
	return readl(k->dss + of);
}

/* TEK DSS yazma yeri: beyaz liste burada da denetlenir (iki kat) */
static noinline int k7_mmio_yaz(void *ctx, u32 of, u32 val)
{
	struct k7 *k = ctx;

	if (WARN_ON(k->kilitli || !(k7_yazma_izinli(of, val, k->tampon_adr) || k7_deney_izinli(of, val))))
		return -EPERM;
	writel(val, k->dss + of);
	return 0;
}

static void k7_bekle(void *ctx, unsigned int ms)
{
	msleep(ms);
}

/* bekçi M/D (G84 kk-ekran-teshis ile aynı): media güç/yalıtım/reset + dss-boot-check + DSS saat kapıları */
static int k7_bekci(struct k7 *k)
{
	u32 pwr = readl(k->crg + 0x158), iso = readl(k->crg + 0x14c), rst5 = readl(k->crg + 0x0a4);
	u32 m08, m38;

	if (!(pwr & BIT(5)) || (iso & BIT(6)) || (rst5 & (BIT(17) | BIT(18)))) {
		dev_warn(k->dev, "kk: dss: bekci M tutmadi (pwr 0x%x iso 0x%x rst5 0x%x); DSS'e dokunulmadi\n", pwr, iso, rst5);
		return -EIO;
	}
	m08 = readl(k->media1 + 0x08);
	m38 = readl(k->media1 + 0x38);
	if ((m38 & 0xc0) || (m08 & (BIT(14) | BIT(15) | BIT(16) | BIT(19))) != (BIT(14) | BIT(15) | BIT(16) | BIT(19))) {
		dev_warn(k->dev, "kk: dss: bekci D tutmadi (media1 0x08 0x%x 0x38 0x%x); DSS'e dokunulmadi\n", m08, m38);
		return -EIO;
	}
	return 0;
}

static void k7_oku(struct k7 *k, struct k7_durum *d)
{
	d->ctl0_en = k7_rd(k, K7_CTL0_EN);
	d->mutex = k7_rd(k, K7_CTL0_MUTEX);
	d->mutex_rch6 = k7_rd(k, K7_CTL0_MUTEX_RCH6);
	d->status = k7_rd(k, K7_CTL0_STATUS);
	d->flush = k7_rd(k, K7_RCH6_FLUSH_EN);
	d->oen = k7_rd(k, K7_RCH6_OV_OEN);
	d->ctrl = k7_rd(k, K7_D2_CTRL);
	d->addr = k7_rd(k, K7_D2_ADDR0);
	d->stride = k7_rd(k, K7_D2_STRIDE0);
	d->dfc_size = k7_rd(k, K7_D2_DFC_SIZE);
	d->dfc_fmt = k7_rd(k, K7_D2_DFC_FMT);
	d->ldi_ctrl = k7_rd(k, K7_LDI0_CTRL);
	d->ints = k7_rd(k, K7_LDI0_INTS);
}

static int k7_durum_log(struct k7 *k, const char *an, struct k7_durum *d)
{
	const char *n;

	k7_oku(k, d);
	n = k7_geometri_neden(d, k->tampon_adr);
	scnprintf(k->son, sizeof(k->son),
		  "[%s] ctl0_en=%x mutex=%x mutex_rch6=%x status=%x rch6_flush=%x oen=%x d2_ctrl=%x addr0=%08x stride0=%x dfc=%08x fmt=%x ldi_ctrl=%x ints=%08x (unflow %u) geometri=%s cevrildi=%d yazma=%u kilitli=%d\n",
		  an, d->ctl0_en, d->mutex, d->mutex_rch6, d->status, d->flush, d->oen, d->ctrl, d->addr, d->stride, d->dfc_size,
		  d->dfc_fmt, d->ldi_ctrl, d->ints, !!(d->ints & K7_BIT_UNFLOW), n ? n : "BIREBIR", k->cevrildi, k->yazma,
		  k->kilitli);
	dev_info(k->dev, "kk: dss: %s", k->son);
	return n ? -EINVAL : 0;
}

/* XBGR8888 (32 bit sözcük, simplefb a8r8g8b8 düzeni) renk çubukları + alt çeyrekte gri rampa; yalnız RAM'e (tampon) */
static void k7_tampon_doldur(struct k7 *k)
{
	static const u32 renk[8] = { 0xffffffff, 0xffffff00, 0xff00ffff, 0xff00ff00, 0xffff00ff, 0xffff0000, 0xff0000ff,
				     0xff000000 };
	u32 *satir;
	unsigned int x, y;

	satir = kmalloc(K7_STRIDE, GFP_KERNEL);
	if (!satir)
		return;
	for (x = 0; x < K7_GEN; x++)
		satir[x] = renk[x * 8 / K7_GEN];
	for (y = 0; y < K7_YUK * 3 / 4; y++)
		memcpy_toio(k->tampon + (size_t)y * K7_STRIDE, satir, K7_STRIDE);
	for (x = 0; x < K7_GEN; x++) {
		u32 g = x * 255 / (K7_GEN - 1);

		satir[x] = 0xff000000 | (g << 16) | (g << 8) | g;
	}
	for (; y < K7_YUK; y++)
		memcpy_toio(k->tampon + (size_t)y * K7_STRIDE, satir, K7_STRIDE);
	kfree(satir);
	wmb();
}

static const struct k7_io k7_io_sablon = { .rd = k7_rd, .wr = k7_mmio_yaz, .bekle = k7_bekle, .log = k7_logf };

static int k7_cevir_calis(struct k7 *k, bool cevir)
{
	struct k7_io io = k7_io_sablon;
	struct k7_durum d;
	struct k7_olcum m;
	int r, g = 0;

	io.ctx = k;
	if (k->kilitli)
		return -EPERM;
#if K7_DENEY
	if (READ_ONCE(k->dn_aktif)) {
		dev_info(k->dev, "kk: dss: %s reddedildi: deney suruyor\n", cevir ? "cevir" : "geri");
		return -EBUSY;
	}
#endif
	if (cevir == k->cevrildi) {
		dev_info(k->dev, "kk: dss: %s istegi: zaten %s; yazma yok\n", cevir ? "cevir" : "geri",
			 cevir ? "cevrilmis" : "onyukleyici tamponunda");
		return 0;
	}
	r = k7_bekci(k);
	if (r)
		return r;
	if (k7_durum_log(k, cevir ? "cevir once" : "geri once", &d)) {
		dev_warn(k->dev, "kk: dss: DUR: hat onyukleyici durumuyla birebir degil; yazma yok\n");
		return -EINVAL;
	}
	if (cevir) {
		r = k7_cevir(&io, k->tampon_adr, &k->yazma, &m, &g);
		if (!r)
			k->cevrildi = true;
		else if (g)
			k->kilitli = true;
	} else {
		r = k7_geri(&io, k->tampon_adr, &k->yazma, &m);
		if (!r)
			k->cevrildi = false;
		else
			k->kilitli = true;
	}
	k7_durum_log(k, cevir ? "cevir sonra" : "geri sonra", &d);
	if (r)
		dev_warn(k->dev, "kk: dss: %s HATA %d (otomatik geri %d); kilitli=%d\n", cevir ? "cevir" : "geri", r, g,
			 k->kilitli);
	return r ? -EIO : 0;
}

static ssize_t durum_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct k7 *k = dev_get_drvdata(dev);
	struct k7_durum d;
	ssize_t n;

	mutex_lock(&k->kilit);
	if (!k7_bekci(k))
		k7_durum_log(k, "durum", &d);
	n = sysfs_emit(buf, "%s", k->son);
	mutex_unlock(&k->kilit);
	return n;
}
static DEVICE_ATTR_RO(durum);

static ssize_t k7_tetik(struct device *dev, const char *buf, size_t n, bool cevir)
{
	struct k7 *k = dev_get_drvdata(dev);
	int r;

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&k->kilit);
	r = k7_cevir_calis(k, cevir);
	mutex_unlock(&k->kilit);
	return r ? r : n;
}

static ssize_t cevir_store(struct device *dev, struct device_attribute *a, const char *buf, size_t n)
{
	return k7_tetik(dev, buf, n, true);
}
static DEVICE_ATTR_WO(cevir);

static ssize_t geri_store(struct device *dev, struct device_attribute *a, const char *buf, size_t n)
{
	return k7_tetik(dev, buf, n, false);
}
static DEVICE_ATTR_WO(geri);

#if K7_DENEY
/* ---- G87 E2-2b: gözsüz güç deneyleri (YALNIZ test imajı; CONFIG_DRM_KIRIN710_KK_DENEY) ----
 * sysfs deney <- a1|a2|b|c|d|iptal: iş parçacığı bir sonraki şarj penceresini (G45 ölçüm düzeni) bekler, 15 sn yerleşme,
 * 40 sn ön ölçüm, UYGULA, 90 sn deney ölçümü (d: 50 Hz 40 sn + 42 Hz 40 sn), OTOMATİK GERİ AL + geri okuma, 40 sn son
 * ölçüm. ibat = kk_sensor_pil() (coul saf SPMI okuması), 1 sn. Underflow (LDI INTS b2, silinmeden) her 5 sn ve her adımda.
 * deney_durum: son özet. gpio: gpio4/gpio5 PL061 yazmaçlarının SALT okuması (saat/reset bekçili).
 */
int kk_sensor_pil(int *vbat_mv, int *ibat_ma, int *pil_mc, bool *sic_gecerli);
int kk_lm_deney(int ac);
int kk_sarj_pencere_ms(void);

static int k7b_bekci_s(struct k7 *k)
{
	u32 st5 = readl(k->crg + 0x05c), rst3 = readl(k->crg + 0x08c);

	if (!(st5 & BIT(28)) || (rst3 & BIT(28))) {
		dev_warn(k->dev, "kk: dss: bekci S tutmadi (PERSTAT5 0x%x PERRSTSTAT3 0x%x); DSI'ye dokunulmadi\n", st5, rst3);
		return -EIO;
	}
	return 0;
}

static int k7b_ornek(int *ib, int *vb)
{
	int pil;
	bool g;

	return kk_sensor_pil(vb, ib, &pil, &g);
}

/* underflow bitinin yeni yükselişi (bekçili okuma). 1 = yükseldi */
static int k7b_unflow(struct k7 *k, u32 ints0)
{
	u32 v;

	mutex_lock(&k->kilit);
	v = k7_bekci(k) ? ints0 : k7_rd(k, K7_LDI0_INTS);
	mutex_unlock(&k->kilit);
	return (v & K7_BIT_UNFLOW) && !(ints0 & K7_BIT_UNFLOW);
}

/* sn saniye örnekle (ilk 'atla' örnek istatistiğe girmez). 0 tamam, -1 iptal, -2 underflow */
static int k7b_ornekle(struct k7 *k, int sn, int atla, struct k7b_ist *ist, bool *bitti, bool unflow_izle, u32 ints0)
{
	int i, ib, vb;

	for (i = 0; i < sn; i++) {
		if (READ_ONCE(k->dn_iptal))
			return -1;
		msleep(1000);
		if (kk_sarj_pencere_ms() < 0)
			*bitti = true;	/* ölçüm şarj penceresi dışına taştı (ACL değil): şüpheli */
		if (k7b_ornek(&ib, &vb))
			continue;
		if (ist && i >= atla)
			k7b_ist_ekle(ist, ib, vb);
		if (unflow_izle && i % 5 == 4 && k7b_unflow(k, ints0))
			return -2;
	}
	return 0;
}

static void k7b_ozet(char *b, size_t n, const char *ad, const struct k7b_ist *s)
{
	long o, d;

	k7b_ist_sonuc(s, &o, &d);
	scnprintf(b, n, "%s=%s%ld.%ld+-%ld.%ld(n%d)", ad, o < 0 ? "-" : "", (o < 0 ? -o : o) / 10, (o < 0 ? -o : o) % 10,
		  d / 10, d % 10, s->n);
}

static void k7b_dolgu_565(struct k7 *k)
{
	static const u16 renk[8] = { 0xffff, 0xffe0, 0x07ff, 0x07e0, 0xf81f, 0xf800, 0x001f, 0x0000 };
	u16 *satir = kmalloc(2160, GFP_KERNEL);
	unsigned int x, y;

	if (!satir)
		return;
	for (x = 0; x < K7_GEN; x++)
		satir[x] = renk[x * 8 / K7_GEN];
	for (y = 0; y < K7_YUK; y++)
		memcpy_toio(k->tampon + (size_t)y * 2160, satir, 2160);
	kfree(satir);
	wmb();
}

/* uygula: 0 tamam; 1 = hiçbir yazma olmadı (geri gerekmez); < 0 hata (geri alınır) */
static int k7b_uygula(struct k7 *k, const struct k7_io *io, int *pm)
{
	const char *t = k->dn_tur;
	int r;

	if (!strcmp(t, "a1") || !strcmp(t, "a2")) {
		if (k7b_bekci_s(k))
			return 1;
		if (t[1] == '2') {
			r = kk_lm_deney(0);
			dev_info(k->dev, "kk: dss: a2: LM36274 kapat %s (%d)\n", r ? "HATA" : "tamam", r);
			if (r)
				return -70;
		}
		r = k7b_a1_uygula(io, &k->yazma, pm);
		return r == -40 ? (t[1] == '2' ? -71 : 1) : r;
	}
	if (!strcmp(t, "b")) {
		if (k7b_tablo_denetle(io, k7b_b_tablo, K7B_B_SAYI, 0))
			return 1;
		k7b_dolgu_565(k);
		r = k7b_tablo_yaz(io, k7b_b_tablo, K7B_B_SAYI, 1, 0, &k->yazma);
		return r == -59 ? 1 : r;
	}
	if (!strcmp(t, "c")) {
		r = k7b_tablo_yaz(io, k7b_c_tablo, K7B_C_SAYI, 1, 1, &k->yazma);
		return r == -59 ? 1 : r;
	}
	if (!strcmp(t, "d")) {
		if (k7b_bekci_s(k))
			return 1;
		if (k7_rd(k, K7B_LDI_VRT0) != K7B_VRT0(K7B_VFP_60) || (k7_rd(k, K7B_DSI_VFP) & 0x3ff) != K7B_VFP_60) {
			dev_warn(k->dev, "kk: dss: d: VRT0/VFP onyukleyici degeri degil; yazma yok\n");
			return 1;
		}
		r = k7b_vfp_yaz(io, K7B_VFP_50, &k->yazma);
		*pm = k7b_dcs_oku(io, 0x0a, &k->yazma);
		dev_info(k->dev, "kk: dss: d 50 Hz: panel 0x0a = %d\n", *pm);
		return r ? r : (*pm == K7B_PANEL_NORMAL ? 0 : -72);
	}
	return 1;
}

/* geri al: 0 tamam */
static int k7b_geri_al(struct k7 *k, const struct k7_io *io, int *pm)
{
	const char *t = k->dn_tur;
	int r = 0, r2;

	if (t[0] == 'a') {
		r = k7b_a1_geri(io, &k->yazma, pm);
		if (t[1] == '2') {
			r2 = kk_lm_deney(1);
			dev_info(k->dev, "kk: dss: a2: LM36274 geri (1252) %s (%d)\n", r2 ? "HATA" : "tamam", r2);
			if (!r)
				r = r2 ? -73 : 0;
		}
	} else if (t[0] == 'b') {
		r = k7b_tablo_yaz(io, k7b_b_tablo, K7B_B_SAYI, 0, 0, &k->yazma);
		k7_tampon_doldur(k);
	} else if (t[0] == 'c') {
		r = k7b_tablo_yaz(io, k7b_c_tablo, K7B_C_SAYI, 0, 1, &k->yazma);
	} else if (t[0] == 'd') {
		r = k7b_vfp_yaz(io, K7B_VFP_60, &k->yazma);
		*pm = k7b_dcs_oku(io, 0x0a, &k->yazma);
		dev_info(k->dev, "kk: dss: d geri 60 Hz: panel 0x0a = %d\n", *pm);
		if (!r && *pm != K7B_PANEL_NORMAL)
			r = -74;
	}
	return r;
}

static int k7b_is(void *v)
{
	struct k7 *k = v;
	struct k7_io io = k7_io_sablon;
	struct k7b_ist on = { 0 }, dny = { 0 }, dny2 = { 0 }, son = { 0 };
	struct k7_durum d;
	bool bitti = false;
	int r = 1, rg = 0, ro = 0, pm = -1, pmg = -1, i, ib, vb;
	u32 ints0 = 0, ints1 = 0;
	char s1[64], s2[64], s3[64], s4[64];
	long o1, o2, o3, sd, dl;

	io.ctx = k;
	dev_info(k->dev, "kk: dss: deney %s: yeni sarj penceresi bekleniyor (<= 420 sn; G45 duzeni, kk_sarj_pencere_ms)\n",
		 k->dn_tur);
	for (i = 0; i < 420; i++) {
		int pms;

		if (READ_ONCE(k->dn_iptal))
			goto cik;
		msleep(1000);
		pms = kk_sarj_pencere_ms();
		if (pms >= 0 && pms <= 20000 && !k7b_ornek(&ib, &vb))
			break;
	}
	if (i >= 420) {
		scnprintf(k->dn_son, sizeof(k->dn_son), "tur=%s SONUC=pencere-yok (420 sn); yazma yok\n", k->dn_tur);
		goto cik;
	}
	dev_info(k->dev, "kk: dss: deney %s: pencere basladi (ibat %d mA, vbat %d); 15 sn yerlesme + 40 sn on olcum\n",
		 k->dn_tur, ib, vb);
	if (k7b_ornekle(k, 15, 15, NULL, &bitti, false, 0) || k7b_ornekle(k, 40, 0, &on, &bitti, false, 0))
		goto cik;

	mutex_lock(&k->kilit);
	r = k7_bekci(k);
	if (!r) {
		ints0 = k7_rd(k, K7_LDI0_INTS);
		r = k7b_uygula(k, &io, &pm);
		ints1 = k7_rd(k, K7_LDI0_INTS);
	} else {
		r = 1;
	}
	mutex_unlock(&k->kilit);
	dev_info(k->dev, "kk: dss: deney %s UYGULA sonuc %d; LDI INTS 0x%08x -> 0x%08x (unflow %u -> %u); yazma %u\n",
		 k->dn_tur, r, ints0, ints1, !!(ints0 & K7_BIT_UNFLOW), !!(ints1 & K7_BIT_UNFLOW), k->yazma);
	if (r == 1) {
		scnprintf(k->dn_son, sizeof(k->dn_son), "tur=%s SONUC=uygulanmadi (onkosul/bekci; yazma yok)\n", k->dn_tur);
		goto cik;
	}
	if (!r && (ints1 & K7_BIT_UNFLOW) && !(ints0 & K7_BIT_UNFLOW))
		r = -80;
	if (!r) {
		if (k->dn_tur[0] == 'd') {
			ro = k7b_ornekle(k, 40, 8, &dny, &bitti, true, ints0);
			if (!ro) {
				mutex_lock(&k->kilit);
				r = k7_bekci(k) ? -81 : k7b_vfp_yaz(&io, K7B_VFP_42, &k->yazma);
				if (!r) {
					pm = k7b_dcs_oku(&io, 0x0a, &k->yazma);
					if (pm != K7B_PANEL_NORMAL)
						r = -72;
				}
				mutex_unlock(&k->kilit);
				dev_info(k->dev, "kk: dss: d 42 Hz: sonuc %d panel 0x0a = %d\n", r, pm);
				if (!r)
					ro = k7b_ornekle(k, 40, 8, &dny2, &bitti, true, ints0);
			}
		} else {
			ro = k7b_ornekle(k, 90, 10, &dny, &bitti, true, ints0);
		}
	}

	mutex_lock(&k->kilit);
	rg = k7_bekci(k) ? -90 : k7b_geri_al(k, &io, &pmg);
	if (!rg && k7_durum_log(k, "deney geri sonra", &d))
		rg = -91;
	if (rg)
		k->kilitli = true;
	mutex_unlock(&k->kilit);
	dev_info(k->dev, "kk: dss: deney %s GERI sonuc %d%s; yazma %u\n", k->dn_tur, rg,
		 rg ? " -> KILITLI (DUR: imaj 13'e don)" : "", k->yazma);
	if (!rg && ro != -1)
		k7b_ornekle(k, 40, 5, &son, &bitti, false, 0);

	k7b_ozet(s1, sizeof(s1), "on", &on);
	k7b_ozet(s2, sizeof(s2), k->dn_tur[0] == 'd' ? "d50" : "deney", &dny);
	k7b_ozet(s3, sizeof(s3), "d42", &dny2);
	k7b_ozet(s4, sizeof(s4), "son", &son);
	k7b_ist_sonuc(&on, &o1, &sd);
	k7b_ist_sonuc(&dny, &o2, &sd);
	k7b_ist_sonuc(&son, &o3, &sd);
	dl = (son.n && on.n && dny.n) ? o2 - (o1 + o3) / 2 : 0;
	scnprintf(k->dn_son, sizeof(k->dn_son),
		  "tur=%s SONUC uygula=%d olcum=%d geri=%d pencere=%s | %s %s %s %s mA | delta(deney-ort(on,son))=%s%ld.%ld mA | vbat %d->%d | unflow once %u | panel uygula=%d geri=%d | yazma=%u kilitli=%d\n",
		  k->dn_tur, r, ro, rg, bitti ? "BITTI(olcum-supheli)" : "tamam", s1, s2, k->dn_tur[0] == 'd' ? s3 : "", s4,
		  dl < 0 ? "-" : "", (dl < 0 ? -dl : dl) / 10, (dl < 0 ? -dl : dl) % 10,
		  on.vbat_ilk, son.n ? son.vbat_son : dny.vbat_son, !!(ints0 & K7_BIT_UNFLOW), pm, pmg, k->yazma, k->kilitli);
	dev_info(k->dev, "kk: dss: %s", k->dn_son);
cik:
	if (r == 1 || i >= 420 || READ_ONCE(k->dn_iptal))
		dev_info(k->dev, "kk: dss: deney %s bitti (uygulanmadi ya da iptal; i=%d r=%d)\n", k->dn_tur, i, r);
	WRITE_ONCE(k->dn_aktif, false);
	return 0;
}

static ssize_t deney_store(struct device *dev, struct device_attribute *a, const char *buf, size_t n)
{
	struct k7 *k = dev_get_drvdata(dev);
	static const char * const turler[] = { "a1", "a2", "b", "c", "d" };
	struct task_struct *t;
	int i, r = 0;

	if (sysfs_streq(buf, "iptal")) {
		WRITE_ONCE(k->dn_iptal, true);
		return n;
	}
	for (i = 0; i < ARRAY_SIZE(turler); i++)
		if (sysfs_streq(buf, turler[i]))
			break;
	if (i == ARRAY_SIZE(turler))
		return -EINVAL;
	mutex_lock(&k->kilit);
	if (k->dn_aktif || k->cevrildi || k->kilitli || !k->tampon) {
		r = -EBUSY;
	} else {
		strscpy(k->dn_tur, turler[i], sizeof(k->dn_tur));
		k->dn_iptal = false;
		k->dn_aktif = true;
		t = kthread_run(k7b_is, k, "kk-dss-deney");
		if (IS_ERR(t)) {
			k->dn_aktif = false;
			r = PTR_ERR(t);
		}
	}
	mutex_unlock(&k->kilit);
	dev_info(dev, "kk: dss: deney %s istegi: %d\n", turler[i], r);
	return r ? r : n;
}
static DEVICE_ATTR_WO(deney);

static ssize_t deney_durum_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct k7 *k = dev_get_drvdata(dev);

	return sysfs_emit(buf, "aktif=%d tur=%s iptal=%d | %s", READ_ONCE(k->dn_aktif), k->dn_tur, READ_ONCE(k->dn_iptal),
			  k->dn_son[0] ? k->dn_son : "-\n");
}
static DEVICE_ATTR_RO(deney_durum);

/* gpio4/gpio5 PL061: DIR/IS/IBE/IEV/IE/RIS/MIS + DATA (0x3fc); IC (0x41c) YAZILMAZ. Bekçi: PERSTAT1 b4/b5 = 1,
 * PERRSTSTAT1 b4/b5 = 0 (G84 kk-ekran-teshis ile aynı). */
static int k7b_gpio_oku(struct k7 *k, void __iomem *g, int bit, const char *ad, char *b, int o, int n)
{
	u32 st1 = readl(k->crg + 0x01c), rst1 = readl(k->crg + 0x074);

	if (!g)
		return o + scnprintf(b + o, n - o, "%s: eslenmedi\n", ad);
	if (!(st1 & BIT(bit)) || (rst1 & BIT(bit)))
		return o + scnprintf(b + o, n - o, "%s: OKUNMADI pclk=%u reset=%u\n", ad, !!(st1 & BIT(bit)), !!(rst1 & BIT(bit)));
	return o + scnprintf(b + o, n - o, "%s: DATA=%02x DIR=%02x IS=%02x IBE=%02x IEV=%02x IE=%02x RIS=%02x MIS=%02x\n", ad,
			     readl(g + 0x3fc) & 0xff, readl(g + 0x400) & 0xff, readl(g + 0x404) & 0xff, readl(g + 0x408) & 0xff,
			     readl(g + 0x40c) & 0xff, readl(g + 0x410) & 0xff, readl(g + 0x414) & 0xff, readl(g + 0x418) & 0xff);
}

static ssize_t gpio_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct k7 *k = dev_get_drvdata(dev);
	int o;

	o = k7b_gpio_oku(k, k->gpio4, 4, "gpio4", buf, 0, PAGE_SIZE);
	o = k7b_gpio_oku(k, k->gpio5, 5, "gpio5", buf, o, PAGE_SIZE);
	dev_info(dev, "kk: dss: gpio salt okuma:\n%s", buf);
	return o;
}
static DEVICE_ATTR_RO(gpio);
#endif

static struct attribute *k7_attrs[] = { &dev_attr_durum.attr, &dev_attr_cevir.attr, &dev_attr_geri.attr,
#if K7_DENEY
	&dev_attr_deney.attr, &dev_attr_deney_durum.attr, &dev_attr_gpio.attr,
#endif
	NULL };
ATTRIBUTE_GROUPS(k7);

/* ---- DRM iskeleti (kayıtsız) ---- */
static const struct drm_mode_config_funcs k7_mode_config_funcs = {
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

static const u32 k7_bicimler[] = { DRM_FORMAT_XRGB8888 };	/* simplefb a8r8g8b8 ile aynı bellek düzeni */

static const struct drm_plane_funcs k7_plane_funcs = {
	.update_plane = drm_atomic_helper_update_plane,
	.disable_plane = drm_atomic_helper_disable_plane,
	.destroy = drm_plane_cleanup,
	.reset = drm_atomic_helper_plane_reset,
	.atomic_duplicate_state = drm_atomic_helper_plane_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_plane_destroy_state,
};

static const struct drm_crtc_funcs k7_crtc_funcs = {
	.reset = drm_atomic_helper_crtc_reset,
	.destroy = drm_crtc_cleanup,
	.set_config = drm_atomic_helper_set_config,
	.page_flip = drm_atomic_helper_page_flip,
	.atomic_duplicate_state = drm_atomic_helper_crtc_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_crtc_destroy_state,
};

static const struct drm_driver k7_drm_driver = {
	.driver_features = DRIVER_MODESET | DRIVER_ATOMIC,
	.name = "kirin710-dss",
	.desc = "Kirin 710 DSS (takeover skeleton)",
	.major = 0,
	.minor = 1,
};

static int k7_drm_iskelet(struct k7 *k)
{
	struct drm_device *drm = &k->drm;
	int r;

	r = drmm_mode_config_init(drm);
	if (r)
		return r;
	drm->mode_config.min_width = K7_GEN;
	drm->mode_config.max_width = K7_GEN;
	drm->mode_config.min_height = K7_YUK;
	drm->mode_config.max_height = K7_YUK;
	drm->mode_config.funcs = &k7_mode_config_funcs;
	r = drm_universal_plane_init(drm, &k->plane, 0, &k7_plane_funcs, k7_bicimler, ARRAY_SIZE(k7_bicimler), NULL,
				     DRM_PLANE_TYPE_PRIMARY, "D2");
	if (r)
		return r;
	r = drm_crtc_init_with_planes(drm, &k->crtc, &k->plane, NULL, &k7_crtc_funcs, "OV0");
	if (r)
		return r;
	drm_mode_config_reset(drm);
	return 0;
}

static void __iomem *k7_map(struct platform_device *pdev, const char *ad, resource_size_t min)
{
	struct resource *r = platform_get_resource_byname(pdev, IORESOURCE_MEM, ad);

	if (!r || resource_size(r) < min)
		return NULL;
	return devm_ioremap(&pdev->dev, r->start, resource_size(r));	/* talep yok: CRG/DSS başka sürücülerin de */
}

static int k7_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct reserved_mem *rmem;
	struct device_node *rn;
	struct k7_durum d;
	struct k7 *k;
	u64 adr;
	int r;

	k = devm_drm_dev_alloc(dev, &k7_drm_driver, struct k7, drm);
	if (IS_ERR(k))
		return PTR_ERR(k);
	k->dev = dev;
	mutex_init(&k->kilit);
	platform_set_drvdata(pdev, k);
	k->dss = k7_map(pdev, "dss", K7_DSS_MIN);
	k->crg = k7_map(pdev, "crg", 0x160);
	k->media1 = k7_map(pdev, "media1", 0x40);
	if (!k->dss || !k->crg || !k->media1)
		return dev_err_probe(dev, -EINVAL, "kk: dss: reg dss/crg/media1 eksik ya da kucuk\n");

#if K7_DENEY
	k->gpio4 = k7_map(pdev, "gpio4", 0x420);	/* isteğe bağlı: yalnız salt okuma (sysfs gpio) */
	k->gpio5 = k7_map(pdev, "gpio5", 0x420);
#endif
	rn = of_parse_phandle(dev->of_node, "memory-region", 0);
	rmem = rn ? of_reserved_mem_lookup(rn) : NULL;
	of_node_put(rn);
	if (!rmem)
		return dev_err_probe(dev, -EINVAL, "kk: dss: memory-region (logo-buffer) yok\n");
	adr = rmem->base + K7_TAMPON_OFSET;
	if (rmem->base != K7_FB_ADRES || !k7_tampon_ok(rmem->base, rmem->size, adr, K7_BOY))
		return dev_err_probe(dev, -EINVAL, "kk: dss: tampon gecersiz (bolge %pa+0x%llx, adres 0x%llx)\n",
				     &rmem->base, (u64)rmem->size, adr);
	k->tampon_adr = (u32)adr;

	dev_info(dev, "kk: dss: basladi (devralma; mode set yok; DSS yazmasi yalniz sysfs cevir/geri, beyaz liste: CTL0 MUTEX 0/1, D2 ADDR0 0x%08x/0x%08x, RCH6_FLUSH_EN 1)\n",
		 K7_FB_ADRES, k->tampon_adr);
	r = k7_bekci(k);
	if (r)
		return r;	/* DSS kapalı/resette: devralınacak hat yok */
	if (k7_durum_log(k, "acilis", &d))
		dev_warn(dev, "kk: dss: hat onyukleyici durumuyla birebir degil; cevir reddedilecek\n");
	if (d.addr == k->tampon_adr)
		k->cevrildi = true;	/* olmamalı (açılışta tampon adresi = önyükleyici) */

	k->tampon = ioremap_wc(k->tampon_adr, K7_BOY);
	if (!k->tampon)
		return dev_err_probe(dev, -ENOMEM, "kk: dss: tampon eslenemedi\n");
	k7_tampon_doldur(k);
	dev_info(dev, "kk: dss: test tamponu 0x%08x (%u B, %ux%u stride %u) renk cubuklari + gri rampa hazir\n",
		 k->tampon_adr, K7_BOY, K7_GEN, K7_YUK, K7_STRIDE);

	r = k7_drm_iskelet(k);
	dev_info(dev, "kk: dss: DRM iskeleti %s (1 CRTC 'OV0', 1 primary plane 'D2' XRGB8888); kayit YOK (E2-3)\n",
		 r ? "KURULAMADI" : "hazir");
	return 0;	/* iskelet hatası devralmayı engellemez */
}

static void k7_remove(struct platform_device *pdev)
{
	struct k7 *k = platform_get_drvdata(pdev);

#if K7_DENEY
	{
		int i;

		WRITE_ONCE(k->dn_iptal, true);	/* iş parçacığı iptali görünce geri alır ve çıkar (<= ~2 sn) */
		for (i = 0; i < 100 && READ_ONCE(k->dn_aktif); i++)
			msleep(50);
	}
#endif
	mutex_lock(&k->kilit);
	if (k->cevrildi && !k->kilitli)
		k7_cevir_calis(k, false);
	if (k->tampon && !k->cevrildi && !k->kilitli)
		iounmap(k->tampon);
	else if (k->tampon)
		dev_warn(k->dev, "kk: dss: tampon BIRAKILMADI (cevrildi=%d kilitli=%d)\n", k->cevrildi, k->kilitli);
	mutex_unlock(&k->kilit);
}

static const struct of_device_id k7_of[] = {
	{ .compatible = "karakutu,kirin710-dss" },
	{ }
};
MODULE_DEVICE_TABLE(of, k7_of);

static struct platform_driver k7_drv = {
	.probe = k7_probe,
	.remove = k7_remove,
	.driver = { .name = "kirin710-dss", .of_match_table = k7_of, .dev_groups = k7_groups },
};
module_platform_driver(k7_drv);
MODULE_DESCRIPTION("Kirin 710 DSS takeover (Kara Kutu E2-2): read state, flip D2 scanout address via sysfs");
MODULE_LICENSE("GPL");
