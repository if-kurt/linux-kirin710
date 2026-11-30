// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G66 GPU-2: Mali-G51 guc alani (genpd saglayici).
 *
 * power_on  = LPM3 IPC enable (mailbox-14) + 4.9 kbase reset_toplevel CRG dizisi + RESET_COMPLETED dogrulamasi
 * power_off = LPM3 IPC disable
 * Akis ve 4.9 kaynak satirlari: kk-gpu2-cekirdek.h ve work/g66/gpu2/TABLO.md. Saf C cekirdek birim testinde derlenir.
 *
 * Varsayilan KILITLI: sysfs "etkin"e 1 yazilmadan power_on donanima dokunmadan -EAGAIN doner (Panfrost probe'u
 * ertelenir; "echo e82c0000.gpu > /sys/bus/platform/drivers_probe" ile yeniden denenir). Etkinlestirme tek yonludur.
 * G68: ON#1/OFF#1 ayrintili satirlar; ON#2+/OFF#2+ konsola yalniz tek ozet satiri (adim sureleri us, ktime); hata/DUR'da ayrintilar dokulur
 * (konsol/fbcon redraw maliyeti: G3 ON#6 zaman asimi). Bekleme degerleri/yazma dizisi/denetimler degismedi.
 * DUR (ack yok/hatali, durum, GPU_ID, RESET_COMPLETED) sonrasi power_on yeniden baslatmaya kadar reddedilir.
 *
 * Yazma kapsami (yalniz): mailbox-14 yazmaclari ve CRG'ye 6 yazma (kk_g2_crg_dizi: 0x34,0xF0,0x84,0x88,0xF0,0x30; sira/deger
 * sabit). GPU'ya yazma YOK (Panfrost yazar). PMCTRL'e yazma YOK (hw_vote atlandi). PMIC/sarj/Type-C/LPM3'e yeni komut YOK.
 * DT dugumu "reg"siz: IPC blogu (e896b000) kk-sensor-okuma ile paylasilir, kaynak istegi yapilmaz.
 * QEMU: DT "karakutu,sahte" ile mailbox/CRG/PMCTRL RAM'deki sahte durumdur; GPU sayfasi (gpu-adres) gercek haritalanir.
 */
#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/stdarg.h>
#include "kk-gpu2-cekirdek.h"

#define KK_G2_TAMPON	8192

static bool otomatik_etkin;
module_param(otomatik_etkin, bool, 0444);
MODULE_PARM_DESC(otomatik_etkin, "yalniz karakutu,sahte iken: acilista etkinlestir (QEMU duman)");

struct kk_g2_ctx {
	struct device *dev;
	struct generic_pm_domain pd;
	struct regmap *pmctrl;
	void __iomem *ipc, *crg, *gpu;
	bool sahte;
	bool etkin;
	bool reddet_logu;
	/* sahte donanim (QEMU) */
	u32 smb[0xA04 / 4];
	u32 s_clk, s_rst, s_iso, s_ack, s_sonuc, s_unlock;
	u32 s_senaryo;		/* 1: ack yok; 2: ack hatali */
	/* sonuc */
	struct mutex kilit;
	struct kk_gpu2 g;
	char tampon[KK_G2_TAMPON];
	int tn;
};

#define KK_G2_SC_ACK_YOK	1
#define KK_G2_SC_ACK_HATALI	2

/* ---------------- gercek ops ---------------- */
static u32 g_mb_oku(void *c, u32 off) { return readl(((struct kk_g2_ctx *)c)->ipc + off); }
static void g_mb_yaz(void *c, u32 v, u32 off) { writel(v, ((struct kk_g2_ctx *)c)->ipc + off); }
static int g_crg_oku(void *c, u32 off, u32 *v) { *v = readl(((struct kk_g2_ctx *)c)->crg + off); return 0; }
static int g_pm_oku(void *c, u32 off, u32 *v) { return regmap_read(((struct kk_g2_ctx *)c)->pmctrl, off, v); }
static int g_pm_yaz(void *c, u32 off, u32 v) { return -EPERM; }	/* GPU-2: PMCTRL'e yazma YOK */
static int g_crg_yaz(void *c, u32 off, u32 v) { writel(v, ((struct kk_g2_ctx *)c)->crg + off); return 0; }
static int g_gpu_oku(void *c, u32 off, u32 *v) { *v = readl(((struct kk_g2_ctx *)c)->gpu + off); return 0; }
static int g_gpu_yaz(void *c, u32 off, u32 v) { writel(v, ((struct kk_g2_ctx *)c)->gpu + off); return 0; }
static int g_gpu_id_oku(void *c, u32 *v) { return g_gpu_oku(c, 0, v); }

/* ---------------- sahte ops (yalniz DT karakutu,sahte) ---------------- */
static u32 s_mb_oku(void *c, u32 off) { return ((struct kk_g2_ctx *)c)->smb[off / 4]; }

static void s_mb_yaz(void *c, u32 v, u32 off)
{
	struct kk_g2_ctx *x = c;
	u32 *mode = &x->smb[KK_G1_MB_MODE(KK_G1_KANAL) / 4];

	if (off == KK_G1_MB_LOCK) {
		x->smb[off / 4] = (v == x->s_unlock) ? 0 : 1;
		return;
	}
	if (off == KK_G1_MB_MODE(KK_G1_KANAL))
		return;
	x->smb[off / 4] = v;
	if (off == KK_G1_MB_SRC(KK_G1_KANAL)) {
		*mode = (*mode & KK_G1_MB_IDLE) ? (*mode & ~KK_G1_MB_IDLE) : KK_G1_MB_IDLE;
	} else if (off == KK_G1_MB_SEND(KK_G1_KANAL)) {
		u32 m0 = x->smb[KK_G1_MB_DATA(KK_G1_KANAL, 0) / 4];

		if (x->s_senaryo == KK_G2_SC_ACK_YOK) {
			/* ack gelmez; ilk enable'da durum da degismez */
			if (m0 == KK_G1_MSG_ENABLE)
				return;
		}
		*mode = KK_G1_MB_ACK;
		if (x->s_senaryo == KK_G2_SC_ACK_HATALI && m0 == KK_G1_MSG_ENABLE)
			x->smb[KK_G1_MB_DATA(KK_G1_KANAL, 0) / 4] = m0 ^ 0x100;
		if (m0 == KK_G1_MSG_ENABLE) {
			x->s_clk |= KK_G1_CLK_MASKE;
			x->s_rst &= ~KK_G1_RST_KAPI;	/* b18-22 reset altinda kalir (cihaz gozlemi) */
			x->s_iso &= ~KK_G1_ISO_BIT;
		} else if (m0 == KK_G1_MSG_DISABLE) {
			x->s_clk &= ~KK_G1_CLK_MASKE;
			x->s_rst |= KK_G1_RST_GUNLUK;
			x->s_iso |= KK_G1_ISO_BIT;
		}
	}
}

static int s_crg_oku(void *c, u32 off, u32 *v)
{
	struct kk_g2_ctx *x = c;

	switch (off) {
	case KK_G1_CRG_PERSTAT3: *v = x->s_clk; return 0;
	case KK_G1_CRG_PERRSTSTAT3: *v = x->s_rst; return 0;
	case KK_G1_CRG_ISOSTAT: *v = x->s_iso; return 0;
	case KK_G1_CRG_PERPWRACK: *v = x->s_ack; return 0;
	}
	return -EINVAL;
}

static int s_crg_yaz(void *c, u32 off, u32 v)
{
	struct kk_g2_ctx *x = c;

	switch (off) {
	case 0x34: x->s_clk &= ~v; break;	/* PERDIS3 */
	case 0x30: x->s_clk |= v; break;	/* PEREN3 */
	case 0x84: x->s_rst |= v; break;	/* PERRSTEN3 */
	case 0x88: x->s_rst &= ~v; break;	/* PERRSTDIS3 */
	case 0xF0: break;			/* CLKDIV18 */
	default: return -EINVAL;
	}
	return 0;
}

static int s_pm_oku(void *c, u32 off, u32 *v)
{
	struct kk_g2_ctx *x = c;

	if (off == KK_G1_PM_HV_SONUC) {
		*v = x->s_sonuc;
		return 0;
	}
	return -EINVAL;
}

/* ---------------- ortak ops ---------------- */
static void g_us(void *c, unsigned int n) { udelay(n); }
static void g_ms(void *c, unsigned int n) { usleep_range(n * 1000, n * 1000 + 500); }
static u64 g_ns(void *c) { return ktime_get_ns(); }

static void g_log(void *c, const char *fmt, ...)
{
	struct kk_g2_ctx *x = c;
	struct va_format vaf;
	va_list ap;
	int n;

	va_start(ap, fmt);
	vaf.fmt = fmt;
	vaf.va = &ap;
	pr_info("%pV", &vaf);
	va_end(ap);
	if (x->tn < KK_G2_TAMPON - 1) {
		va_start(ap, fmt);
		n = vsnprintf(x->tampon + x->tn, KK_G2_TAMPON - x->tn, fmt, ap);
		va_end(ap);
		if (n > 0)
			x->tn = min(x->tn + n, KK_G2_TAMPON - 1);
	}
}

static const struct kk_gpu1_ops kk_g2_gercek1 = {
	.mb_oku = g_mb_oku, .mb_yaz = g_mb_yaz, .crg_oku = g_crg_oku, .pm_oku = g_pm_oku, .pm_yaz = g_pm_yaz,
	.gpu_id_oku = g_gpu_id_oku, .us = g_us, .ms = g_ms, .log = g_log, .ns = g_ns,
};
static const struct kk_gpu2_ops kk_g2_gercek2 = { .crg_yaz = g_crg_yaz, .gpu_oku = g_gpu_oku, .gpu_yaz = g_gpu_yaz };
static const struct kk_gpu1_ops kk_g2_sahte1 = {
	.mb_oku = s_mb_oku, .mb_yaz = s_mb_yaz, .crg_oku = s_crg_oku, .pm_oku = s_pm_oku, .pm_yaz = g_pm_yaz,
	.gpu_id_oku = g_gpu_id_oku, .us = g_us, .ms = g_ms, .log = g_log, .ns = g_ns,
};
static const struct kk_gpu2_ops kk_g2_sahte2 = { .crg_yaz = s_crg_yaz, .gpu_oku = g_gpu_oku, .gpu_yaz = g_gpu_yaz };

/* ---------------- genpd ---------------- */
static int kk_g2_pd_on(struct generic_pm_domain *pd)
{
	struct kk_g2_ctx *x = container_of(pd, struct kk_g2_ctx, pd);
	int r;

	mutex_lock(&x->kilit);
	if (!x->etkin) {
		if (!x->reddet_logu) {
			x->reddet_logu = true;
			dev_info(x->dev, "kk: gpu2: KILITLI: power_on reddedildi (etkin'e 1 yazilmadi); donanima dokunulmadi\n");
		}
		mutex_unlock(&x->kilit);
		return -EAGAIN;
	}
	r = kk_g2_ac(&x->g);
	mutex_unlock(&x->kilit);
	return r ? -EIO : 0;
}

static int kk_g2_pd_off(struct generic_pm_domain *pd)
{
	struct kk_g2_ctx *x = container_of(pd, struct kk_g2_ctx, pd);

	mutex_lock(&x->kilit);
	kk_g2_kapat(&x->g);
	mutex_unlock(&x->kilit);
	return 0;
}

/* ---------------- sysfs ---------------- */
static ssize_t etkin_store(struct device *dev, struct device_attribute *a, const char *buf, size_t n)
{
	struct kk_g2_ctx *x = dev_get_drvdata(dev);

	if (n < 1 || buf[0] != '1' || (n > 1 && buf[1] != '\n'))
		return -EINVAL;
	mutex_lock(&x->kilit);
	if (!x->etkin) {
		x->etkin = true;
		dev_info(dev, "kk: gpu2: ETKIN (tek yonlu); power_on artik donanima dokunur\n");
	}
	mutex_unlock(&x->kilit);
	return n;
}
static DEVICE_ATTR_WO(etkin);

static ssize_t durum_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_g2_ctx *x = dev_get_drvdata(dev);
	ssize_t n;

	mutex_lock(&x->kilit);
	n = sysfs_emit(buf, "etkin=%d dur=%d neden=\"%s\" acik=%d on_n=%u enable_gond=%d disable_gond=%d crg_n=%d crg_ihlal=%d gpu_oku_n=%d gpu_ihlal=%d gpu_yaz_n=%d reset_tamam=%d gpu_id=0x%08x\n%s",
		       x->etkin, x->g.dur, x->g.dur_neden ? x->g.dur_neden : "", x->g.acik, x->g.sira, x->g.g.gond[0], x->g.g.gond[1],
		       x->g.crg_n, x->g.crg_ihlal, x->g.gpu_oku_n, x->g.gpu_ihlal, x->g.gpu_yaz_n, x->g.reset_tamam, x->g.g.gpu_id, x->tampon);
	mutex_unlock(&x->kilit);
	return n;
}
static DEVICE_ATTR_RO(durum);

static int kk_gpu2_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct kk_g2_ctx *x;
	u32 v[2];
	int r;

	x = devm_kzalloc(dev, sizeof(*x), GFP_KERNEL);
	if (!x)
		return -ENOMEM;
	x->dev = dev;
	mutex_init(&x->kilit);
	x->sahte = of_property_read_bool(np, "karakutu,sahte");
	x->g.g.c = x;
	if (of_property_read_u32(np, "karakutu,ipc-unlock", &x->g.g.unlock))
		return dev_err_probe(dev, -EINVAL, "kk: gpu2: ipc-unlock yok\n");
	/* cihazda adres sabit; yalniz karakutu,sahte (QEMU) bellek sayfasinda serbest */
	if (of_property_read_u32_array(np, "karakutu,gpu-adres", v, 2) || v[1] != 0x1000 || (!x->sahte && v[0] != 0xe82c0000))
		return dev_err_probe(dev, -EINVAL, "kk: gpu2: karakutu,gpu-adres <0xe82c0000 0x1000> degil\n");
	x->gpu = devm_ioremap(dev, v[0], v[1]);	/* kaynak istegi yok: Panfrost 0x4000'i kendisi ister */
	if (!x->gpu)
		return -ENOMEM;
	if (x->sahte) {
		x->g.g.op = &kk_g2_sahte1;
		x->g.op2 = &kk_g2_sahte2;
		x->s_unlock = x->g.g.unlock;
		x->smb[KK_G1_MB_MODE(KK_G1_KANAL) / 4] = KK_G1_MB_IDLE;
		x->smb[KK_G1_MB_LOCK / 4] = 1;
		x->s_clk = 0; x->s_rst = KK_G1_RST_GUNLUK; x->s_iso = KK_G1_ISO_BIT; x->s_ack = 0x0007fc28;
		x->s_sonuc = 0x00190000;
		of_property_read_u32(np, "karakutu,sahte-senaryo", &x->s_senaryo);
		dev_info(dev, "kk: gpu2: SAHTE mod (mailbox/CRG sahte; GPU sayfasi gercek haritali); senaryo=%u\n", x->s_senaryo);
	} else {
		x->g.g.op = &kk_g2_gercek1;
		x->g.op2 = &kk_g2_gercek2;
		x->pmctrl = syscon_regmap_lookup_by_phandle(np, "karakutu,pmctrl");
		if (IS_ERR(x->pmctrl))
			return dev_err_probe(dev, PTR_ERR(x->pmctrl), "kk: gpu2: pmctrl syscon yok\n");
		if (of_property_read_u32_array(np, "karakutu,ipc-adres", v, 2) || v[0] != 0xe896b000 || v[1] != 0x1000)
			return dev_err_probe(dev, -EINVAL, "kk: gpu2: karakutu,ipc-adres <0xe896b000 0x1000> degil\n");
		x->ipc = devm_ioremap(dev, v[0], v[1]);
		if (!x->ipc)
			return -ENOMEM;
		if (of_property_read_u32_array(np, "karakutu,crg-adres", v, 2) || v[0] != 0xfff35000 || v[1] != 0x1000)
			return dev_err_probe(dev, -EINVAL, "kk: gpu2: karakutu,crg-adres <0xfff35000 0x1000> degil\n");
		x->crg = devm_ioremap(dev, v[0], v[1]);
		if (!x->crg)
			return -ENOMEM;
	}
	platform_set_drvdata(pdev, x);
	x->pd.name = "kk-g3d";
	x->pd.power_on = kk_g2_pd_on;
	x->pd.power_off = kk_g2_pd_off;
	r = pm_genpd_init(&x->pd, NULL, true);
	if (r)
		return r;
	r = of_genpd_add_provider_simple(np, &x->pd);
	if (r) {
		pm_genpd_remove(&x->pd);
		return dev_err_probe(dev, r, "kk: gpu2: genpd saglayici eklenemedi\n");
	}
	device_create_file(dev, &dev_attr_etkin);
	device_create_file(dev, &dev_attr_durum);
	dev_info(dev, "kk: gpu2: hazir (KILITLI; /sys/devices/platform/%s/etkin'e 1 yazilinca power_on donanima dokunur)\n", dev_name(dev));
	if (x->sahte && otomatik_etkin) {
		x->etkin = true;
		dev_info(dev, "kk: gpu2: ETKIN (otomatik_etkin, yalniz sahte)\n");
	}
	return 0;
}

static const struct of_device_id kk_gpu2_eslesme[] = {
	{ .compatible = "karakutu,kirin710-gpu2-pd" },
	{ }
};

static struct platform_driver kk_gpu2_driver = {
	.probe = kk_gpu2_probe,
	.driver = {
		.name = "kk-gpu2-pd",
		.of_match_table = kk_gpu2_eslesme,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(kk_gpu2_driver);
