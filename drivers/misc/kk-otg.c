// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G150 (Part C, G149 B1 onayli): USB host (OTG) surucusu (fusb302 @i2c4 0x22).
 * - Acilista HICBIR YAZMA YAPMAZ: yalniz O1 DeviceID (0x01) ve O2 durum yazmaclarini
 *   (0x3c/0x3d/0x40/0x41, 0x02/0x08/0x0b) okur ve kmsg'ye yazar.
 * - KAPALI durumda SIFIR zamanlayici, SIFIR I2C, SIFIR uyanma.
 * - Tum karar ve koruma kurallari kk-otg-karar.h (birim testli tek dogruluk kaynagi) icindedir:
 *     * Boost yalniz vbus==0'da, 500 mA (kod 3), OCP'de kapat+kilitle (yeniden deneme YOK).
 *     * 6 opt-param + 0x80 once okunur/kaydedilir, kapanista geri yazilir ve geri okunur.
 *     * Giris: pil >= %50, pil < 35 C, SoC < 50 C.
 *     * kablo_guvenli sysfs: 5 canli geri okuma (0x80 b6==0, STATUS0 b6==0,
 *       Switches0==0x03, Control2 TOGGLE==0, Power==0x01) -> KABLO_GUVENLI=1/0.
 * - Yasakli yazmaclar (hi6523 0x0c; fusb302 0x3e/0x3f/0x42/0x43) derlenmis beyaz listede engellidir.
 */
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/usb/role.h>
#include <linux/workqueue.h>
#include "kk-otg.h"
#include "kk-otg-karar.h"
#include "kk-sarj.h"

#define KK_FUSB_ADRES	0x22
#define KK_OTG_TIK_MS	200

static const char * const kk_otg_hal_ad[] = { "KAPALI", "TARIYOR", "ACIK", "KILITLI" };
static const char * const kk_otg_neden_ad[] = {
	"yok", "kullanici", "vbus_var", "pil_dusuk", "sicaklik",
	"rd_kayip", "boost_hata", "i2c_hata", "zaman_asimi", "sigorta"
};

struct kk_otg_dev {
	struct i2c_client *c;
	struct device_node *dwc3_np;
	struct usb_role_switch *role_sw;
	struct delayed_work tik;
	struct mutex kilit;
	struct kk_otg_durum st;
	struct kk_otg_arka arka;
	u8 init_devid, init_st0a, init_st1a, init_st0, init_st1;
	u8 init_sw0, init_ctl2, init_pwr;
	bool init_ok;
	int son_rol;
};

static DEFINE_MUTEX(kk_otg_hi_kilit);
static struct kk_otg_hi_uc kk_otg_hi_uc;
static bool kk_otg_hi_var;
static struct kk_otg_dev *kk_otg_tek;

void kk_otg_hi_kaydet(const struct kk_otg_hi_uc *uc)
{
	mutex_lock(&kk_otg_hi_kilit);
	if (uc && uc->oku && uc->yaz) {
		kk_otg_hi_uc = *uc;
		kk_otg_hi_var = true;
	}
	mutex_unlock(&kk_otg_hi_kilit);
}
EXPORT_SYMBOL_GPL(kk_otg_hi_kaydet);

void kk_otg_hi_birak(void)
{
	mutex_lock(&kk_otg_hi_kilit);
	kk_otg_hi_var = false;
	memset(&kk_otg_hi_uc, 0, sizeof(kk_otg_hi_uc));
	mutex_unlock(&kk_otg_hi_kilit);
}
EXPORT_SYMBOL_GPL(kk_otg_hi_birak);

static int kk_otg_cb_hi_oku(void *ctx, u8 reg, u8 *val)
{
	int r = -ENODEV;

	if (!kk_otg_hi_oku_izinli(reg))
		return -EPERM;
	mutex_lock(&kk_otg_hi_kilit);
	if (kk_otg_hi_var && kk_otg_hi_uc.oku)
		r = kk_otg_hi_uc.oku(kk_otg_hi_uc.ctx, reg, val);
	mutex_unlock(&kk_otg_hi_kilit);
	return r;
}

static noinline int kk_otg_cb_hi_yaz(void *ctx, u8 reg, u8 val)
{
	int r = -ENODEV;

	if (WARN_ON(!kk_otg_hi_yaz_izinli(reg)))
		return -EPERM;
	mutex_lock(&kk_otg_hi_kilit);
	if (kk_otg_hi_var && kk_otg_hi_uc.yaz)
		r = kk_otg_hi_uc.yaz(kk_otg_hi_uc.ctx, reg, val);
	mutex_unlock(&kk_otg_hi_kilit);
	return r;
}

static int kk_otg_cb_fusb_oku(void *ctx, u8 reg, u8 *val)
{
	struct kk_otg_dev *d = ctx;
	int r;

	if (!kk_otg_fusb_oku_izinli(reg))
		return -EPERM;
	r = i2c_smbus_read_byte_data(d->c, reg);
	if (r < 0)
		return r;
	*val = (u8)r;
	return 0;
}

static noinline int kk_otg_cb_fusb_yaz(void *ctx, u8 reg, u8 val)
{
	struct kk_otg_dev *d = ctx;

	if (WARN_ON(!kk_otg_fusb_yaz_izinli(reg)))
		return -EPERM;
	return i2c_smbus_write_byte_data(d->c, reg, val);
}

static void kk_otg_cb_rol(void *ctx, int host)
{
	struct kk_otg_dev *d = ctx;
	int r;

	if (!d->role_sw && d->dwc3_np) {
		struct usb_role_switch *sw = fwnode_usb_role_switch_get(of_fwnode_handle(d->dwc3_np));

		if (!IS_ERR_OR_NULL(sw))
			d->role_sw = sw;
	}
	if (!d->role_sw) {
		dev_warn(&d->c->dev, "kk: otg: usb_role_switch yok (istek host=%d)\n", host);
		return;
	}
	r = usb_role_switch_set_role(d->role_sw, host ? USB_ROLE_HOST : USB_ROLE_DEVICE);
	d->son_rol = host;
	dev_info(&d->c->dev, "kk: otg: dwc3 rol -> %s (r=%d)\n", host ? "HOST" : "DEVICE", r);
}

static void kk_otg_cb_sarj(void *ctx, int aktif)
{
	kk_sarj_otg_ayarla(!!aktif);
}

static void kk_otg_cb_log(void *ctx, const char *satir)
{
	struct kk_otg_dev *d = ctx;

	dev_info(&d->c->dev, "kk: otg: %s\n", satir);
}

static void kk_otg_girdi_topla(struct kk_otg_girdi *g)
{
	int vbus = -1, yuzde = -1, vbat = 0, ibat = 0, pil_mc = 0, soc_mc = 0;
	bool pil_ok = false, soc_ok = false;

	memset(g, 0, sizeof(*g));
	g->simdi_ms = jiffies_to_msecs(jiffies);
	if (kk_sarj_otg_bilgi(&vbus, &yuzde) == 0) {
		g->sarj_vbus = vbus;
		g->pil_yuzde = yuzde;
	} else {
		g->sarj_vbus = -1;
		g->pil_yuzde = -1;
	}
	if (kk_sensor_pil(&vbat, &ibat, &pil_mc, &pil_ok) == 0) {
		g->vbat_mv = vbat;
		g->pil_mc = pil_mc;
	}
	if (kk_sensor_soc_max(&soc_mc, &soc_ok) == 0)
		g->soc_mc = soc_mc;
	g->sic_gecerli = (pil_ok && soc_ok) ? 1 : 0;
}

static void kk_otg_tik_is(struct work_struct *w)
{
	struct kk_otg_dev *d = container_of(to_delayed_work(w), struct kk_otg_dev, tik);
	struct kk_otg_girdi g;
	enum kk_otg_hal once;

	mutex_lock(&d->kilit);
	once = d->st.hal;
	if (once != KK_OTG_TARIYOR && once != KK_OTG_ACIK) {
		mutex_unlock(&d->kilit);
		return;
	}
	kk_otg_girdi_topla(&g);
	kk_otg_adim(&d->st, &d->arka, &g);
	if (d->st.hal != once)
		dev_info(&d->c->dev, "kk: otg: hal %s -> %s (neden=%s cc=%d boost=%d)\n",
			 kk_otg_hal_ad[once], kk_otg_hal_ad[d->st.hal],
			 kk_otg_neden_ad[d->st.son_neden], d->st.cc_hat, d->st.boost_aktif);
	if (d->st.hal == KK_OTG_TARIYOR || d->st.hal == KK_OTG_ACIK)
		schedule_delayed_work(&d->tik, msecs_to_jiffies(KK_OTG_TIK_MS));
	mutex_unlock(&d->kilit);
}

void kk_otg_sigorta_kes(void)
{
	struct kk_otg_dev *d = READ_ONCE(kk_otg_tek);

	if (!d)
		return;
	if (d->st.hal == KK_OTG_KAPALI && !d->st.boost_aktif && !d->st.opt_kayitli)
		return;
	if (mutex_trylock(&d->kilit)) {
		kk_otg_sigorta(&d->st, &d->arka);
		mutex_unlock(&d->kilit);
	} else {
		/* Kilit mesgulse en azindan boost b6=0 yazmayi dene */
		u8 v = 0;

		if (kk_otg_cb_hi_oku(d, KK_HI_OTG_REG0, &v) == 0 && (v & KK_HI_OTG_EN_BIT))
			(void)kk_otg_cb_hi_yaz(d, KK_HI_OTG_REG0, (u8)(v & ~KK_HI_OTG_EN_BIT));
	}
}
EXPORT_SYMBOL_GPL(kk_otg_sigorta_kes);

static ssize_t durum_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_otg_dev *d = dev_get_drvdata(dev);
	struct kk_otg_girdi g;
	u8 st0a = 0, st1a = 0, st0 = 0, st1 = 0;
	int fr;
	ssize_t n;

	mutex_lock(&d->kilit);
	kk_otg_girdi_topla(&g);
	fr = (kk_otg_cb_fusb_oku(d, KK_FUSB_STATUS0A, &st0a) == 0 &&
	      kk_otg_cb_fusb_oku(d, KK_FUSB_STATUS1A, &st1a) == 0 &&
	      kk_otg_cb_fusb_oku(d, KK_FUSB_STATUS0, &st0) == 0 &&
	      kk_otg_cb_fusb_oku(d, KK_FUSB_STATUS1, &st1) == 0) ? 0 : -1;
	n = sysfs_emit(buf,
		       "hal=%s neden=%s kuru=%d cc=%d rd_kuru=%d boost=%d rol=%s hi_uc=%d | "
		       "vbus=%d yuzde=%d vbat=%d pil_mc=%d soc_mc=%d sic_ok=%d | "
		       "yazma=%u wdt=%u geri_hata=%u opt_kayit=%d | "
		       "init_devid=0x%02x fusb(ok=%d st0a=0x%02x st1a=0x%02x st0=0x%02x st1=0x%02x)\n",
		       kk_otg_hal_ad[d->st.hal], kk_otg_neden_ad[d->st.son_neden],
		       d->st.kuru_mod, d->st.cc_hat, d->st.rd_goruldu_cc, d->st.boost_aktif,
		       d->son_rol ? "HOST" : "DEVICE", kk_otg_hi_var ? 1 : 0,
		       g.sarj_vbus, g.pil_yuzde, g.vbat_mv, g.pil_mc, g.soc_mc, g.sic_gecerli,
		       d->st.yazma_say, d->st.wdt_besle_say, d->st.geri_alma_hata, d->st.opt_kayitli,
		       d->init_devid, fr == 0 ? 1 : 0, st0a, st1a, st0, st1);
	mutex_unlock(&d->kilit);
	return n;
}
static DEVICE_ATTR_RO(durum);

/* G149 B1 kosul 6: 5 canli geri okuma dogrulamasi (KABLO_GUVENLI=1 olmadan kablo takilmaz) */
static ssize_t kablo_guvenli_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_otg_dev *d = dev_get_drvdata(dev);
	struct kk_otg_kablo_kontrol kk;
	ssize_t n;

	mutex_lock(&d->kilit);
	kk_otg_kablo_guvenli_kontrol(&d->arka, &kk);
	n = sysfs_emit(buf,
		       "KABLO_GUVENLI=%d okuma_hata=%d hi_80=0x%02x(b6=%u) hi_06=0x%02x(otg_on=%u) "
		       "fusb_02=0x%02x(bek=0x03) fusb_08=0x%02x(tog=%u) fusb_0b=0x%02x(bek=0x01)\n",
		       kk.guvenli, kk.okuma_hata,
		       kk.hi_80, !!(kk.hi_80 & KK_HI_OTG_EN_BIT),
		       kk.hi_06, !!(kk.hi_06 & KK_HI_STATUS0_OTG_ON),
		       kk.fusb_02, kk.fusb_08, !!(kk.fusb_08 & KK_FUSB_CTL2_TOG_BIT),
		       kk.fusb_0b);
	mutex_unlock(&d->kilit);
	return n;
}
static DEVICE_ATTR_RO(kablo_guvenli);

static ssize_t komut_store(struct device *dev, struct device_attribute *a, const char *buf, size_t len)
{
	struct kk_otg_dev *d = dev_get_drvdata(dev);
	struct kk_otg_girdi g;
	int r = 0;

	mutex_lock(&d->kilit);
	if (sysfs_streq(buf, "kapat")) {
		cancel_delayed_work(&d->tik);
		kk_otg_kapat(&d->st, &d->arka, KK_OTG_N_KULLANICI, 0);
		dev_info(&d->c->dev, "kk: otg: kullanici kapat (geri_hata=%u)\n", d->st.geri_alma_hata);
	} else if (sysfs_streq(buf, "tara_kuru") || sysfs_streq(buf, "baslat")) {
		int kuru = sysfs_streq(buf, "tara_kuru") ? 1 : 0;

		if (d->st.hal == KK_OTG_TARIYOR || d->st.hal == KK_OTG_ACIK) {
			r = -EBUSY;
		} else {
			kk_otg_girdi_topla(&g);
			r = kk_otg_baslat_kip(&d->st, &d->arka, &g, kuru);
			if (r == 0) {
				dev_info(&d->c->dev, "kk: otg: %s basladi (vbus=%d yuzde=%d vbat=%d pil=%d soc=%d)\n",
					 kuru ? "tara_kuru" : "baslat", g.sarj_vbus, g.pil_yuzde,
					 g.vbat_mv, g.pil_mc, g.soc_mc);
				schedule_delayed_work(&d->tik, msecs_to_jiffies(KK_OTG_TIK_MS));
			} else {
				dev_warn(&d->c->dev, "kk: otg: %s reddedildi (r=%d neden=%s vbus=%d yuzde=%d pil=%d soc=%d)\n",
					 kuru ? "tara_kuru" : "baslat", r, kk_otg_neden_ad[d->st.son_neden],
					 g.sarj_vbus, g.pil_yuzde, g.pil_mc, g.soc_mc);
				r = -EPERM;
			}
		}
	} else if (sysfs_streq(buf, "kilit_ac")) {
		kk_otg_girdi_topla(&g);
		if (d->st.hal == KK_OTG_KILITLI && !d->st.boost_aktif && g.sarj_vbus == 0) {
			d->st.hal = KK_OTG_KAPALI;
			d->st.son_neden = KK_OTG_N_YOK;
			dev_info(&d->c->dev, "kk: otg: kilit acildi (KAPALI)\n");
		} else {
			r = -EPERM;
		}
	} else {
		r = -EINVAL;
	}
	mutex_unlock(&d->kilit);
	return r ? r : len;
}
static DEVICE_ATTR_WO(komut);

static struct attribute *kk_otg_attrs[] = {
	&dev_attr_durum.attr,
	&dev_attr_kablo_guvenli.attr,
	&dev_attr_komut.attr,
	NULL
};
ATTRIBUTE_GROUPS(kk_otg);

static int kk_otg_probe(struct i2c_client *c)
{
	struct kk_otg_dev *d;
	int r;

	if (c->addr != KK_FUSB_ADRES)
		return dev_err_probe(&c->dev, -EINVAL, "kk: otg: adres 0x%02x (yalniz 0x22)\n", c->addr);
	d = devm_kzalloc(&c->dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	d->c = c;
	mutex_init(&d->kilit);
	INIT_DELAYED_WORK(&d->tik, kk_otg_tik_is);
	d->dwc3_np = of_parse_phandle(c->dev.of_node, "karakutu,dwc3", 0);

	d->arka.ctx = d;
	d->arka.hi_oku = kk_otg_cb_hi_oku;
	d->arka.hi_yaz = kk_otg_cb_hi_yaz;
	d->arka.fusb_oku = kk_otg_cb_fusb_oku;
	d->arka.fusb_yaz = kk_otg_cb_fusb_yaz;
	d->arka.rol_ayarla = kk_otg_cb_rol;
	d->arka.sarj_otg_bildir = kk_otg_cb_sarj;
	d->arka.log = kk_otg_cb_log;

	i2c_set_clientdata(c, d);

	/* Acilista HICBIR YAZMA YOK: yalniz O1 DeviceID + O2 durum salt okumasi */
	r = kk_otg_cb_fusb_oku(d, KK_FUSB_DEVID, &d->init_devid);
	if (!r) r = kk_otg_cb_fusb_oku(d, KK_FUSB_SWITCHES0, &d->init_sw0);
	if (!r) r = kk_otg_cb_fusb_oku(d, KK_FUSB_CONTROL2, &d->init_ctl2);
	if (!r) r = kk_otg_cb_fusb_oku(d, KK_FUSB_POWER, &d->init_pwr);
	if (!r) r = kk_otg_cb_fusb_oku(d, KK_FUSB_STATUS0A, &d->init_st0a);
	if (!r) r = kk_otg_cb_fusb_oku(d, KK_FUSB_STATUS1A, &d->init_st1a);
	if (!r) r = kk_otg_cb_fusb_oku(d, KK_FUSB_STATUS0, &d->init_st0);
	if (!r) r = kk_otg_cb_fusb_oku(d, KK_FUSB_STATUS1, &d->init_st1);
	if (r == 0) {
		d->init_ok = true;
		dev_info(&c->dev, "kk: otg: fusb302 @0x22 YALNIZ OKUMA (0 yazma): devid=0x%02x sw0=0x%02x ctl2=0x%02x pwr=0x%02x st0a=0x%02x st1a=0x%02x st0=0x%02x st1=0x%02x\n",
			 d->init_devid, d->init_sw0, d->init_ctl2, d->init_pwr,
			 d->init_st0a, d->init_st1a, d->init_st0, d->init_st1);
	} else {
		dev_warn(&c->dev, "kk: otg: fusb302 @0x22 salt okuma hatasi (%d)\n", r);
	}

	WRITE_ONCE(kk_otg_tek, d);
	return 0;
}

static void kk_otg_remove(struct i2c_client *c)
{
	struct kk_otg_dev *d = i2c_get_clientdata(c);

	WRITE_ONCE(kk_otg_tek, NULL);
	cancel_delayed_work_sync(&d->tik);
	mutex_lock(&d->kilit);
	if (d->st.hal != KK_OTG_KAPALI || d->st.boost_aktif || d->st.opt_kayitli)
		kk_otg_kapat(&d->st, &d->arka, KK_OTG_N_KULLANICI, 0);
	mutex_unlock(&d->kilit);
	if (d->role_sw)
		usb_role_switch_put(d->role_sw);
	of_node_put(d->dwc3_np);
}

static const struct of_device_id kk_otg_of[] = {
	{ .compatible = "karakutu,fusb302-otg" },
	{ }
};
MODULE_DEVICE_TABLE(of, kk_otg_of);

static struct i2c_driver kk_otg_drv = {
	.driver = { .name = "kk-otg", .of_match_table = kk_otg_of, .dev_groups = kk_otg_groups },
	.probe = kk_otg_probe,
	.remove = kk_otg_remove,
};
module_i2c_driver(kk_otg_drv);
MODULE_DESCRIPTION("Kara Kutu: fusb302 + hi6523 USB host (OTG) surucusu (G149 B1 onayli)");
MODULE_LICENSE("GPL");
