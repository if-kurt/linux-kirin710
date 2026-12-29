// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G156-C (Faz 4, 5 V adaptor tanima): kademeli IIN politikasi ve BC1.2 koprusu.
 *
 * Yazma yuzeyi (bu dosyada tek yazma): kk_f4_iin_yaz() -> arka uc iin_yaz (hi6523 0x60 [6:2],
 * kod 2/4/9/14, RMW + geri okuma; hata/tutmazlikta 470'e geri alma; 3 ardisik hatada kalici kilit).
 * BC1.2 yazmalari dwc3-kk-kirin710.c'de tek kk_bc_wr() isleviyle (+0x24/+0x28/+0x2C).
 * FCP/SCP yuksek gerilim yazmasi YOKTUR (yalniz 5 V); ICHG/VTERM/sicaklik sigortasi degismez.
 */
#include <linux/atomic.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/string.h>
#include <linux/workqueue.h>
#include "kk-faz4.h"
#include "kk-fcp.h"

/* G156-C: onayli 5 V tanima; cmdline kk_faz4.bc=0 / kk_faz4.iin=0 ile tamamen kapatilabilir. */
static bool bc = true;
static bool iin = true;
static unsigned int dcp_tavan_ma = 2000;
module_param(bc, bool, 0444);
module_param(iin, bool, 0444);
module_param(dcp_tavan_ma, uint, 0444);
MODULE_PARM_DESC(bc, "Faz 4: 5V BC1.2 algilamasi (0=kapali, 1=acik)");
MODULE_PARM_DESC(iin, "Faz 4: hi6523 0x60 kademeli DCP IIN politikasi (0=kapali, 1=acik)");
MODULE_PARM_DESC(dcp_tavan_ma, "Faz 4: kesin DCP IIN tavani mA (en cok 2000)");

static struct {
	struct mutex kilit;
	struct delayed_work is;
	struct device *dev;
	struct kk_sarj_arka a;
	int (*bayrak)(void *ctx);
	void *bayrak_ctx;
	int (*bc_fn)(void *ctx);
	void *bc_ctx;
	void (*vbus_fn)(void *ctx, int vbus);
	void *vbus_ctx;
	bool vbus_sahte_acik;
	bool calisiyor;
	struct kk_f4_durum d;
	struct kk_f4_ayar ay;
	atomic_t tavan;
	atomic_t bc_sonuc;
	const char *son_neden;
	int son_vbus, son_s0, son_mevcut;
	unsigned int n_yaz, n_hata, n_bc, n_vbus_gecis;
} f4 = {
	.vbus_sahte_acik = true,
	.tavan = ATOMIC_INIT(KK_HI_IIN_TAVAN),
	.bc_sonuc = ATOMIC_INIT(-1),
	.son_vbus = -1,
	.son_s0 = -1,
	.son_mevcut = -1,
};

void kk_faz4_dt(const struct device_node *np)
{
	if (!np)
		return;
	if (of_property_read_bool(np, "karakutu,faz4-kapali")) {
		bc = false;
		iin = false;
	}
}
EXPORT_SYMBOL_GPL(kk_faz4_dt);

bool kk_faz4_bc_acik(void)
{
	return bc;
}
EXPORT_SYMBOL_GPL(kk_faz4_bc_acik);

void kk_faz4_bc_sonuc(int tip)
{
	atomic_set(&f4.bc_sonuc, tip);
}
EXPORT_SYMBOL_GPL(kk_faz4_bc_sonuc);

void kk_faz4_bc_kaydet(int (*fn)(void *ctx), void *ctx)
{
	WRITE_ONCE(f4.bc_ctx, ctx);
	smp_wmb();
	WRITE_ONCE(f4.bc_fn, fn);
}
EXPORT_SYMBOL_GPL(kk_faz4_bc_kaydet);

void kk_faz4_bc_birak(void)
{
	WRITE_ONCE(f4.bc_fn, NULL);
}
EXPORT_SYMBOL_GPL(kk_faz4_bc_birak);

void kk_faz4_vbus_kaydet(void (*fn)(void *ctx, int vbus), void *ctx)
{
	WRITE_ONCE(f4.vbus_ctx, ctx);
	smp_wmb();
	WRITE_ONCE(f4.vbus_fn, fn);
}
EXPORT_SYMBOL_GPL(kk_faz4_vbus_kaydet);

void kk_faz4_vbus_birak(void)
{
	WRITE_ONCE(f4.vbus_fn, NULL);
}
EXPORT_SYMBOL_GPL(kk_faz4_vbus_birak);

int kk_faz4_tavan_ma(void)
{
	return atomic_read(&f4.tavan);
}
EXPORT_SYMBOL_GPL(kk_faz4_tavan_ma);

bool kk_faz4_dcp_kesin(void)
{
	bool dcp = false;

	if (!READ_ONCE(f4.calisiyor))
		return false;
	mutex_lock(&f4.kilit);
	dcp = (f4.d.vbus && f4.d.bc_tip == KK_F4_DCP);
	mutex_unlock(&f4.kilit);
	return dcp;
}
EXPORT_SYMBOL_GPL(kk_faz4_dcp_kesin);

static int kk_f4_iin_yaz(u8 eski_b0, int kod, const char *neden)
{
	u8 yeni = kk_f4_yaz_deger(eski_b0, kod), geri = 0;
	int r;

	if (!kk_f4_kod_izinli(kod, &f4.ay) || !kk_f4_deger_izinli(yeni)) {
		dev_warn(f4.dev, "kk: faz4: kod %d beyaz listede degil; yazilmadi\n", kod);
		return -EPERM;
	}
	if (!f4.a.iin_yaz)
		return -ENODEV;
	r = f4.a.iin_yaz(f4.a.ctx, yeni);
	if (!r)
		r = f4.a.oku(f4.a.ctx, KK_HI_BUCK0, &geri);
	if (!r && geri != yeni)
		r = -EIO;
	if (r) {
		dev_warn(f4.dev, "kk: faz4: IIN yazma BASARISIZ (%s): 0x60 0x%02x -> 0x%02x geri 0x%02x r=%d\n",
			 neden, eski_b0, yeni, geri, r);
		return r;
	}
	f4.n_yaz++;
	dev_info(f4.dev, "kk: faz4: IIN %d -> %d mA (%s): 0x60 0x%02x -> 0x%02x, geri 0x%02x AYNI\n",
		 kk_hi_iin_ma(eski_b0), kk_f4_kod_ma(kod), neden, eski_b0, yeni, geri);
	return 0;
}

static void kk_f4_is(struct work_struct *w)
{
	struct kk_f4_girdi g;
	struct kk_f4_cikti c;
	u8 v, b0 = 0;
	int vb = 0, bayrak = 0, r, tip_yeni;

	mutex_lock(&f4.kilit);
	g.pmic_vbus = (f4.a.vbus && !f4.a.vbus(f4.a.ctx, &vb)) ? !!vb : -1;
	g.status0 = f4.a.oku(f4.a.ctx, KK_HI_STATUS0, &v) ? -1 : v;
	g.otg2 = f4.a.oku(f4.a.ctx, KK_HI_OTG_RES2, &v) ? -1 : v;
	r = f4.a.oku(f4.a.ctx, KK_HI_BUCK0, &b0);
	g.mevcut_ma = r ? -1 : kk_hi_iin_ma(b0);
	if (f4.bayrak)
		bayrak = f4.bayrak(f4.bayrak_ctx);
	g.sarj = !!(bayrak & 1);
	g.otg_aktif = !!(bayrak & 4);
	tip_yeni = (g.pmic_vbus == 1 && (!f4.d.vbus || f4.d.bc_tip == KK_F4_YOK)) ?
		   atomic_xchg(&f4.bc_sonuc, -1) : -1;
	g.bc_yeni = tip_yeni;

	kk_f4_tik(&f4.d, &f4.ay, &g, &c);
	f4.son_vbus = g.pmic_vbus;
	f4.son_s0 = g.status0;
	f4.son_mevcut = g.mevcut_ma;
	atomic_set(&f4.tavan, c.tavan_ma);

	/*
	 * G162 BC1.2 sicak takma: yalniz gercek VBUS=0 cikarmasinda CTRL2/CTRL0 sahte-VBUS
	 * bitlerini dusur (gadget D+ pull-up'i temiz duser). Bagli oturumda (VBUS=1 sabit)
	 * hic dokunulmaz.
	 */
	if (g.pmic_vbus == 0 && !g.otg_aktif && f4.vbus_sahte_acik) {
		void (*vfn)(void *ctx, int vbus) = READ_ONCE(f4.vbus_fn);
		void *vctx = READ_ONCE(f4.vbus_ctx);

		smp_rmb();
		if (vfn) {
			vfn(vctx, 0);
			f4.vbus_sahte_acik = false;
			f4.n_vbus_gecis++;
		}
	}

	if (c.bc_tetikle && bc && !g.otg_aktif) {
		int (*fn)(void *ctx) = READ_ONCE(f4.bc_fn);
		void *bctx = READ_ONCE(f4.bc_ctx);

		smp_rmb();
		if (fn) {
			int ntip = fn(bctx);

			f4.n_bc++;
			if (ntip >= 0) {
				f4.d.bc_tip = ntip;
				dev_info(f4.dev, "kk: faz4: cikar-tak BC1.2 sonuc=%s (bc_say=%u)\n",
					 kk_f4_tip_ad(ntip), f4.n_bc);
			}
		}
	}

	/* BC1.2 bittikten sonra (veya bc=0 ise dogrudan) VBUS=1 donusunde sahte-VBUS'u geri ac */
	if (g.pmic_vbus == 1 && !g.otg_aktif && !f4.vbus_sahte_acik) {
		void (*vfn)(void *ctx, int vbus) = READ_ONCE(f4.vbus_fn);
		void *vctx = READ_ONCE(f4.vbus_ctx);

		smp_rmb();
		if (vfn) {
			vfn(vctx, 1);
			f4.vbus_sahte_acik = true;
			f4.n_vbus_gecis++;
		}
	}

	if (c.olay != KK_F4_OLAY_YOK)
		dev_info(f4.dev, "kk: faz4: olay %d (%s) tip=%s vbus=%d s0=0x%02x mevcut=%d hedef=%d mA\n",
			 c.olay, c.neden, kk_f4_tip_ad(f4.d.bc_tip), g.pmic_vbus,
			 g.status0 < 0 ? 0xff : g.status0, g.mevcut_ma, kk_f4_kod_ma(c.hedef_kod));
	else if (c.neden != f4.son_neden)
		dev_info(f4.dev, "kk: faz4: durum: %s (tip=%s vbus=%d mevcut=%d hedef=%d mA)\n",
			 c.neden, kk_f4_tip_ad(f4.d.bc_tip), g.pmic_vbus, g.mevcut_ma,
			 kk_f4_kod_ma(c.hedef_kod));
	f4.son_neden = c.neden;

	if (c.yaz_kod != KK_F4_NONE && !r && !kk_fcp_aktif()) {
		if ((bayrak & 2) && kk_f4_kod_ma(c.yaz_kod) > g.mevcut_ma) {
			dev_info(f4.dev, "kk: faz4: sigorta/kapanis: yukseltme atlandi\n");
		} else {
			int w_r = kk_f4_iin_yaz(b0, c.yaz_kod, c.neden);

			kk_f4_yazma_sonuc(&f4.d, !w_r);
			if (!w_r) {
				f4.son_mevcut = kk_f4_kod_ma(c.yaz_kod);
			} else {
				f4.n_hata++;
				if (c.yaz_kod != KK_F4_KOD_470 &&
				    !f4.a.oku(f4.a.ctx, KK_HI_BUCK0, &b0) &&
				    kk_hi_iin_ma(b0) > 470)
					kk_f4_iin_yaz(b0, KK_F4_KOD_470, "geri alma");
				if (f4.d.kilit)
					dev_warn(f4.dev, "kk: faz4: 3 ardisik yazma hatasi: KALICI 470 KILIT\n");
			}
		}
	}
	mutex_unlock(&f4.kilit);

	if (READ_ONCE(f4.calisiyor))
		schedule_delayed_work(&f4.is,
				      c.hizli_tik_ms ? msecs_to_jiffies(c.hizli_tik_ms) : HZ);
}

int kk_faz4_durum_yaz(char *buf, size_t n)
{
	int o;

	if (!READ_ONCE(f4.calisiyor))
		return scnprintf(buf, n, "etkin=0 bc=%u iin=%u tip=%s tavan=%d\n",
				 bc, iin, kk_f4_tip_ad(atomic_read(&f4.bc_sonuc)), atomic_read(&f4.tavan));
	mutex_lock(&f4.kilit);
	o = scnprintf(buf, n,
		      "etkin=1 bc=%u iin=%u tip=%s vbus=%d buck_ok=%d buck_oturdu=%d buck_bekle=%d dpm=%d mevcut_ma=%d tavan_ma=%d dcp_tavan=%d dpm_kilit=%d vbus_dustu=%d kilit=%d iin_yaz=%u iin_hata=%u bc_yeniden=%u vbus_gecis=%u neden=%s\n",
		      bc, iin, kk_f4_tip_ad(f4.d.bc_tip), f4.son_vbus,
		      f4.son_s0 >= 0 ? !!(f4.son_s0 & KK_F4_S0_BUCK_OK) : -1,
		      f4.d.buck_oturdu, f4.d.buck_bekle_say,
		      f4.son_s0 >= 0 ? !!(f4.son_s0 & KK_F4_S0_DPM) : -1,
		      f4.son_mevcut, atomic_read(&f4.tavan), f4.ay.dcp_tavan_ma,
		      f4.d.dpm_kilit, f4.d.vbus_dustu, f4.d.kilit,
		      f4.n_yaz, f4.n_hata, f4.n_bc, f4.n_vbus_gecis,
		      f4.son_neden ? f4.son_neden : "-");
	mutex_unlock(&f4.kilit);
	return o;
}
EXPORT_SYMBOL_GPL(kk_faz4_durum_yaz);

int kk_faz4_baslat(struct device *dev, const struct kk_sarj_arka *a,
		   int (*bayrak)(void *ctx), void *bayrak_ctx)
{
	kk_faz4_dt(dev->of_node);
	if (!iin) {
		dev_info(dev, "kk: faz4: IIN politikasi KAPALI (kk_faz4.iin=0); tavan %d mA, yazma yok\n",
			 KK_HI_IIN_TAVAN);
		return 0;
	}
	if (!a->iin_yaz || !a->vbus) {
		dev_warn(dev, "kk: faz4: arka uc iin_yaz/vbus yok; IIN politikasi baslamadi\n");
		return -ENODEV;
	}
	mutex_init(&f4.kilit);
	f4.dev = dev;
	f4.a = *a;
	f4.bayrak = bayrak;
	f4.bayrak_ctx = bayrak_ctx;
	f4.ay.dcp_tavan_ma = (dcp_tavan_ma > 2000) ? 2000 : ((dcp_tavan_ma < 470) ? 470 : (int)dcp_tavan_ma);
	memset(&f4.d, 0, sizeof(f4.d));
	atomic_set(&f4.tavan, KK_HI_IIN_TAVAN);
	INIT_DELAYED_WORK(&f4.is, kk_f4_is);
	WRITE_ONCE(f4.calisiyor, true);
	dev_info(dev, "kk: faz4: 5V IIN politikasi ACIK: SDP/CDP/UNKNOWN 470 (0x60 yazma yok), DCP kademeli <=%d mA; yalniz 5V (FCP yok), ICHG/VTERM degismez\n",
		 f4.ay.dcp_tavan_ma);
	schedule_delayed_work(&f4.is, HZ);
	return 0;
}
EXPORT_SYMBOL_GPL(kk_faz4_baslat);

void kk_faz4_durdur(void)
{
	if (!READ_ONCE(f4.calisiyor))
		return;
	WRITE_ONCE(f4.calisiyor, false);
	cancel_delayed_work_sync(&f4.is);
	atomic_set(&f4.tavan, KK_HI_IIN_TAVAN);
}
EXPORT_SYMBOL_GPL(kk_faz4_durdur);

MODULE_DESCRIPTION("Kara Kutu: Faz 4 5V adaptor tanima (BC1.2 / kademeli DCP IIN)");
MODULE_LICENSE("GPL");
