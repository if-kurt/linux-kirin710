// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G178-C: Titresim motoru surucusu (PMIC Hi6555v200 BOOST_LDO31).
 *
 * Plan: work/g177/TITRESIM-PLAN.md + G178-C (plan onayli, 27 Ara 2026).
 *
 * Kurallar:
 *  - Acilista 0 yazma: yalniz 0x2E (LDO31_ONOFF) ve 0x66 (LDO31_VSET) salt okunur.
 *  - 0x66 zaten 3,0 V (0x05) ise 0x66'ya HIC yazilmaz; yalniz 0x2E bit 0 ac/kapa.
 *  - Her yazmada: once oku -> yaz -> geri oku -> halka kayda gec (yazmalar sysfs).
 *  - Geri okuma uyusmazsa surucu kilitlenir ve 0x2E bit 0 = 0 zorlanir.
 *  - Sert sinirlar: tek darbe 30..500 ms (<= 500 ms), kayan 10 sn pencerede toplam <= 3000 ms,
 *    20 ms soguma, hrtimer + highpri wq ile otomatik kapanis, reboot_notifier + panic_notifier +
 *    module_exit/remove kapanista motoru zorla kapatir.
 */
#include <linux/atomic.h>
#include <linux/hrtimer.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/panic_notifier.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/spmi.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

#include "kk-titresim-karar.h"

#define KK_TIT_LOG_N	32

struct kk_tit_yazma {
	u32 no;
	u64 t_ms;
	u8 reg;
	u8 once;
	u8 yaz;
	u8 geri;
	u8 ok;
	char neden[20];
};

struct kk_tit_dev {
	struct spmi_device *sd;
	struct regmap *rm;
	struct kobject *kobj;
	struct mutex kilit;
	struct hrtimer zamanlayici;
	struct work_struct kapat_is;
	struct notifier_block reboot_nb;
	struct notifier_block panic_nb;

	struct kk_tit_kota kota;
	bool acik;
	u8 acilis_2e;
	u8 acilis_66;
	u8 son_2e;
	bool vset_uygun;
	u32 toplam_darbe;
	u64 toplam_ms;
	u32 red_kota;
	u32 red_sinir;
	u32 red_soguma;
	u32 geri_hata;

	struct kk_tit_yazma log[KK_TIT_LOG_N];
	u32 log_say;
};

static struct kk_tit_dev g_tit;

static u64 kk_tit_simdi_ms(void)
{
	return (u64)ktime_to_ms(ktime_get_boottime());
}

static void kk_tit_log_ekle(struct kk_tit_dev *d, u8 reg, u8 once, u8 yaz, u8 geri,
			    bool ok, const char *neden)
{
	struct kk_tit_yazma *e = &d->log[d->log_say % KK_TIT_LOG_N];

	d->log_say++;
	e->no = d->log_say;
	e->t_ms = kk_tit_simdi_ms();
	e->reg = reg;
	e->once = once;
	e->yaz = yaz;
	e->geri = geri;
	e->ok = ok ? 1 : 0;
	strscpy(e->neden, neden, sizeof(e->neden));
}

/* d->kilit tutulu iken cagirilir; yalniz 0x2E bit 0'i yazar, once oku -> yaz -> geri oku */
static int kk_tit_ctrl_yaz(struct kk_tit_dev *d, bool ac, const char *neden)
{
	unsigned int once = 0, geri = 0;
	u8 yeni;
	int r;
	bool ok;

	if (!d->rm)
		return -ENODEV;
	if (!kk_tit_reg_izinli(KK_TIT_REG_CTRL, false))
		return -EPERM;

	r = regmap_read(d->rm, KK_TIT_REG_CTRL, &once);
	if (r)
		return r;

	yeni = kk_tit_ctrl_yeni((u8)once, ac);
	r = regmap_write(d->rm, KK_TIT_REG_CTRL, yeni);
	if (r)
		return r;

	r = regmap_read(d->rm, KK_TIT_REG_CTRL, &geri);
	if (r)
		return r;

	ok = kk_tit_geri_ok_ctrl((u8)geri, ac);
	d->son_2e = (u8)geri;
	kk_tit_log_ekle(d, KK_TIT_REG_CTRL, (u8)once, yeni, (u8)geri, ok, neden);
	pr_info("kk_titresim: #%u reg=0x2e once=0x%02x yaz=0x%02x geri=0x%02x ok=%u neden=%s\n",
		d->log_say, (u8)once, yeni, (u8)geri, ok ? 1 : 0, neden);

	if (!ok) {
		d->geri_hata++;
		d->kota.kilitli = 1;
		d->acik = false;
		if (ac) {
			u8 kapa = kk_tit_ctrl_yeni((u8)geri, false);
			regmap_write(d->rm, KK_TIT_REG_CTRL, kapa);
		}
		return -EIO;
	}

	d->acik = ac;
	if (!ac)
		d->kota.son_kapanis_ms = kk_tit_simdi_ms();
	return 0;
}

static void kk_tit_kapat_calis(struct work_struct *w)
{
	struct kk_tit_dev *d = container_of(w, struct kk_tit_dev, kapat_is);

	mutex_lock(&d->kilit);
	if (d->acik)
		kk_tit_ctrl_yaz(d, false, "kapa_sure");
	mutex_unlock(&d->kilit);
}

static enum hrtimer_restart kk_tit_zaman_cb(struct hrtimer *t)
{
	struct kk_tit_dev *d = container_of(t, struct kk_tit_dev, zamanlayici);

	queue_work(system_highpri_wq, &d->kapat_is);
	return HRTIMER_NORESTART;
}

static int kk_tit_reboot_cb(struct notifier_block *nb, unsigned long act, void *data)
{
	struct kk_tit_dev *d = container_of(nb, struct kk_tit_dev, reboot_nb);

	hrtimer_cancel(&d->zamanlayici);
	cancel_work_sync(&d->kapat_is);
	mutex_lock(&d->kilit);
	if (d->acik || (d->son_2e & KK_TIT_CTRL_MASK))
		kk_tit_ctrl_yaz(d, false, "kapa_reboot");
	d->kota.kilitli = 1;
	mutex_unlock(&d->kilit);
	return NOTIFY_DONE;
}

/* Panic aninda uyunmaz: yalniz aciksa SPMI spinlock yoluyla 0x2E bit 0 = 0 zorlanir */
static int kk_tit_panic_cb(struct notifier_block *nb, unsigned long act, void *data)
{
	struct kk_tit_dev *d = container_of(nb, struct kk_tit_dev, panic_nb);

	if (d->sd && READ_ONCE(d->acik)) {
		u8 v = READ_ONCE(d->son_2e) & ~KK_TIT_CTRL_MASK;
		spmi_ext_register_writel(d->sd, KK_TIT_REG_CTRL, &v, 1);
		WRITE_ONCE(d->acik, false);
		WRITE_ONCE(d->son_2e, v);
	}
	return NOTIFY_DONE;
}

static ssize_t darbe_store(struct kobject *kobj, struct kobj_attribute *attr,
			   const char *buf, size_t count)
{
	struct kk_tit_dev *d = &g_tit;
	unsigned int istek = 0;
	u32 etkin = 0;
	u64 simdi;
	int r;

	if (kstrtouint(buf, 10, &istek))
		return -EINVAL;

	mutex_lock(&d->kilit);
	if (!d->vset_uygun) {
		mutex_unlock(&d->kilit);
		return -ENODEV;
	}

	simdi = kk_tit_simdi_ms();
	r = kk_tit_istek_denetle(&d->kota, istek, simdi, d->acik, &etkin);
	if (r == KK_TIT_DURDUR) {
		hrtimer_cancel(&d->zamanlayici);
		if (d->acik)
			r = kk_tit_ctrl_yaz(d, false, "kapa_0");
		else
			r = 0;
		mutex_unlock(&d->kilit);
		return r ? r : (ssize_t)count;
	}
	if (r != KK_TIT_OK) {
		if (r == KK_TIT_RED_KOTA)
			d->red_kota++;
		else if (r == KK_TIT_RED_SINIR)
			d->red_sinir++;
		else if (r == KK_TIT_RED_SOGUMA)
			d->red_soguma++;
		mutex_unlock(&d->kilit);
		return r;
	}

	hrtimer_cancel(&d->zamanlayici);
	r = kk_tit_ctrl_yaz(d, true, "ac");
	if (!r) {
		kk_tit_kota_ekle(&d->kota, simdi, etkin);
		d->toplam_darbe++;
		d->toplam_ms += etkin;
		hrtimer_start(&d->zamanlayici, ms_to_ktime(etkin), HRTIMER_MODE_REL);
	}
	mutex_unlock(&d->kilit);
	return r ? r : (ssize_t)count;
}

static ssize_t durum_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	struct kk_tit_dev *d = &g_tit;
	u32 p_ms;
	ssize_t n;

	mutex_lock(&d->kilit);
	p_ms = kk_tit_pencere_ms(&d->kota, kk_tit_simdi_ms());
	n = scnprintf(buf, PAGE_SIZE,
		      "acik=%u kilitli=%u acilis_2e=0x%02x son_2e=0x%02x acilis_66=0x%02x "
		      "vset_uygun=%u vset_yazildi=0 pencere_ms=%u/%u "
		      "toplam_darbe=%u toplam_ms=%llu red_kota=%u red_sinir=%u red_soguma=%u geri_hata=%u\n",
		      d->acik ? 1 : 0, d->kota.kilitli ? 1 : 0,
		      d->acilis_2e, d->son_2e, d->acilis_66,
		      d->vset_uygun ? 1 : 0, p_ms, KK_TIT_KOTA_MS,
		      d->toplam_darbe, d->toplam_ms,
		      d->red_kota, d->red_sinir, d->red_soguma, d->geri_hata);
	mutex_unlock(&d->kilit);
	return n;
}

static ssize_t yazmalar_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	struct kk_tit_dev *d = &g_tit;
	u32 bas, adet, i;
	ssize_t n = 0;

	mutex_lock(&d->kilit);
	if (d->log_say == 0) {
		n = scnprintf(buf, PAGE_SIZE, "yazma_yok (acilista 0 yazma)\n");
	} else {
		adet = min_t(u32, d->log_say, KK_TIT_LOG_N);
		bas = (d->log_say > KK_TIT_LOG_N) ? (d->log_say - KK_TIT_LOG_N) : 0;
		for (i = 0; i < adet && n < PAGE_SIZE - 96; i++) {
			const struct kk_tit_yazma *e = &d->log[(bas + i) % KK_TIT_LOG_N];
			n += scnprintf(buf + n, PAGE_SIZE - n,
				       "#%u t=%llu reg=0x%02x once=0x%02x yaz=0x%02x geri=0x%02x ok=%u neden=%s\n",
				       e->no, e->t_ms, e->reg, e->once, e->yaz, e->geri, e->ok, e->neden);
		}
	}
	mutex_unlock(&d->kilit);
	return n;
}

static struct kobj_attribute darbe_attr = __ATTR(darbe, 0200, NULL, darbe_store);
static struct kobj_attribute durum_attr = __ATTR(durum, 0444, durum_show, NULL);
static struct kobj_attribute yazmalar_attr = __ATTR(yazmalar, 0444, yazmalar_show, NULL);

static struct attribute *kk_tit_attrs[] = {
	&darbe_attr.attr,
	&durum_attr.attr,
	&yazmalar_attr.attr,
	NULL,
};

static const struct attribute_group kk_tit_group = {
	.attrs = kk_tit_attrs,
};

static int __init kk_titresim_init(void)
{
	struct kk_tit_dev *d = &g_tit;
	struct device_node *np;
	unsigned int v2e = 0, v66 = 0;
	int r;

	mutex_init(&d->kilit);
	hrtimer_init(&d->zamanlayici, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	d->zamanlayici.function = kk_tit_zaman_cb;
	INIT_WORK(&d->kapat_is, kk_tit_kapat_calis);

	np = of_find_compatible_node(NULL, NULL, "karakutu,spmi-syscon");
	if (!np) {
		pr_warn("kk_titresim: karakutu,spmi-syscon DT dugumu yok\n");
		return -ENODEV;
	}
	d->sd = spmi_find_device_by_of_node(np);
	of_node_put(np);
	if (!d->sd) {
		pr_warn("kk_titresim: spmi aygiti bulunamadi\n");
		return -EPROBE_DEFER;
	}
	d->rm = dev_get_regmap(&d->sd->dev, NULL);
	if (!d->rm) {
		put_device(&d->sd->dev);
		d->sd = NULL;
		return -ENODEV;
	}

	/* Acilista 0 yazma: yalniz 0x2E ve 0x66 salt okunur */
	r = regmap_read(d->rm, KK_TIT_REG_CTRL, &v2e);
	if (!r)
		r = regmap_read(d->rm, KK_TIT_REG_VSET, &v66);
	if (r) {
		put_device(&d->sd->dev);
		d->sd = NULL;
		return r;
	}
	d->acilis_2e = (u8)v2e;
	d->son_2e = (u8)v2e;
	d->acilis_66 = (u8)v66;
	d->acik = (v2e & KK_TIT_CTRL_MASK) != 0;
	d->vset_uygun = kk_tit_vset_uygun((u8)v66);

	d->kobj = kobject_create_and_add("kk_titresim", kernel_kobj);
	if (!d->kobj) {
		put_device(&d->sd->dev);
		d->sd = NULL;
		return -ENOMEM;
	}
	r = sysfs_create_group(d->kobj, &kk_tit_group);
	if (r) {
		kobject_put(d->kobj);
		d->kobj = NULL;
		put_device(&d->sd->dev);
		d->sd = NULL;
		return r;
	}

	d->reboot_nb.notifier_call = kk_tit_reboot_cb;
	register_reboot_notifier(&d->reboot_nb);
	d->panic_nb.notifier_call = kk_tit_panic_cb;
	atomic_notifier_chain_register(&panic_notifier_list, &d->panic_nb);

	pr_info("kk_titresim: hazir (acilista 0 yazma; 0x2e=0x%02x 0x66=0x%02x vset_uygun=%u)\n",
		d->acilis_2e, d->acilis_66, d->vset_uygun ? 1 : 0);
	return 0;
}

static void __exit kk_titresim_exit(void)
{
	struct kk_tit_dev *d = &g_tit;

	atomic_notifier_chain_unregister(&panic_notifier_list, &d->panic_nb);
	unregister_reboot_notifier(&d->reboot_nb);
	hrtimer_cancel(&d->zamanlayici);
	cancel_work_sync(&d->kapat_is);

	mutex_lock(&d->kilit);
	if (d->acik || (d->son_2e & KK_TIT_CTRL_MASK))
		kk_tit_ctrl_yaz(d, false, "kapa_cikis");
	mutex_unlock(&d->kilit);

	if (d->kobj) {
		sysfs_remove_group(d->kobj, &kk_tit_group);
		kobject_put(d->kobj);
		d->kobj = NULL;
	}
	if (d->sd) {
		put_device(&d->sd->dev);
		d->sd = NULL;
	}
}

late_initcall(kk_titresim_init);
module_exit(kk_titresim_exit);
MODULE_DESCRIPTION("Kara Kutu: Hi6555v200 BOOST_LDO31 titresim surucusu");
MODULE_LICENSE("GPL");
