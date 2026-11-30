// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G65 GPU-1b: Mali-G51 icin guc (LPM3 IPC mailbox-14) + YALNIZ GPU_ID okuma deneyi.
 *
 * Varsayilan pasif: sysfs "dene" yazilmadan hicbir donanim erisimi yok. Acilis basina tek atis
 * (ikinci yazim -EALREADY). "dene" <- 1: mod 1 (oy yok); <- 2: mod 2 (4.9 hw_vote oyu da, IPC'den once).
 * Akis, 4.9 kaynak satirlari ve atlanan adimlar: work/g65/gpu1b/TABLO.md.
 * Cekirdek mantik kk-gpu1-cekirdek.h (saf C; birim testi ayni dosyayi derler). Bu dosya yalniz
 * donanim ops'larini (mailbox MMIO, CRG/PMCTRL regmap okumasi, GPU_ID tek okuma) ve sysfs'i baglar.
 *
 * Yazma kapsami (yalniz): LPM3 IPC mailbox-14 yazmaclari (4.9'daki sira/deger; enable {0x30004,0},
 * disable {0x30104,0}) ve YALNIZ mod 2'de PMCTRL+0x290 <- 0x00ff0019 (en cok 1, 4.9 hw_vote oyu; g_pm_yaz baska
 * ofset/degeri reddeder). CRG/PMIC/sarj/Type-C'ye yazma YOK; GPU'ya yazma YOK (GPU_ID tek okuma,
 * kapidan sonra, ofset 0). Panfrost yok; DT'de GPU (Mali) dugumu yok.
 * DT dugumu "reg"siz: IPC blogu (e896b000) kk-sensor-okuma ile paylasilir, kaynak istegi yapilmaz.
 * QEMU: DT "karakutu,sahte" ile donanim yerine RAM'deki sahte mailbox/CRG kullanilir.
 */
#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/stdarg.h>

#include "kk-gpu1-cekirdek.h"

#define KK_G1_TAMPON	6144

static int otomatik_mod = 1;
module_param(otomatik_mod, int, 0444);
MODULE_PARM_DESC(otomatik_mod, "yalniz otomatik_sahte ile: 1 ya da 2 (QEMU duman)");
static bool otomatik_sahte;
module_param(otomatik_sahte, bool, 0444);
MODULE_PARM_DESC(otomatik_sahte, "yalniz DT karakutu,sahte iken: acilista dene'yi bir kez calistir (QEMU duman)");

struct kk_g1_ctx {
	struct device *dev;
	struct regmap *crg, *pmctrl;
	void __iomem *ipc;
	phys_addr_t gpu_pa;
	u32 gpu_boy;
	phys_addr_t pm_pa;	/* pmctrl 0xfff31000 (yalniz S4 oy yazmasi icin gecici harita) */
	u32 pm_boy;
	bool sahte;
	/* sahte donanim (QEMU) */
	u32 smb[0xA04 / 4];
	u32 s_clk, s_rst, s_iso, s_ack;
	u32 s_gpu_id;
	u32 s_oy, s_oy_n, s_sonuc;
	u32 s_unlock;
	bool s_acik;
	/* sonuc */
	struct mutex kilit;
	atomic_t atis;
	struct kk_gpu1 g;
	char tampon[KK_G1_TAMPON];
	int tn;
};

/* ---------------- gercek ops ---------------- */
static u32 g_mb_oku(void *c, u32 off) { return readl(((struct kk_g1_ctx *)c)->ipc + off); }
static void g_mb_yaz(void *c, u32 v, u32 off) { writel(v, ((struct kk_g1_ctx *)c)->ipc + off); }

static int g_crg_oku(void *c, u32 off, u32 *v)
{
	return regmap_read(((struct kk_g1_ctx *)c)->crg, off, v);
}

static int g_pm_oku(void *c, u32 off, u32 *v)
{
	return regmap_read(((struct kk_g1_ctx *)c)->pmctrl, off, v);
}

/* S4: tek izinli PMCTRL yazmasi (ofset 0x290, deger 0x00ff0019); baska her sey reddedilir */
static int g_pm_yaz(void *c, u32 off, u32 v)
{
	struct kk_g1_ctx *x = c;
	void __iomem *p;

	if (off != KK_G1_OY_OFS || v != KK_G1_OY_DEGER)
		return -EPERM;
	p = ioremap(x->pm_pa, x->pm_boy);
	if (!p)
		return -ENOMEM;
	writel(v, p + off);
	iounmap(p);
	return 0;
}

static int g_gpu_id_oku(void *c, u32 *v)
{
	struct kk_g1_ctx *x = c;
	void __iomem *p = ioremap(x->gpu_pa, x->gpu_boy);

	if (!p)
		return -ENOMEM;
	*v = readl(p);	/* TEK GPU MMIO erisimi: GPU_ID (ofset 0) */
	iounmap(p);
	return 0;
}

/* ---------------- sahte ops (yalniz DT karakutu,sahte) ---------------- */
static u32 s_mb_oku(void *c, u32 off)
{
	return ((struct kk_g1_ctx *)c)->smb[off / 4];
}

static void s_mb_yaz(void *c, u32 v, u32 off)
{
	struct kk_g1_ctx *x = c;
	u32 *mode = &x->smb[KK_G1_MB_MODE(KK_G1_KANAL) / 4];

	if (off == KK_G1_MB_LOCK) {
		x->smb[off / 4] = (v == x->s_unlock) ? 0 : 1;
		return;
	}
	if (off == KK_G1_MB_MODE(KK_G1_KANAL))
		return;		/* durum bitleri donanimdan; MODE yazmasi sahtede etkisiz */
	x->smb[off / 4] = v;
	if (off == KK_G1_MB_SRC(KK_G1_KANAL)) {
		/* bos kanal: isgal (IDLE silinir); dolu kanal: birakma (IDLE) */
		*mode = (*mode & KK_G1_MB_IDLE) ? (*mode & ~KK_G1_MB_IDLE) : KK_G1_MB_IDLE;
	} else if (off == KK_G1_MB_SEND(KK_G1_KANAL)) {
		u32 m0 = x->smb[KK_G1_MB_DATA(KK_G1_KANAL, 0) / 4];

		*mode = KK_G1_MB_ACK;	/* ack: ayni mesaj, ack[1] = 0 */
		if (m0 == KK_G1_MSG_ENABLE) {
			x->s_acik = true;
			x->s_clk |= KK_G1_CLK_MASKE;
			x->s_rst &= ~KK_G1_RST_KAPI;	/* b18-22 reset altinda kalir (cihaz G64 gozlemi) */
			x->s_iso &= ~KK_G1_ISO_BIT;
		} else if (m0 == KK_G1_MSG_DISABLE) {
			x->s_acik = false;
			x->s_clk &= ~KK_G1_CLK_MASKE;
			x->s_rst |= KK_G1_RST_GUNLUK;
			x->s_iso |= KK_G1_ISO_BIT;
		}
	}
}

static int s_crg_oku(void *c, u32 off, u32 *v)
{
	struct kk_g1_ctx *x = c;

	switch (off) {
	case KK_G1_CRG_PERSTAT3: *v = x->s_clk; return 0;
	case KK_G1_CRG_PERRSTSTAT3: *v = x->s_rst; return 0;
	case KK_G1_CRG_ISOSTAT: *v = x->s_iso; return 0;
	case KK_G1_CRG_PERPWRACK: *v = x->s_ack; return 0;
	}
	return -EINVAL;
}

static int s_pm_oku(void *c, u32 off, u32 *v)
{
	struct kk_g1_ctx *x = c;

	switch (off) {
	case KK_G1_OY_OFS: *v = x->s_oy; return 0;
	case KK_G1_PM_HV_SONUC: *v = x->s_sonuc; return 0;
	}
	return -EINVAL;
}

static int s_pm_yaz(void *c, u32 off, u32 v)
{
	struct kk_g1_ctx *x = c;

	if (off != KK_G1_OY_OFS || v != KK_G1_OY_DEGER)
		return -EPERM;
	x->s_oy = v & 0xff;
	x->s_oy_n++;
	return 0;
}

static int s_gpu_id_oku(void *c, u32 *v) { struct kk_g1_ctx *x = c; *v = x->s_acik ? x->s_gpu_id : 0xffffffff; return 0; }

/* ---------------- ortak ops ---------------- */
static void g_us(void *c, unsigned int n) { udelay(n); }
static void g_ms(void *c, unsigned int n) { usleep_range(n * 1000, n * 1000 + 500); }

static void g_log(void *c, const char *fmt, ...)
{
	struct kk_g1_ctx *x = c;
	struct va_format vaf;
	va_list ap;
	int n;

	va_start(ap, fmt);
	vaf.fmt = fmt;
	vaf.va = &ap;
	pr_info("%pV", &vaf);
	va_end(ap);
	if (x->tn < KK_G1_TAMPON - 1) {
		va_start(ap, fmt);
		n = vsnprintf(x->tampon + x->tn, KK_G1_TAMPON - x->tn, fmt, ap);
		va_end(ap);
		if (n > 0)
			x->tn = min(x->tn + n, KK_G1_TAMPON - 1);
	}
}

static const struct kk_gpu1_ops kk_g1_gercek = {
	.mb_oku = g_mb_oku, .mb_yaz = g_mb_yaz, .crg_oku = g_crg_oku, .pm_oku = g_pm_oku, .pm_yaz = g_pm_yaz,
	.gpu_id_oku = g_gpu_id_oku, .us = g_us, .ms = g_ms, .log = g_log,
};

static const struct kk_gpu1_ops kk_g1_sahte = {
	.mb_oku = s_mb_oku, .mb_yaz = s_mb_yaz, .crg_oku = s_crg_oku, .pm_oku = s_pm_oku, .pm_yaz = s_pm_yaz,
	.gpu_id_oku = s_gpu_id_oku, .us = g_us, .ms = g_ms, .log = g_log,
};

/* ---------------- sysfs ---------------- */
static int kk_g1_calistir(struct kk_g1_ctx *x, int mod)
{
	int r;

	if (atomic_xchg(&x->atis, 1))
		return -EALREADY;	/* acilis basina tek atis */
	mutex_lock(&x->kilit);
	x->tn = 0;
	x->tampon[0] = 0;
	r = kk_g1_dene(&x->g, mod);
	mutex_unlock(&x->kilit);
	return r;
}

static ssize_t dene_store(struct device *dev, struct device_attribute *a, const char *buf, size_t n)
{
	struct kk_g1_ctx *x = dev_get_drvdata(dev);

	if (n < 1 || (buf[0] != '1' && buf[0] != '2') || (n > 1 && buf[1] != '\n'))
		return -EINVAL;
	/* hata kodu (GPU_ID beklenmedik vb.) sonuc'ta; yazma kendisi ancak tek atis ihlalinde hata verir */
	if (kk_g1_calistir(x, buf[0] - '0') == -EALREADY)
		return -EALREADY;
	return n;
}
static DEVICE_ATTR_WO(dene);

static ssize_t sonuc_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_g1_ctx *x = dev_get_drvdata(dev);
	ssize_t n;

	if (!atomic_read(&x->atis))
		return sysfs_emit(buf, "kk: gpu: henuz denenmedi (dene'ye 1 yazin; acilis basina tek atis)\n");
	mutex_lock(&x->kilit);
	n = sysfs_emit(buf, "bitti=%d rc=%d mod=%d neden=\"%s\" kisayol=%d enable_gond=%d disable_gond=%d oy_n=%d oy_yazildi=%d mmio_n=%d mmio_ihlal=%d gpu_id=0x%08x dondu=%d\n%s",
		       x->g.bitti, x->g.rc, x->g.mod, x->g.neden ? x->g.neden : "", x->g.kisayol, x->g.gond[0], x->g.gond[1],
		       x->g.oy_n, x->g.oy_yazildi, x->g.mmio_n, x->g.mmio_ihlal, x->g.gpu_id, x->g.dondu, x->tampon);
	mutex_unlock(&x->kilit);
	return n;
}
static DEVICE_ATTR_RO(sonuc);

static int kk_gpu1_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct kk_g1_ctx *x;
	u32 v[2];

	x = devm_kzalloc(dev, sizeof(*x), GFP_KERNEL);
	if (!x)
		return -ENOMEM;
	x->dev = dev;
	mutex_init(&x->kilit);
	atomic_set(&x->atis, 0);
	x->sahte = of_property_read_bool(np, "karakutu,sahte");
	x->g.c = x;
	if (of_property_read_u32(np, "karakutu,ipc-unlock", &x->g.unlock))
		return dev_err_probe(dev, -EINVAL, "kk: gpu: ipc-unlock yok\n");
	if (x->sahte) {
		x->g.op = &kk_g1_sahte;
		x->s_unlock = x->g.unlock;
		x->smb[KK_G1_MB_MODE(KK_G1_KANAL) / 4] = KK_G1_MB_IDLE;
		x->smb[KK_G1_MB_LOCK / 4] = 1;
		/* sahte baslangic: kapali (clk 0, reset altinda, izole, guc onayi yok) */
		x->s_clk = 0; x->s_rst = KK_G1_RST_GUNLUK; x->s_iso = KK_G1_ISO_BIT; x->s_ack = 0x0007fc28;
		x->s_oy = 0; x->s_sonuc = 0x00190000;
		x->s_gpu_id = KK_G1_GPU_ID_R1P1;
		of_property_read_u32(np, "karakutu,sahte-gpu-id", &x->s_gpu_id);
		dev_info(dev, "kk: gpu: SAHTE mod (donanima dokunulmaz)\n");
	} else {
		x->g.op = &kk_g1_gercek;
		x->crg = syscon_regmap_lookup_by_phandle(np, "karakutu,crg");
		if (IS_ERR(x->crg))
			return dev_err_probe(dev, PTR_ERR(x->crg), "kk: gpu: crg syscon yok\n");
		x->pmctrl = syscon_regmap_lookup_by_phandle(np, "karakutu,pmctrl");
		if (IS_ERR(x->pmctrl))
			return dev_err_probe(dev, PTR_ERR(x->pmctrl), "kk: gpu: pmctrl syscon yok\n");
		/* "reg" yok: kaynak istegi yapilmaz (IPC blogu kk-sensor-okuma ile paylasilir). GPU haritasi dene sirasinda, kapidan sonra. */
		if (of_property_read_u32_array(np, "karakutu,ipc-adres", v, 2) || v[0] != 0xe896b000 || v[1] != 0x1000)
			return dev_err_probe(dev, -EINVAL, "kk: gpu: karakutu,ipc-adres <0xe896b000 0x1000> degil\n");
		x->ipc = devm_ioremap(dev, v[0], v[1]);
		if (!x->ipc)
			return -ENOMEM;
		if (of_property_read_u32_array(np, "karakutu,gpu-adres", v, 2) || v[0] != 0xe82c0000 || v[1] != 0x1000)
			return dev_err_probe(dev, -EINVAL, "kk: gpu: karakutu,gpu-adres <0xe82c0000 0x1000> degil\n");
		x->gpu_pa = v[0];
		x->gpu_boy = v[1];
		if (of_property_read_u32_array(np, "karakutu,pm-adres", v, 2) || v[0] != 0xfff31000 || v[1] != 0x1000)
			return dev_err_probe(dev, -EINVAL, "kk: gpu: karakutu,pm-adres <0xfff31000 0x1000> degil\n");
		x->pm_pa = v[0];
		x->pm_boy = v[1];
	}
	platform_set_drvdata(pdev, x);
	device_create_file(dev, &dev_attr_dene);
	device_create_file(dev, &dev_attr_sonuc);
	dev_info(dev, "kk: gpu: hazir (pasif; /sys/devices/platform/%s/dene'ye 1 yazilinca tek atis)\n", dev_name(dev));
	if (x->sahte && otomatik_sahte)
		kk_g1_calistir(x, otomatik_mod);
	return 0;
}

static const struct of_device_id kk_gpu1_eslesme[] = {
	{ .compatible = "karakutu,kirin710-gpu1" },
	{ }
};

static struct platform_driver kk_gpu1_driver = {
	.probe = kk_gpu1_probe,
	.driver = {
		.name = "kk-gpu1",
		.of_match_table = kk_gpu1_eslesme,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(kk_gpu1_driver);
