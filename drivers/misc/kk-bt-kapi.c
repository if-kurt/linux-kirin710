// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G153-B: Hi1102 BFGX UART4 (0xfdf01000, /dev/ttyAMA4) kapisi.
 *
 * - Acilista SIFIR YAZMA: yalniz CRG (+0x28, +0x2c, +0x80, +0xf4), IOMG (+0x74..+0x80)
 *   ve IOCG (+0x7c..+0x88) okur; 0xfdf01000'a HIC DOKUNMAZ / OKUMAZ.
 * - sysfs "kapi" <- "ac": W1-W5 beyaz listesini "yalniz ...sa" kapilariyla ve geri
 *   okumayla uygular; PERCLKEN2 b14==1 && PERSTAT2 b14==1 && PERRSTSTAT2 b14==0
 *   dogrulandiktan SONRA 0xfdf01000 PID/CID okuyup amba_device (PL011 -> /dev/ttyAMA4)
 *   olusturur.
 * - sysfs "kapi" <- "kapa": amba_device_unregister() + W3/W2/W1/W4/W5 ters sirada
 *   geri alma.
 * - Ortak guc (gpio3.6), PMIC 0x3E ve gpio28 (W7) bu surucude YOKTUR.
 */
#include <linux/amba/bus.h>
#include <linux/atomic.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/types.h>
#include "kk-bt-karar.h"

enum { KK_BT_KAPALI = 0, KK_BT_ACIK = 1 };

struct kk_bt {
	struct device *dev;
	void __iomem *b[3];		/* crg, pmx, cfg */
	struct resource uart_res;
	struct device_node *uart_np;
	struct amba_device *uart_adev;
	struct mutex kilit;
	struct kk_bt_kayit kay;
	int durum;
	unsigned int yazma;
	u32 pid, cid;
	int id_okundu;
};

static atomic_t kk_bt_hazir_bayrak = ATOMIC_INIT(0);

int kk_bt_kapi_hazir(void)
{
	return atomic_read(&kk_bt_hazir_bayrak) != 0;
}
EXPORT_SYMBOL_GPL(kk_bt_kapi_hazir);

static u32 kk_bt_rd(void *ctx, int blok, u32 off)
{
	struct kk_bt *k = ctx;
	u32 sinir = (blok == KK_BT_B_CRG) ? KK_BT_CRG_BOY : KK_BT_PIN_BOY;

	if (WARN_ON_ONCE(blok < 0 || blok > 2 || off + 4u > sinir))
		return 0xdeadbeef;
	return readl(k->b[blok] + off);
}

/* TEK MMIO yazma noktasi: W1-W5 beyaz listesi iki kat denetlenir */
static noinline void kk_bt_mmio_yaz(void *ctx, int blok, u32 off, u32 val)
{
	struct kk_bt *k = ctx;

	if (WARN_ON(!kk_bt_yazma_izinli(blok, off, val, &k->kay)))
		return;
	writel(val, k->b[blok] + off);
}

static void kk_bt_log_fn(void *ctx, const char *satir)
{
	struct kk_bt *k = ctx;

	dev_info(k->dev, "kk: bt kapi: %s\n", satir);
}

static void kk_bt_oku_al(struct kk_bt *k, struct kk_bt_oku *o)
{
	int i;

	o->clken2 = kk_bt_rd(k, KK_BT_B_CRG, KK_BT_PERCLKEN2);
	o->stat2  = kk_bt_rd(k, KK_BT_B_CRG, KK_BT_PERSTAT2);
	o->rst2   = kk_bt_rd(k, KK_BT_B_CRG, KK_BT_PERRSTSTAT2);
	o->clkmux = kk_bt_rd(k, KK_BT_B_CRG, KK_BT_CLKMUX_UARTH);
	o->clkdiv = kk_bt_rd(k, KK_BT_B_CRG, KK_BT_CLKDIV_UARTH);
	o->clkgt  = kk_bt_rd(k, KK_BT_B_CRG, KK_BT_CLKGT_UARTH);
	for (i = 0; i < 4; i++) {
		o->pmx[i] = kk_bt_rd(k, KK_BT_B_PMX, (u32)(i * 4));
		o->cfg[i] = kk_bt_rd(k, KK_BT_B_CFG, (u32)(i * 4));
	}
}

static void kk_bt_durum_log(struct kk_bt *k, const struct kk_bt_oku *o, const char *an)
{
	dev_info(k->dev,
		 "kk: bt kapi [%s]: PERCLKEN2=0x%08x PERSTAT2=0x%08x b14=%u PERRSTSTAT2=0x%08x b14=%u CLKMUX(+0xac)=0x%08x b4=%u CLKDIV(+0xb0)=0x%08x div=%u CLKGT(+0xf4)=0x%08x b11=%u iomg=%x/%x/%x/%x iocg=%02x/%02x/%02x/%02x yazma=%u\n",
		 an, o->clken2, o->stat2, !!(o->stat2 & KK_BT_UART4_BIT),
		 o->rst2, !!(o->rst2 & KK_BT_UART4_BIT),
		 o->clkmux, !!(o->clkmux & KK_BT_CLKMUX_BIT),
		 o->clkdiv, (o->clkdiv & KK_BT_CLKDIV_MASKE) >> KK_BT_CLKDIV_SHIFT,
		 o->clkgt, !!(o->clkgt & KK_BT_CLKGT_BIT),
		 o->pmx[0], o->pmx[1], o->pmx[2], o->pmx[3],
		 o->cfg[0], o->cfg[1], o->cfg[2], o->cfg[3], k->yazma);
}

static int kk_bt_uart_olustur(struct kk_bt *k)
{
	struct kk_bt_oku o;
	struct amba_device *adev;
	void __iomem *u;
	u32 pid = 0, cid = 0;
	int i, r;

	kk_bt_oku_al(k, &o);
	if (!kk_bt_uart_okunur(o.clken2, o.stat2, o.rst2)) {
		dev_err(k->dev, "kk: bt kapi: DUR: W2+W3 dogrulanmadan UART4 okunmaz!\n");
		return -EIO;
	}

	/* W2+W3 dogrulandi -> 0xfdf01000 PID/CID okunabilir */
	u = ioremap(k->uart_res.start, resource_size(&k->uart_res));
	if (!u)
		return -ENOMEM;
	for (i = 0; i < 4; i++) {
		pid |= (readl(u + 0xfe0 + i * 4) & 0xffu) << (i * 8);
		cid |= (readl(u + 0xff0 + i * 4) & 0xffu) << (i * 8);
	}
	iounmap(u);
	k->pid = pid;
	k->cid = cid;
	k->id_okundu = 1;
	dev_info(k->dev, "kk: bt kapi: UART4 (0x%llx) PID=0x%08x CID=0x%08x\n",
		 (unsigned long long)k->uart_res.start, pid, cid);
	if (cid != 0xb105f00du) {
		dev_err(k->dev, "kk: bt kapi: beklenmeyen PrimeCell CID 0x%08x (beklenen 0xb105f00d)\n", cid);
		return -ENODEV;
	}

	adev = amba_device_alloc("fdf01000.serial", k->uart_res.start,
				 resource_size(&k->uart_res));
	if (!adev)
		return -ENOMEM;
	adev->dev.coherent_dma_mask = DMA_BIT_MASK(32);
	adev->dev.dma_mask = &adev->dev.coherent_dma_mask;
	adev->dev.parent = k->dev;
	device_set_node(&adev->dev, of_fwnode_handle(k->uart_np));
	adev->periphid = pid;

	r = amba_device_add(adev, &iomem_resource);
	if (r) {
		dev_err(k->dev, "kk: bt kapi: amba_device_add basarisiz (%d)\n", r);
		amba_device_put(adev);
		return r;
	}
	k->uart_adev = adev;
	atomic_set(&kk_bt_hazir_bayrak, 1);
	dev_info(k->dev, "kk: bt kapi: UART4 AMBA aygiti olusturuldu (yazma=%u)\n", k->yazma);
	return 0;
}

static ssize_t kapi_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_bt *k = dev_get_drvdata(dev);
	struct kk_bt_oku o;
	ssize_t n;

	mutex_lock(&k->kilit);
	kk_bt_oku_al(k, &o);
	n = sysfs_emit(buf,
		       "durum=%s yazma=%u biz_actik=0x%x perclken2=0x%08x perstat2=0x%08x b14_saat=%u perrststat2=0x%08x b14_rst=%u clkmux=0x%08x b4_mux=%u clkdiv=0x%08x div=%u clkgt=0x%08x b11_gt=%u iomg=%x/%x/%x/%x iocg=%02x/%02x/%02x/%02x pid=%s0x%08x cid=0x%08x\n",
		       k->durum == KK_BT_ACIK ? "ACIK" : "KAPALI",
		       k->yazma, k->kay.biz_actik,
		       o.clken2, o.stat2, !!(o.stat2 & KK_BT_UART4_BIT),
		       o.rst2, !!(o.rst2 & KK_BT_UART4_BIT),
		       o.clkmux, !!(o.clkmux & KK_BT_CLKMUX_BIT),
		       o.clkdiv, (o.clkdiv & KK_BT_CLKDIV_MASKE) >> KK_BT_CLKDIV_SHIFT,
		       o.clkgt, !!(o.clkgt & KK_BT_CLKGT_BIT),
		       o.pmx[0], o.pmx[1], o.pmx[2], o.pmx[3],
		       o.cfg[0], o.cfg[1], o.cfg[2], o.cfg[3],
		       k->id_okundu ? "" : "(okunmadi)", k->pid, k->cid);
	mutex_unlock(&k->kilit);
	return n;
}

static ssize_t kapi_store(struct device *dev, struct device_attribute *a,
			  const char *buf, size_t len)
{
	struct kk_bt *k = dev_get_drvdata(dev);
	struct kk_bt_io io = { .ctx = k, .rd = kk_bt_rd, .wr = kk_bt_mmio_yaz, .log = kk_bt_log_fn };
	struct kk_bt_oku o;
	int r;

	mutex_lock(&k->kilit);
	if (sysfs_streq(buf, "ac")) {
		if (k->durum == KK_BT_ACIK) {
			mutex_unlock(&k->kilit);
			return len;
		}
		kk_bt_oku_al(k, &o);
		kk_bt_durum_log(k, &o, "ac once");
		r = kk_bt_hazirla(&io, &o, &k->kay, &k->yazma);
		kk_bt_oku_al(k, &o);
		kk_bt_durum_log(k, &o, "ac sonra");
		if (r) {
			dev_warn(k->dev, "kk: bt kapi: ac basarisiz (%d); geri alindi\n", r);
			mutex_unlock(&k->kilit);
			return -EIO;
		}
		r = kk_bt_uart_olustur(k);
		if (r) {
			kk_bt_geri_al(&io, &k->kay, &k->yazma);
			mutex_unlock(&k->kilit);
			return r;
		}
		k->durum = KK_BT_ACIK;
		mutex_unlock(&k->kilit);
		return len;
	}
	if (sysfs_streq(buf, "kapa")) {
		if (k->durum == KK_BT_KAPALI) {
			mutex_unlock(&k->kilit);
			return len;
		}
		atomic_set(&kk_bt_hazir_bayrak, 0);
		if (k->uart_adev) {
			amba_device_unregister(k->uart_adev);
			k->uart_adev = NULL;
		}
		r = kk_bt_geri_al(&io, &k->kay, &k->yazma);
		kk_bt_oku_al(k, &o);
		kk_bt_durum_log(k, &o, "kapa sonra");
		k->durum = KK_BT_KAPALI;
		mutex_unlock(&k->kilit);
		return r ? -EIO : len;
	}
	mutex_unlock(&k->kilit);
	return -EINVAL;
}
static DEVICE_ATTR_RW(kapi);

static struct attribute *kk_bt_attrs[] = { &dev_attr_kapi.attr, NULL };
ATTRIBUTE_GROUPS(kk_bt);

static int kk_bt_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource r[3];
	struct kk_bt_oku o;
	struct kk_bt *k;
	int i;

	k = devm_kzalloc(dev, sizeof(*k), GFP_KERNEL);
	if (!k)
		return -ENOMEM;
	k->dev = dev;
	mutex_init(&k->kilit);
	k->durum = KK_BT_KAPALI;
	platform_set_drvdata(pdev, k);

	k->uart_np = of_parse_phandle(dev->of_node, "karakutu,uart", 0);
	if (!k->uart_np)
		return dev_err_probe(dev, -EINVAL, "kk: bt kapi: karakutu,uart yok\n");
	for (i = 0; i < 3; i++)
		if (of_address_to_resource(dev->of_node, i, &r[i]))
			goto dt_hata;
	if (of_address_to_resource(k->uart_np, 0, &k->uart_res))
		goto dt_hata;
	if (!kk_bt_taban_ok(r[0].start, resource_size(&r[0]),
			    r[1].start, resource_size(&r[1]),
			    r[2].start, resource_size(&r[2]),
			    k->uart_res.start)) {
		dev_err(dev, "kk: bt kapi: DT taban/boyut beklenen degil\n");
		goto dt_hata;
	}
	for (i = 0; i < 3; i++) {
		/* ioremap (devm_ioremap_resource degil: CRG/IOMG/IOCG baska suruculerle paylasilir) */
		k->b[i] = devm_ioremap(dev, r[i].start, resource_size(&r[i]));
		if (!k->b[i]) {
			of_node_put(k->uart_np);
			return -ENOMEM;
		}
	}

	/* Acilista YALNIZ OKUMA (yazma=0); 0xfdf01000'a HIC DOKUNULMAZ */
	kk_bt_oku_al(k, &o);
	kk_bt_durum_log(k, &o, "acilis yazma=0");
	return 0;

dt_hata:
	of_node_put(k->uart_np);
	return -EINVAL;
}

static void kk_bt_remove(struct platform_device *pdev)
{
	struct kk_bt *k = platform_get_drvdata(pdev);

	if (k) {
		atomic_set(&kk_bt_hazir_bayrak, 0);
		if (k->uart_adev) {
			amba_device_unregister(k->uart_adev);
			k->uart_adev = NULL;
		}
		if (k->uart_np)
			of_node_put(k->uart_np);
	}
}

static const struct of_device_id kk_bt_of[] = {
	{ .compatible = "karakutu,kirin710-bt-kapi" },
	{}
};

static struct platform_driver kk_bt_drv = {
	.probe  = kk_bt_probe,
	.remove = kk_bt_remove,
	.driver = {
		.name = "kk-bt-kapi",
		.of_match_table = kk_bt_of,
		.dev_groups = kk_bt_groups,
	},
};
builtin_platform_driver(kk_bt_drv);
