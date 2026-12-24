// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G150 (Part C / Y10): i2c4 (0xfdf0d000, fusb302 @0x22) kapisi (kk-i2c3-kapi deseni).
 * - Acilista HICBIR YAZMA YAPMAZ: yalniz G1-G4 (CRG PERSTAT2/PERRSTSTAT2 b27, iomg 0x048/0x04c,
 *   iocg 0x850/0x854) okur.
 * - Kapilar zaten aciksa (plan == 0): G5 (IC_ENABLE_STATUS) okur ve i2c_designware.4 olusturur (0 yazma).
 * - Kapilar kapaliysa: BEKLIYOR durumunda kalir; sysfs "kapi" <- "ac" yazilinca 4-girdilik derlenmis
 *   beyaz listeyle (kk-i2c4-karar.h) sirayla acar, her yazmada geri okur. Pinconf ASLA yazilmaz.
 */
#include <linux/device.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/types.h>
#include "kk-i2c4-karar.h"

enum { KK_I4_DUR, KK_I4_BEKLIYOR, KK_I4_HAZIR };
static const char * const kk_i4_durum_ad[] = { "DUR", "BEKLIYOR (sysfs 'ac')", "HAZIR (i2c4 olusturuldu)" };

struct kk_i4 {
	struct device *dev;
	void __iomem *b[3];		/* crg, pmx, cfg */
	struct resource i2c_res[2];
	struct device_node *i2c_np;
	struct platform_device *i2c_pdev;
	struct mutex kilit;
	int durum, plan;
	unsigned int yazma;
	u32 g5;
	int g5_okundu;
};

static u32 kk_i4_rd(void *ctx, int blok, u32 off)
{
	struct kk_i4 *k = ctx;

	if (WARN_ON_ONCE(blok < 0 || blok > 2 ||
			 off + 4 > (blok == KK_I4_B_CRG ? KK_I4_CRG_BOY : KK_I4_PIN_BOY)))
		return 0xdeadbeef;
	return readl(k->b[blok] + off);
}

/* TEK MMIO yazma noktasi: 4-girdilik beyaz liste iki kat denetlenir */
static noinline void kk_i4_mmio_yaz(void *ctx, int blok, u32 off, u32 val)
{
	struct kk_i4 *k = ctx;

	if (WARN_ON(!kk_i4_yazma_izinli(blok, off, val)))
		return;
	writel(val, k->b[blok] + off);
}

static void kk_i4_log_fn(void *ctx, const char *satir)
{
	struct kk_i4 *k = ctx;

	dev_info(k->dev, "kk: i2c4 kapi: %s\n", satir);
}

static void kk_i4_oku_al(struct kk_i4 *k, struct kk_i4_oku *o)
{
	o->clken2 = kk_i4_rd(k, KK_I4_B_CRG, KK_I4_PERCLKEN2);
	o->stat2  = kk_i4_rd(k, KK_I4_B_CRG, KK_I4_PERSTAT2);
	o->rst2   = kk_i4_rd(k, KK_I4_B_CRG, KK_I4_PERRSTSTAT2);
	o->pmx[0] = kk_i4_rd(k, KK_I4_B_PMX, 0);
	o->pmx[1] = kk_i4_rd(k, KK_I4_B_PMX, 4);
	o->cfg[0] = kk_i4_rd(k, KK_I4_B_CFG, 0);
	o->cfg[1] = kk_i4_rd(k, KK_I4_B_CFG, 4);
}

static void kk_i4_durum_log(struct kk_i4 *k, const struct kk_i4_oku *o, const char *an)
{
	dev_info(k->dev, "kk: i2c4 kapi [%s]: PERCLKEN2=0x%08x PERSTAT2=0x%08x b27=%u PERRSTSTAT2=0x%08x b27=%u iomg=0x%x/0x%x iocg=0x%x/0x%x (maske 0x73 -> 0x%02x/0x%02x, 4.9 0x10)\n",
		 an, o->clken2, o->stat2, !!(o->stat2 & KK_I4_BIT), o->rst2, !!(o->rst2 & KK_I4_BIT),
		 o->pmx[0], o->pmx[1], o->cfg[0], o->cfg[1],
		 o->cfg[0] & KK_I4_CFG_MASKE, o->cfg[1] & KK_I4_CFG_MASKE);
}

static int kk_i4_olustur(struct kk_i4 *k)
{
	struct platform_device_info pi = {};
	struct kk_i4_oku o;
	void __iomem *s;

	kk_i4_oku_al(k, &o);
	if (kk_i4_plan(&o) != 0 || !kk_i4_g5_okunur(o.stat2, o.rst2)) {
		kk_i4_durum_log(k, &o, "son");
		dev_warn(k->dev, "kk: i2c4 kapi: DUR: son durum uygun degil; i2c4 olusturulmadi\n");
		return -EIO;
	}
	s = ioremap(k->i2c_res[0].start + KK_I4_IC_ENABLE_STATUS, 4);
	if (!s)
		return -ENOMEM;
	k->g5 = readl(s);
	k->g5_okundu = 1;
	iounmap(s);
	dev_info(k->dev, "kk: i2c4 kapi: G5 IC_ENABLE_STATUS(+0x9c)=0x%08x (ic_en=%u)\n", k->g5, k->g5 & 1);

	pi.parent = k->dev;
	pi.fwnode = of_fwnode_handle(k->i2c_np);
	pi.name = "i2c_designware";
	pi.id = 4;
	pi.res = k->i2c_res;
	pi.num_res = 2;
	k->i2c_pdev = platform_device_register_full(&pi);
	if (IS_ERR(k->i2c_pdev)) {
		int r = PTR_ERR(k->i2c_pdev);

		k->i2c_pdev = NULL;
		dev_warn(k->dev, "kk: i2c4 kapi: i2c4 aygiti olusturulamadi (%d)\n", r);
		return r;
	}
	dev_info(k->dev, "kk: i2c4 kapi: i2c4 (%pR, irq %llu) olusturuldu (%u yazma)\n",
		 &k->i2c_res[0], (unsigned long long)k->i2c_res[1].start, k->yazma);
	return 0;
}

static ssize_t kapi_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_i4 *k = dev_get_drvdata(dev);
	struct kk_i4_oku o;
	ssize_t n;

	mutex_lock(&k->kilit);
	kk_i4_oku_al(k, &o);
	n = sysfs_emit(buf, "durum=%s plan=%d yazma=%u perstat2=0x%08x perrststat2=0x%08x b27_saat=%u b27_rst=%u iomg=0x%x/0x%x iocg=0x%x/0x%x g5=%s0x%08x\n",
		       kk_i4_durum_ad[k->durum], k->plan, k->yazma, o.stat2, o.rst2,
		       !!(o.stat2 & KK_I4_BIT), !!(o.rst2 & KK_I4_BIT),
		       o.pmx[0], o.pmx[1], o.cfg[0], o.cfg[1],
		       k->g5_okundu ? "" : "(okunmadi)", k->g5);
	mutex_unlock(&k->kilit);
	return n;
}

static ssize_t kapi_store(struct device *dev, struct device_attribute *a, const char *buf, size_t len)
{
	struct kk_i4 *k = dev_get_drvdata(dev);
	struct kk_i4_io io = { .ctx = k, .rd = kk_i4_rd, .wr = kk_i4_mmio_yaz, .log = kk_i4_log_fn };
	struct kk_i4_oku o;
	int r, plan;

	if (!sysfs_streq(buf, "ac"))
		return -EINVAL;
	mutex_lock(&k->kilit);
	if (k->durum != KK_I4_BEKLIYOR) {
		mutex_unlock(&k->kilit);
		return -EPERM;
	}
	k->durum = KK_I4_DUR;	/* tek seferlik */
	kk_i4_oku_al(k, &o);
	kk_i4_durum_log(k, &o, "ac once");
	plan = kk_i4_plan(&o);
	r = kk_i4_hazirla(&io, plan, &k->yazma);
	kk_i4_oku_al(k, &o);
	kk_i4_durum_log(k, &o, "ac sonra");
	if (r) {
		dev_warn(k->dev, "kk: i2c4 kapi: DUR (%d): %u yazma yapildi; i2c4 olusturulmadi\n", r, k->yazma);
		mutex_unlock(&k->kilit);
		return -EIO;
	}
	r = kk_i4_olustur(k);
	if (!r)
		k->durum = KK_I4_HAZIR;
	mutex_unlock(&k->kilit);
	return r ? -EIO : len;
}
static DEVICE_ATTR_RW(kapi);

static struct attribute *kk_i4_attrs[] = { &dev_attr_kapi.attr, NULL };
ATTRIBUTE_GROUPS(kk_i4);

static int kk_i4_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource r[3];
	struct kk_i4_oku o;
	struct kk_i4 *k;
	int i;

	k = devm_kzalloc(dev, sizeof(*k), GFP_KERNEL);
	if (!k)
		return -ENOMEM;
	k->dev = dev;
	mutex_init(&k->kilit);
	k->durum = KK_I4_DUR;
	platform_set_drvdata(pdev, k);

	k->i2c_np = of_parse_phandle(dev->of_node, "karakutu,i2c", 0);
	if (!k->i2c_np)
		return dev_err_probe(dev, -EINVAL, "kk: i2c4 kapi: karakutu,i2c yok\n");
	for (i = 0; i < 3; i++)
		if (of_address_to_resource(dev->of_node, i, &r[i]))
			goto dt_hata;
	if (of_address_to_resource(k->i2c_np, 0, &k->i2c_res[0]) ||
	    of_irq_to_resource(k->i2c_np, 0, &k->i2c_res[1]) <= 0)
		goto dt_hata;
	if (!kk_i4_taban_ok(r[0].start, resource_size(&r[0]), r[1].start, resource_size(&r[1]),
			    r[2].start, resource_size(&r[2]), k->i2c_res[0].start)) {
		dev_err(dev, "kk: i2c4 kapi: fiziksel tabanlar beklenen degil; HICBIR SEY OKUNMADI\n");
		of_node_put(k->i2c_np);
		return -EINVAL;
	}
	k->b[KK_I4_B_CRG] = devm_ioremap(dev, r[0].start, KK_I4_CRG_BOY);
	k->b[KK_I4_B_PMX] = devm_ioremap(dev, r[1].start, KK_I4_PIN_BOY);
	k->b[KK_I4_B_CFG] = devm_ioremap(dev, r[2].start, KK_I4_PIN_BOY);
	if (!k->b[0] || !k->b[1] || !k->b[2]) {
		of_node_put(k->i2c_np);
		return -ENOMEM;
	}

	dev_info(dev, "kk: i2c4 kapi: basladi (acilista YAZMA YOK; 4-girdilik beyaz liste: PEREN2/PERRSTDIS2 <- BIT(27), iomg 0x048/0x04c <- 1)\n");
	kk_i4_oku_al(k, &o);
	kk_i4_durum_log(k, &o, "acilis");
	k->plan = kk_i4_plan(&o);
	if (k->plan < 0) {
		dev_warn(dev, "kk: i2c4 kapi: DUR (%s); yazma yok, i2c4 olusturulmadi\n",
			 k->plan == KK_I4_DUR_PMX ? "pinmux 0/1 degil" : "pinconf 4.9 degeri degil");
		return 0;
	}
	if (k->plan == 0) {
		dev_info(dev, "kk: i2c4 kapi: kapilar zaten acik (0 yazma)\n");
		if (!kk_i4_olustur(k))
			k->durum = KK_I4_HAZIR;
		return 0;
	}
	k->durum = KK_I4_BEKLIYOR;
	dev_info(dev, "kk: i2c4 kapi: kapali (plan 0x%x); acilista yazilmadi, sysfs 'kapi' <- 'ac' bekleniyor\n", k->plan);
	return 0;

dt_hata:
	of_node_put(k->i2c_np);
	return dev_err_probe(dev, -EINVAL, "kk: i2c4 kapi: DT reg/irq okunamadi\n");
}

static void kk_i4_remove(struct platform_device *pdev)
{
	struct kk_i4 *k = platform_get_drvdata(pdev);

	if (k && k->i2c_pdev)
		platform_device_unregister(k->i2c_pdev);
	if (k)
		of_node_put(k->i2c_np);
}

static const struct of_device_id kk_i4_of[] = {
	{ .compatible = "karakutu,kirin710-i2c4-kapi" },
	{ }
};
MODULE_DEVICE_TABLE(of, kk_i4_of);

static struct platform_driver kk_i4_drv = {
	.probe = kk_i4_probe,
	.remove = kk_i4_remove,
	.driver = { .name = "kk-i2c4-kapi", .of_match_table = kk_i4_of, .dev_groups = kk_i4_groups },
};
module_platform_driver(kk_i4_drv);
MODULE_DESCRIPTION("Kara Kutu: i2c4 kapisi (fusb302; acilista yalniz okuma, sysfs 'ac' ile 4-girdilik beyaz liste)");
MODULE_LICENSE("GPL");
