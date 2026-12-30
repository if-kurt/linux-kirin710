// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G39 (Tur 5a, B): şarj politikası — durum makinesi (WDT katmanından bağımsız).
 *
 * Onaylı kurallar (G38.P + G39 ek koşulları):
 *  - Yazma kümesi yalnız CHG_EN (0x90 b5): oku-değiştir-yaz + geri okuma; başka hiçbir yazmaç yazılmaz.
 *  - CHG_EN=1 her yazılmadan hemen önce VTERM <= 4400 mV, ICHG <= 500 mA, IIN <= 470 mA okunarak doğrulanır;
 *    değilse şarj açılmaz ve loglanır (parametre kapısı). Şarj sürerken de her tikte denetlenir.
 *  - Bant dinlenik voltajla (OCV): alt = %50 (4.9 pil profili desaysony_3240_110k_4400_25, 25 °C: 3844 mV),
 *    üst = %60 (4.9 ölçümü 3929 mV). OCV örneği yalnız dinlenmeden sonra ve |ibat| küçükken alınır.
 *    Şarj pencereli: en çok "pencere" açık, sonra kapalı "dinlenme", sonra OCV.
 *  - G40 (pencere taşması, karar seçenek 1): pencere boyu OCV'nin üst eşiğe uzaklığına göre.
 *    Taze OCV ile üst - OCV >= yakin_mv (45 mV) ise tam pencere (1200 sn); daha yakınsa ya da taze OCV yoksa
 *    (yük altında başlatma) kısa pencere (300 sn). En kötü durum (ICHG 500 mA, FCC 3291 mAh): kısa pencere
 *    41,7 mAh = %1,27 -> eşiğin hemen altından başlasa bile taşma <= ~%1,3; tam pencere 166,7 mAh = %5,06 ve
 *    profilde %55-65 arası 8,6-9,6 mV/% olduğundan 45 mV = %4,7-5,2 -> taşma <= ~%0,4.
 *  - Pil sıcaklığı >= sıcak (42 °C) -> kapalı; < soğuk (38 °C) olunca dinlenmeye dönülür.
 *    Sıcaklık geçersizse şarj kapalı.
 *  - Sigorta: kk_sarj_sigorta() reboot'tan önce CHG_EN=0'ı zaman aşımlı dener; reboot gecikmez.
 *  - G43 kapanış kancası (karar): reboot notifier; politika SARJ'daysa sigorta yoluyla aynı iş
 *    (CHG_EN=0 + geri okuma, 300 ms zaman aşımı; tutmazsa reboot gecikmez). SARJ'da değilse yazma yok.
 *    Her durumda politika durdurulur (artık CHG_EN=1 yazılmaz, beslenmez). Panikte çalışmaz (emergency_restart
 *    notifier çağırmaz); orada WDT <= 40 sn'de keser.
 *  - sysfs eşikleri yalnız daraltılabilir; her geçiş ve her eşik değişikliği loglanır.
 *  - G42 (Faz 3, karar): WDT katmanı AÇIK + besleme. Yazma kümesi: 0x90 (yalnız CHG_EN), 0xE9 (yalnız [1:0]),
 *    0xE8 (yalnız besleme, 4.9 hi6523_reset_watchdog_timer birebir: oku -> b0=1 -> yaz).
 *    Pencere başı: 0xE9=3 -> geri okuma -> CHG_EN=1 -> geri okuma -> hemen ilk besleme. WDT kurulamazsa CHG_EN yazılmaz.
 *    Besleme <= besleme_sn (10, en çok 20) sn'de bir ve YALNIZ sağlıklıyken: SARJ durumu; geçerli ve eşik altı sıcaklık;
 *    parametre kapısı; bu turda I2C hatası yok; vbat tavan altında; pencere süresi içinde; çip CHG_EN=1 ve 0xE9=3.
 *    Biri tutmazsa CHG_EN=0 denenir (okuma da tutmazsa son bilinen 0x90 ile doğrudan yazma) ve besleme bırakılır;
 *    donanım <= 40 sn'de keser. Pencere sonu: CHG_EN=0 -> geri okuma; 0xE9'a 0 yazılmaz, kendiliğinden düşer
 *    (izlenir ve loglanır). Çip kendiliğinden Default'a düşerse (CHG_EN 0) algılanır ve dinlenmeye geçilir.
 *  - Yalnız CONFIG_KK_SARJ_TEST (test imajı): cmdline kk_sarj.test_* ile bant/pencere/dinlenme ve sysfs
 *    "test_besleme_kes" (CHG_EN'e dokunmadan beslemeyi durdurur). Üretim imajında derlenmez.
 *  - Yük altında (|ibat| büyük) OCV alınamazsa: yüklü vbat <= alt ise şarj açılır (yüklü vbat <= OCV olduğundan
 *    bu yalnız erken şarj demektir; üst sınır yine dinlenik OCV ile denetlenir).
 */
#include <linux/completion.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include "kk-hi6523.h"
#include "kk-sarj.h"
#include "kk-otg.h"
#include "kk-faz4.h"
#include "kk-fcp.h"

enum kk_durum { D_BASLA, D_DINLENME, D_BEKLE, D_SARJ, D_ENGEL, D_SIGORTA };
static const char * const kk_durum_ad[] = { "BASLA", "DINLENME", "BEKLE", "SARJ", "ENGEL", "SIGORTA" };

enum kk_engel { E_YOK, E_ETKIN_DEGIL, E_SIC_GECERSIZ, E_SICAK, E_PARAM, E_OKUMA, E_YAZMA, E_WDT, E_BESLEME, E_OTG };
static const char * const kk_engel_ad[] = { "-", "etkin-degil", "sicaklik-gecersiz", "sicak", "parametre",
					    "okuma-hatasi", "yazma-hatasi", "wdt-kurulamadi", "besleme-hatasi", "otg-aktif" };

/* G123: şarj kipi. Profiller çekirdekte tanımlı; kullanıcı alanı yalnız kipi seçer (sysfs kip). Sunucu profili DT/test
 * değerleridir (bugünkü davranış, birebir); mobil profili aşağıdaki sabit tablo. Kip içinde yalnız daraltma geçerli. */
enum kk_kip { KIP_SUNUCU, KIP_MOBIL };
static const char * const kk_kip_ad[] = { "sunucu", "mobil" };

struct kk_profil { u32 alt_mv, ust_mv, vbat_tavan_mv, yakin_mv; };

/* Mobil: alt = %90 (4225 mV), üst = %95 (4284 mV) (desaysony_3240_110k_4400_25, 25 °C). VTERM'e (4350) dokunulmaz.
 * vbat tavanı 4340 = VTERM - 10 (VTERM'i aşmaz); mobilde yalnız akım düşmeye başlayınca (CV evresi) bitirir (kk_tavan_bitir).
 * yakin 60 mV: tam pencere (1200 sn, <= 500 mA = <= 166,7 mAh = %5,06) 90-95 arası ~11,8 mV/% eğimde en çok ~60 mV'dur. */
static const struct kk_profil kk_mobil = { .alt_mv = 4225, .ust_mv = 4284, .vbat_tavan_mv = 4340, .yakin_mv = 60 };

/* G123: kalan enerji. OCV tablosu desaysony_3240_110k_4400_25 (25 °C; 4.9 pil profili; kk-sarj-sahte.c kk_ocv[] ile aynı).
 * Kapasite = FCC 3291 mAh (son tam şarjda ölçülen; RECON G39); sıcaklık sütunu 25 °C yeter: şarj <= 42 °C'de çalışır ve
 * OCV sıcaklık katsayısı küçüktür (bu aralıkta <= birkaç mV = orta bölgede <= ~%1). */
static const struct { u8 p; u16 mv; } kk_ocv_tab[] = {
	{ 0, 3200 }, { 1, 3358 }, { 2, 3447 }, { 3, 3510 }, { 4, 3563 }, { 5, 3607 }, { 10, 3666 },
	{ 15, 3695 }, { 20, 3726 }, { 25, 3747 }, { 30, 3767 }, { 35, 3784 }, { 40, 3801 }, { 45, 3820 },
	{ 50, 3844 }, { 55, 3875 }, { 60, 3918 }, { 65, 3966 }, { 70, 4012 }, { 75, 4060 }, { 80, 4112 },
	{ 85, 4168 }, { 90, 4225 }, { 95, 4284 }, { 100, 4349 },
};
#define KK_KAP_MAH		3291	/* FCC */
#define KK_R_MOHM		150	/* yük altı OCV tahmini için iç direnç varsayımı (cihazda ölçülmedi; DT ile ayarlanır) */
#define KK_CAPA_ARA_SN		300	/* iki çapa arası en az (OCV gürültüsü sayımı sürekli ezmesin) */
#define KK_TABAN_OCV_PM		10	/* dinlenik OCV çapası belirsizliği: %1,0 (binde 10) */
#define KK_TABAN_YUK_PM		30	/* yük altı (IR düzeltmeli) çapa: %3,0 */
#define KK_SAPMA_PM_SA		1	/* sayım sapması: %0,1/sa (~3,3 mA ofset; varsayım) */
#define KK_YUK_CAPA_MAX_MA	400	/* yük altı çapa yalnız deşarjda ve <= 400 mA */
#define KK_SAY_DT_MAX_MS	120000	/* tek aralıkta en çok bu kadar entegre edilir */
#define KK_CC_ARA_SN		60	/* coul donanım sayacı tanı okuması aralığı */
#define KK_TAPER_MA		50	/* mobil: şarj akımı ayar akımından bu kadar düştüyse CV evresi */

#if IS_ENABLED(CONFIG_KK_SARJ_TEST)
/* YALNIZ test imajı: cmdline kk_sarj.test_alt_mv=... (0 = DT/üretim değeri) */
static unsigned int test_alt_mv, test_ust_mv, test_pencere_sn, test_dinlenme_sn;
module_param(test_alt_mv, uint, 0444);
module_param(test_ust_mv, uint, 0444);
module_param(test_pencere_sn, uint, 0444);
module_param(test_dinlenme_sn, uint, 0444);
#endif

struct kk_sarj {
	struct device *dev;
	struct kk_sarj_arka a;
	struct delayed_work tik;
	struct work_struct sigorta_isi;
	struct completion sigorta_bitti;
	struct mutex kilit;
	atomic_t sigorta;
	unsigned long sigorta_t0;	/* G42: sigorta başlangıcı (jiffies) */
	const char *kes_kaynak;		/* G43: "sigorta" ya da "kapanis kancasi" (zaman aşımlı CHG_EN=0 logu) */
	struct notifier_block kapanis_nb;	/* G43: kapanış kancası */
	bool kapanista;			/* G43: politika kapanış kancasıyla durdu */

	/* parametreler (DT; sysfs'ten yalnız daraltılır) */
	u32 tik_ms, pencere_sn, kisa_pencere_sn, yakin_mv, dinlenme_sn, ust_mv, alt_mv, ocv_ibat_ma, vbat_tavan_mv;
	u32 bu_pencere_sn;	/* sürmekte olan pencerenin boyu */
	u32 besleme_sn;		/* G42: WDT besleme aralığı (<= 20) */
	s32 sicak_mc, soguk_mc;
	bool etkin;

	/* durum */
	enum kk_durum d;
	enum kk_engel e;
	bool dolduruyor;
	unsigned long d_bas;	/* jiffies: durumun başı (dinlenme/pencere) */
	int vbat, ibat, pil_mc, ocv;
	bool sic_gecerli, ocv_var;
	u8 c0, c1, c2, b0, wdt;
	int vbus;			/* G126: STATUS0 b7 buck_ok (1 VBUS var, 0 yok, -1 okunamadi) */
	bool otg_aktif;			/* G150: OTG surerken sarj penceresi acilmaz */
	unsigned int n_s0_hata;
	bool c0_bilinen;
	unsigned int ardisik_okuma, ardisik_yazma, n_gecis, n_pencere, n_yazma, n_okuma_hata, n_yazma_hata;

	/* G42: WDT katmanı */
	unsigned long son_yazma, son_besleme, kapanis, son_tik;	/* jiffies */
	bool wdt_izle, wdt_uyarildi, besleme_kes;
	unsigned int n_besleme, n_besleme_hata, n_wdt_kur, n_dusus, p_besleme, p_besleme_azami_ms;
	unsigned int ardisik_besleme;	/* pencereler arası; yalnız başarılı beslemede sıfırlanır */

	/* G123: kip */
	enum kk_kip kip;
	struct kk_profil sunucu;	/* DT/test ile belirlenen sunucu profili (açılışta) */
	unsigned int n_kip;

	/* G123: kalan enerji (OCV çapası + coulomb sayımı) */
	u32 kap_mah, r_mohm;
	s64 kalan_mams;			/* mA*ms (3291 mAh = 3291*3600000); geçerli yalnız cap_var iken */
	s64 kalan_capa_mams;		/* son çapadaki değer (sayım farkı için) */
	bool cap_var;
	u8 cap_tur;			/* 1 = dinlenik OCV, 2 = yük altı (IR düzeltmeli) OCV */
	u32 cap_taban_pm;		/* çapanın belirsizliği (binde) */
	unsigned long cap_t, son_capa;	/* jiffies */
	unsigned int n_capa;
	bool say_var;
	unsigned long say_t;
	int say_ibat;
	/* coul donanım sayacı (yalnız tanı; sayım ibat entegrasyonuyla) */
	bool cc_kapali, cc_dene, cc_var;
	unsigned int cc_hata;
	unsigned long cc_t;
	u32 cc_o, cc_i, cc_o0, cc_i0;	/* ham CL_OUT / CL_IN; *0 = son çapadaki değer */
};

static struct kk_sarj *kk_tek;	/* sigorta için; tek örnek */

static bool kk_gecti(struct kk_sarj *s, u32 sn)
{
	return time_after_eq(jiffies, s->d_bas + msecs_to_jiffies(sn * 1000));
}

static void kk_gec(struct kk_sarj *s, enum kk_durum d, enum kk_engel e, const char *neden)
{
	if (s->d == d && s->e == e)
		return;
	if (s->d == D_SARJ && d != D_SARJ) {
		/* pencere kapandı (her nedenle): besleme bırakıldı; 0xE9'un kendiliğinden 0'a inişi izlenir */
		dev_info(s->dev, "kk: sarj: pencere ozeti: %u ms acik, besleme %u (en uzun aralik %u ms), 0xE9=0x%02x; besleme birakildi\n",
			 jiffies_to_msecs(jiffies - s->d_bas), s->p_besleme, s->p_besleme_azami_ms, s->wdt);
		s->kapanis = jiffies;
		s->wdt_izle = true;
		s->wdt_uyarildi = false;
		s->besleme_kes = false;
	}
	if (d == D_ENGEL)
		s->dolduruyor = false;
	dev_info(s->dev, "kk: sarj: %s%s%s -> %s%s%s (%s; vbat=%d ibat=%d pil=%d%s ocv=%d CHG_EN=%u dolduruyor=%u)\n",
		 kk_durum_ad[s->d], s->d == D_ENGEL ? ":" : "", s->d == D_ENGEL ? kk_engel_ad[s->e] : "",
		 kk_durum_ad[d], d == D_ENGEL ? ":" : "", d == D_ENGEL ? kk_engel_ad[e] : "", neden,
		 s->vbat, s->ibat, s->pil_mc, s->sic_gecerli ? "" : "(gecersiz)", s->ocv_var ? s->ocv : -1,
		 !!(s->c0 & KK_HI_CHG_EN), s->dolduruyor);
	s->d = d;
	s->e = e;
	s->d_bas = jiffies;
	s->n_gecis++;
}

/* CHG_EN'i değiştir: oku-değiştir-yaz (yalnız b5) + geri okuma. 0 = başarılı. */
static int kk_chg_en(struct kk_sarj *s, bool acik, const char *neden)
{
	u8 eski, yeni, geri;
	int r;

	if (acik && atomic_read(&s->sigorta))
		return -EPERM;	/* G42: sigorta kilitsiz çalışır; süren bir tik artık şarj açamaz */
	r = s->a.oku(s->a.ctx, KK_HI_CHG0, &eski);
	if (r)
		goto hata;
	if (acik) {
		u8 b0, c1, c2;

		/* parametre kapısı: yazmadan HEMEN önce taze okuma */
		r = s->a.oku(s->a.ctx, KK_HI_BUCK0, &b0);
		if (!r)
			r = s->a.oku(s->a.ctx, KK_HI_CHG1, &c1);
		if (!r)
			r = s->a.oku(s->a.ctx, KK_HI_CHG2, &c2);
		if (r)
			goto hata;
		if (!kk_hi_param_uygun_tavan_ichg(b0, c1, c2, kk_faz4_tavan_ma(), kk_fcp_ichg_tavan_ma())) {
			dev_warn(s->dev, "kk: sarj: parametre kapisi: VTERM=%d (<=%d) ICHG=%d (<=%d) IIN=%d (<=%d) -> sarj ACILMADI\n",
				 kk_hi_vterm_mv(c2), KK_HI_VTERM_TAVAN, kk_hi_ichg_ma(c1), kk_fcp_ichg_tavan_ma(),
				 kk_hi_iin_ma(b0), kk_faz4_tavan_ma());
			return -EPERM;
		}
	}
	yeni = acik ? (eski | KK_HI_CHG_EN) : (eski & ~KK_HI_CHG_EN);
	if (yeni != eski) {
		r = s->a.chg0_yaz(s->a.ctx, yeni);
		if (r)
			goto hata;
		s->n_yazma++;
		s->son_yazma = jiffies;
	}
	r = s->a.oku(s->a.ctx, KK_HI_CHG0, &geri);
	if (r)
		goto hata;
	s->c0 = geri;
	s->c0_bilinen = true;
	if (geri != yeni) {
		r = -EIO;
		dev_warn(s->dev, "kk: sarj: CHG0 geri okuma FARKLI: yazilan 0x%02x okunan 0x%02x\n", yeni, geri);
		goto hata;
	}
	dev_info(s->dev, "kk: sarj: CHG_EN %u -> %u (%s): 0x90 0x%02x -> 0x%02x, geri 0x%02x AYNI\n",
		 !!(eski & KK_HI_CHG_EN), acik, neden, eski, yeni, geri);
	s->ardisik_yazma = 0;
	return 0;
hata:
	s->n_yazma_hata++;
	s->ardisik_yazma++;
	dev_warn(s->dev, "kk: sarj: CHG_EN=%u yazilamadi (%s): %d (ardisik %u)\n", acik, neden, r, s->ardisik_yazma);
	return r ? r : -EIO;
}

/* G42: CHG_EN=0; oku-değiştir-yaz tutmazsa son bilinen 0x90 ile bir doğrudan yazma (G40 deneyindeki yol).
 * Her durumda besleme bu noktada bırakılmış olur (SARJ dışında beslenmez); donanım <= 40 sn'de keser. */
static int kk_kapat(struct kk_sarj *s, const char *neden)
{
	int r = kk_chg_en(s, false, neden), r2;
	u8 v;

	if (!r)
		return 0;
	if (!s->c0_bilinen) {
		dev_warn(s->dev, "kk: sarj: CHG_EN=0 (%s) yazilamadi ve 0x90 hic okunmadi; besleme birakildi, donanim <= 40 sn'de keser\n",
			 neden);
		return r;
	}
	v = s->c0 & ~KK_HI_CHG_EN;
	r2 = s->a.chg0_yaz(s->a.ctx, v);
	if (!r2) {
		s->n_yazma++;
		s->son_yazma = jiffies;
	}
	dev_warn(s->dev, "kk: sarj: CHG_EN=0 (%s): oku-degistir-yaz tutmadi (%d); son bilinen 0x90 ile dogrudan yazma 0x%02x: r=%d; besleme birakildi, donanim <= 40 sn'de keser\n",
		 neden, r, v, r2);
	return r2 ? r2 : r;
}

/* G42: 0xE9 [1:0] = 3 (40 sn): oku-değiştir-yaz + geri okuma; zaten 3 ise yazılmaz. 0 = kurulu. */
static int kk_wdt_kur(struct kk_sarj *s)
{
	u8 eski, yeni, geri;
	int r;

	r = s->a.oku(s->a.ctx, KK_HI_WDT, &eski);
	if (r)
		goto hata;
	yeni = eski | 3;
	geri = eski;
	if (yeni != eski) {
		r = s->a.wdt_yaz(s->a.ctx, yeni);
		if (r)
			goto hata;
		s->n_yazma++;
		s->n_wdt_kur++;
		s->son_yazma = jiffies;
		r = s->a.oku(s->a.ctx, KK_HI_WDT, &geri);
		if (r)
			goto hata;
	}
	s->wdt = geri;
	if (geri != yeni) {
		r = -EIO;
		dev_warn(s->dev, "kk: sarj: WDT geri okuma FARKLI: yazilan 0x%02x okunan 0x%02x\n", yeni, geri);
		goto hata;
	}
	dev_info(s->dev, "kk: sarj: WDT: 0xE9 0x%02x -> 0x%02x, geri 0x%02x AYNI (40 sn)%s\n", eski, yeni, geri,
		 yeni == eski ? " (zaten kurulu; yazilmadi)" : "");
	s->ardisik_yazma = 0;
	return 0;
hata:
	s->n_yazma_hata++;
	s->ardisik_yazma++;
	dev_warn(s->dev, "kk: sarj: WDT kurulamadi: %d (ardisik %u) -> CHG_EN YAZILMADI\n", r, s->ardisik_yazma);
	return r ? r : -EIO;
}

/* G42: besleme (4.9 birebir): 0xE8 oku -> b0=1 -> yaz. Geri okuma yok (wd_rst_n darbe biti; 4.9 da okumaz);
 * etkisi her tikte CHG_EN=1 ve 0xE9=3 okunarak denetlenir. */
static int kk_besle(struct kk_sarj *s, const char *neden)
{
	unsigned int ara = s->p_besleme ? jiffies_to_msecs(jiffies - s->son_besleme) : 0;
	u8 v = 0;
	int r;

	if (atomic_read(&s->sigorta))
		return -EPERM;	/* G42: sigortadan sonra besleme yok */
#if IS_ENABLED(CONFIG_KK_SARJ_TEST)
	if (s->besleme_kes)
		return 0;	/* TEST: besleme kesildi; CHG_EN'e dokunulmaz */
#endif
	r = s->a.oku(s->a.ctx, KK_HI_BESLE, &v);
	if (!r)
		r = s->a.besle_yaz(s->a.ctx, v | KK_HI_BESLE_BIT);
	if (r) {
		s->n_besleme_hata++;
		s->ardisik_besleme++;
		dev_warn(s->dev, "kk: sarj: besleme (%s) BASARISIZ: %d (ardisik %u)\n", neden, r, s->ardisik_besleme);
		return r;
	}
	s->n_besleme++;
	s->n_yazma++;
	s->son_besleme = s->son_yazma = jiffies;
	if (!s->p_besleme)
		dev_info(s->dev, "kk: sarj: ilk besleme (%s): 0xE8 0x%02x -> 0x%02x\n", neden, v, (u8)(v | KK_HI_BESLE_BIT));
	s->p_besleme++;
	s->p_besleme_azami_ms = max(s->p_besleme_azami_ms, ara);
	s->ardisik_besleme = 0;
	return 0;
}

/* ocv_taze: karar bu tikte alınan dinlenik OCV'ye dayanıyor */
static void kk_sarj_baslat_pencere(struct kk_sarj *s, const char *neden, bool ocv_taze)
{
	char n[128];
	int r;

	bool tam = ocv_taze && s->ocv_var && (int)s->ust_mv - s->ocv >= (int)s->yakin_mv;

	s->bu_pencere_sn = tam ? s->pencere_sn : min(s->kisa_pencere_sn, s->pencere_sn);
	snprintf(n, sizeof(n), "%s; pencere %u sn (%s)", neden, s->bu_pencere_sn,
		 tam ? "tam" : (ocv_taze ? "kisa: ust esige yakin" : "kisa: taze OCV yok"));
	neden = n;
	/* G42 pencere başı sırası: 0xE9=3 -> geri okuma -> CHG_EN=1 -> geri okuma -> hemen ilk besleme */
	if (kk_wdt_kur(s)) {
		kk_gec(s, D_ENGEL, E_WDT, "WDT kurulamadi; CHG_EN yazilmadi");
		return;
	}
	r = kk_chg_en(s, true, neden);
	if (r == -EPERM) {
		kk_gec(s, D_ENGEL, E_PARAM, "parametre kapisi");
		return;
	}
	if (r) {
		kk_kapat(s, "acma basarisiz; guvenli kapat");
		kk_gec(s, D_ENGEL, E_YAZMA, "CHG_EN=1 yazilamadi");
		return;
	}
	s->p_besleme = 0;
	s->p_besleme_azami_ms = 0;
	if (kk_besle(s, "pencere basi")) {
		kk_kapat(s, "ilk besleme basarisiz");
		kk_gec(s, D_ENGEL, E_BESLEME, "ilk besleme basarisiz");
		return;
	}
	s->n_pencere++;
	kk_gec(s, D_SARJ, E_YOK, neden);
}

/* ---------------- G123: kalan enerji ---------------- */

static s64 kk_kap_mams(struct kk_sarj *s)
{
	return (s64)s->kap_mah * 3600000;
}

/* OCV (mV) -> binde (0..1000); tablo doğrusal ara değerleme */
static int kk_ocv_pm(int mv)
{
	int i;

	if (mv <= kk_ocv_tab[0].mv)
		return 0;
	for (i = 1; i < ARRAY_SIZE(kk_ocv_tab); i++) {
		if (mv <= kk_ocv_tab[i].mv) {
			int p0 = kk_ocv_tab[i - 1].p * 10, p1 = kk_ocv_tab[i].p * 10;
			int m0 = kk_ocv_tab[i - 1].mv, m1 = kk_ocv_tab[i].mv;

			return p0 + (p1 - p0) * (mv - m0) / (m1 - m0);
		}
	}
	return 1000;
}

static int kk_kalan_pm(struct kk_sarj *s)
{
	return (int)div64_s64(s->kalan_mams * 1000, kk_kap_mams(s));
}

/* belirsizlik (binde): çapa tabanı + sayım sapması; çapa yoksa 1000 */
static unsigned int kk_belirsiz_pm(struct kk_sarj *s)
{
	if (!s->cap_var)
		return 1000;
	return s->cap_taban_pm + (unsigned int)div_u64((u64)jiffies_to_msecs(jiffies - s->cap_t) * KK_SAPMA_PM_SA, 3600000);
}

/* her başarılı pil okumasında: ibat (+ = deşarj) yamuk kuralıyla entegre edilir */
static void kk_say(struct kk_sarj *s)
{
	unsigned long simdi = jiffies;

	if (s->say_var && s->cap_var) {
		u32 dt = min_t(u32, jiffies_to_msecs(simdi - s->say_t), KK_SAY_DT_MAX_MS);
		s64 ort = div_s64((s64)s->say_ibat + s->ibat, 2);

		s->kalan_mams = clamp_t(s64, s->kalan_mams - ort * dt, 0, kk_kap_mams(s));
	}
	s->say_t = simdi;
	s->say_ibat = s->ibat;
	s->say_var = true;
}

/* OCV çapası: dinlenik (|ibat| <= ocv_ibat) ya da yük altı (30 mA < deşarj <= 400 mA, vbat + ibat*R). Daha iyi bir tahmin
 * varken (belirsizliği çapadan küçükse) uygulanmaz. Çağıran: şarj yok, dinlenme bitmiş (kk_adim). */
static void kk_capa_dene(struct kk_sarj *s)
{
	bool dinlenik = abs(s->ibat) <= (int)s->ocv_ibat_ma;
	unsigned int taban, bel;
	int ocv, pm, eski_pm = -1;

	if (s->n_capa && time_before(jiffies, s->son_capa + KK_CAPA_ARA_SN * HZ))
		return;
	if (dinlenik) {
		ocv = s->vbat;
		taban = KK_TABAN_OCV_PM;
	} else if (s->ibat > 0 && s->ibat <= KK_YUK_CAPA_MAX_MA) {
		ocv = s->vbat + s->ibat * (int)s->r_mohm / 1000;
		taban = KK_TABAN_YUK_PM;
	} else {
		return;
	}
	bel = kk_belirsiz_pm(s);
	if (s->cap_var && (dinlenik ? bel < taban : bel <= taban))
		return;
	if (s->cap_var)
		eski_pm = kk_kalan_pm(s);
	pm = kk_ocv_pm(ocv);
	s->kalan_mams = s->kalan_capa_mams = div_s64((s64)s->kap_mah * 3600000 * pm, 1000);
	s->cap_var = true;
	s->cap_tur = dinlenik ? 1 : 2;
	s->cap_taban_pm = taban;
	s->cap_t = s->son_capa = jiffies;
	s->n_capa++;
	s->cc_o0 = s->cc_o;
	s->cc_i0 = s->cc_i;
	if (eski_pm < 0 || abs(eski_pm - pm) >= 20)
		dev_info(s->dev, "kk: sarj: kalan: capa (%s) ocv=%d mV (vbat %d ibat %d) -> %%%d,%d (onceki %s; belirsizlik %%%u,%u)\n",
			 dinlenik ? "dinlenik OCV" : "yuk alti OCV", ocv, s->vbat, s->ibat, pm / 10, pm % 10,
			 eski_pm < 0 ? "yok" : "var", taban / 10, taban % 10);
}

/* coul donanım sayacı (CL_OUT 0x2D8, CL_IN 0x2DC): yalnız tanı; 60 sn'de bir salt okuma; 3 ardışık hatada kapanır */
static void kk_cc_tani(struct kk_sarj *s)
{
	u32 o, i;
	int r;

	if (!s->a.cc || s->cc_kapali)
		return;
	if (s->cc_dene && time_before(jiffies, s->cc_t + KK_CC_ARA_SN * HZ))
		return;
	s->cc_dene = true;
	s->cc_t = jiffies;
	r = s->a.cc(s->a.ctx, &o, &i);
	if (r) {
		if (++s->cc_hata >= 3) {
			s->cc_kapali = true;
			dev_warn(s->dev, "kk: sarj: coul CC sayaci okunamadi (%d, 3 ardisik); tani kapatildi\n", r);
		}
		return;
	}
	s->cc_hata = 0;
	if (!s->cc_var) {
		s->cc_var = true;
		s->cc_o0 = o;
		s->cc_i0 = i;
		dev_info(s->dev, "kk: sarj: coul CC sayaci okunuyor (tani): CL_OUT 0x%08x CL_IN 0x%08x\n", o, i);
	}
	s->cc_o = o;
	s->cc_i = i;
}

/* yük altında "vbat <= alt" karşılaştırması: sunucuda ham vbat (G39/G40 aynen). Mobilde alt/üst bandı %5'lik olduğundan
 * deşarj akımının iç direnç düşümü eklenir (R x ibat; yalnız deşarjda, düşüm en çok 100 mV): yoksa 400 mA yükte
 * %95'te bile "alt altı" görünür ve pil sürekli doldurulurdu. */
static int kk_yuk_vbat(struct kk_sarj *s)
{
	int dusum;

	if (s->kip != KIP_MOBIL || s->ibat <= 0)
		return s->vbat;
	dusum = min_t(int, s->ibat * (int)s->r_mohm / 1000, 100);
	return s->vbat + dusum;
}

/* şarj altında vbat tavanı: sunucu = vbat >= tavan (G39/G40 aynen). Mobil = vbat >= tavan (VTERM-10) VE akım ayar akımından
 * >= 50 mA düşmüş (CC -> CV geçişi), ya da vbat >= çipin VTERM'i. CC evresinde IR düşümü vbat'ı tavanın üstüne itse bile
 * (iç direnç bilinmiyor) şarj erken kesilmez. Mobilde ek olarak şarj altı OCV kestirimi (vbat - şarj akımı x R) üst eşiğe
 * ulaştıysa biter: çipin VTERM'i 4400'e kadar olabildiğinden (4350 yerine) pil %95'in üstüne tek başına vbat tavanıyla
 * çıkmasın. R yanlışsa hata yönü: R büyükse erken, küçükse biraz geç biter (sonra dinlenik OCV kararı verir). */
static bool kk_tavan_bitir(struct kk_sarj *s)
{
	if (s->kip == KIP_MOBIL && s->ibat < 0 &&
	    s->vbat + s->ibat * (int)s->r_mohm / 1000 >= (int)s->ust_mv)
		return true;
	if (s->vbat >= (int)s->vbat_tavan_mv) {
		if (s->kip != KIP_MOBIL)
			return true;
		if (-s->ibat < kk_hi_ichg_ma(s->c1) - KK_TAPER_MA)
			return true;
	}
	return s->kip == KIP_MOBIL && s->vbat >= kk_hi_vterm_mv(s->c2);
}

static void kk_karar(struct kk_sarj *s, const char *kaynak)
{
	char n[64];

	if (s->ocv >= s->ust_mv) {
		s->dolduruyor = false;
		snprintf(n, sizeof(n), "%s ocv %d >= ust %u", kaynak, s->ocv, s->ust_mv);
		kk_gec(s, D_BEKLE, E_YOK, n);
	} else if (s->ocv <= s->alt_mv) {
		s->dolduruyor = true;
		snprintf(n, sizeof(n), "%s ocv %d <= alt %u", kaynak, s->ocv, s->alt_mv);
		kk_sarj_baslat_pencere(s, n, true);
	} else if (s->dolduruyor) {
		snprintf(n, sizeof(n), "%s bant ici ocv %d, dolduruluyor", kaynak, s->ocv);
		kk_sarj_baslat_pencere(s, n, true);
	} else {
		snprintf(n, sizeof(n), "%s bant ici ocv %d", kaynak, s->ocv);
		kk_gec(s, D_BEKLE, E_YOK, n);
	}
}

static void kk_adim(struct kk_sarj *s)
{
	enum kk_engel e = E_YOK;
	bool acik, param_ok, dinlenik;
	int r;

	if (atomic_read(&s->sigorta)) {
		kk_gec(s, D_SIGORTA, E_YOK, s->kapanista ? "kapanis kancasi; politika durdu" : "sigorta atti; politika durdu");
		return;
	}
	/* girdiler */
	r = s->a.pil(s->a.ctx, &s->vbat, &s->ibat, &s->pil_mc, &s->sic_gecerli);
	if (r) {
		s->sic_gecerli = false;	/* girdi yoksa güvenli taraf: şarj kapalı */
		s->say_var = false;	/* G123: boşluk entegre edilmez */
	} else {
		kk_say(s);
		kk_cc_tani(s);
	}
	r = s->a.oku(s->a.ctx, KK_HI_CHG0, &s->c0);
	if (!r)
		r = s->a.oku(s->a.ctx, KK_HI_CHG1, &s->c1);
	if (!r)
		r = s->a.oku(s->a.ctx, KK_HI_CHG2, &s->c2);
	if (!r)
		r = s->a.oku(s->a.ctx, KK_HI_BUCK0, &s->b0);
	if (!r)
		r = s->a.oku(s->a.ctx, KK_HI_WDT, &s->wdt);
	if (!r) {
		/*
		 * G126: güç algısı için STATUS0 (0x06) tek bayt okuma; yazma yok. 4.9 hi6523_get_charge_state
		 * (hisi_scharger_v300.c:1461) olağan işleyişte aynı okumayı yapar; b7 = HI6523_CHG_BUCK_OK.
		 * Okuma hatası politikayı etkilemez (yalnız vbus=-1 ve ayrı sayaç).
		 */
		u8 s0;

		if (s->a.oku(s->a.ctx, KK_HI_STATUS0, &s0)) {
			s->vbus = -1;
			s->n_s0_hata++;
		} else {
			s->vbus = !!(s0 & BIT(7));
		}
	} else {
		s->vbus = -1;
	}
	if (r) {
		s->n_okuma_hata++;
		s->ardisik_okuma++;
		if (s->ardisik_okuma == 1 || s->ardisik_okuma == 3)
			dev_warn(s->dev, "kk: sarj: cip okuma hatasi %d (ardisik %u)\n", r, s->ardisik_okuma);
		/* G42: şarj sürerken I2C hatası = sağlıksız: hemen CHG_EN=0 denenir, besleme bırakılır */
		if (s->d == D_SARJ) {
			kk_kapat(s, "sarj sirasinda okuma hatasi");
			kk_gec(s, D_ENGEL, E_OKUMA, "sarj sirasinda okuma hatasi; besleme birakildi");
			return;
		}
		/* okunamayan çipe yazılmaz (oku-değiştir-yaz yapılamaz); 3 ardışık hatada engel */
		if (s->ardisik_okuma >= 3)
			kk_gec(s, D_ENGEL, E_OKUMA, "3 ardisik okuma hatasi; cip durumu bilinmiyor");
		return;
	}
	if (s->ardisik_okuma)
		dev_info(s->dev, "kk: sarj: cip okuma duzeldi (%u hatadan sonra)\n", s->ardisik_okuma);
	s->ardisik_okuma = 0;
	s->c0_bilinen = true;
	acik = s->c0 & KK_HI_CHG_EN;
	/* G42: pencere sonundan sonra 0xE9'un kendiliğinden 0'a inişi (yazılmaz) */
	if (s->wdt_izle && s->d != D_SARJ) {
		if (!(s->wdt & 3)) {
			dev_info(s->dev, "kk: sarj: WDT kendiliginden 0 (0xE9=0x%02x): pencere sonundan %u ms, son yazmadan %u ms\n",
				 s->wdt, jiffies_to_msecs(jiffies - s->kapanis), jiffies_to_msecs(jiffies - s->son_yazma));
			s->wdt_izle = false;
		} else if (!s->wdt_uyarildi && time_after(jiffies, s->son_yazma + 60 * HZ)) {
			dev_warn(s->dev, "kk: sarj: WDT son yazmadan 60 sn sonra hala 0x%02x\n", s->wdt);
			s->wdt_uyarildi = true;
		}
	}
	param_ok = kk_hi_param_uygun_tavan_ichg(s->b0, s->c1, s->c2, kk_faz4_tavan_ma(), kk_fcp_ichg_tavan_ma());
	dinlenik = abs(s->ibat) <= (int)s->ocv_ibat_ma;

	/* 1. güvenlik engelleri (her durumda önce) */
	if (READ_ONCE(s->otg_aktif))
		e = E_OTG;
	else if (!s->etkin)
		e = E_ETKIN_DEGIL;
	else if (!s->sic_gecerli)
		e = E_SIC_GECERSIZ;
	else if (s->pil_mc >= s->sicak_mc)
		e = E_SICAK;
	else if (s->d == D_ENGEL && s->e == E_SICAK && s->pil_mc >= s->soguk_mc)
		e = E_SICAK;		/* histerezis: soğuk eşiğin altına inene kadar */
	else if (s->d == D_ENGEL && s->e == E_PARAM && !param_ok)
		e = E_PARAM;
	else if (s->d == D_ENGEL && s->e == E_YAZMA && s->ardisik_yazma >= 3)
		e = E_YAZMA;		/* 3 ardışık yazma hatası: kalıcı */
	else if (s->d == D_ENGEL && ((s->e == E_WDT && s->ardisik_yazma >= 3) ||
				      (s->e == E_BESLEME && s->ardisik_besleme >= 3)))
		e = s->e;		/* G42: 3 ardışık WDT kurma / besleme hatası: kalıcı */
	if (e != E_YOK) {
		if (acik || s->d == D_SARJ)
			kk_kapat(s, kk_engel_ad[e]);
		kk_gec(s, D_ENGEL, e, "guvenlik engeli");
		return;
	}
	if (s->d == D_ENGEL || s->d == D_BASLA)
		kk_gec(s, D_DINLENME, E_YOK, s->d == D_BASLA ? "baslangic" : "engel kalkti");

	/* 2. çip durumu tutarlılığı */
	if (s->d != D_SARJ && acik) {
		dev_warn(s->dev, "kk: sarj: beklenmedik CHG_EN=1 (durum %s); kapatiliyor\n", kk_durum_ad[s->d]);
		if (kk_kapat(s, "beklenmedik CHG_EN=1"))
			kk_gec(s, D_ENGEL, E_YAZMA, "beklenmedik CHG_EN=1 kapatilamadi");
		return;
	}
	if (s->d == D_SARJ && !acik) {
		/* G42: çip Default moduna düştü (WDT doldu): donanım kesti */
		s->n_dusus++;
		dev_warn(s->dev, "kk: sarj: DONANIM KESTI: CHG_EN 0, 0xE9=0x%02x (cip Default modu); son yazmadan %u ms, son beslemeden %u ms%s\n",
			 s->wdt, jiffies_to_msecs(jiffies - s->son_yazma), jiffies_to_msecs(jiffies - s->son_besleme),
			 s->besleme_kes ? " (TEST: besleme kesilmisti)" : "");
		kk_gec(s, D_DINLENME, E_YOK, "CHG_EN beklenmedik 0 (cip Default modu; donanim kesti)");
		return;
	}
	if (s->d == D_SARJ && (s->wdt & 3) != 3) {
		kk_kapat(s, "WDT beklenmedik");
		kk_gec(s, D_DINLENME, E_YOK, "sarj sirasinda 0xE9 != 3");
		return;
	}

	/* G123: OCV çapası (şarj yok; boot'ta ya da dinlenme bittikten sonra) */
	if (s->d == D_BEKLE || (s->d == D_DINLENME && (kk_gecti(s, s->dinlenme_sn) || !s->n_pencere)))
		kk_capa_dene(s);

	/* 3. durumlar */
	switch (s->d) {
	case D_DINLENME:
		if (!kk_gecti(s, s->dinlenme_sn))
			break;
		if (dinlenik) {
			s->ocv = s->vbat;
			s->ocv_var = true;
			kk_karar(s, "dinlenme sonrasi");
		} else if (s->vbus != 0 && kk_yuk_vbat(s) <= (int)s->alt_mv) {
			s->dolduruyor = true;
			kk_sarj_baslat_pencere(s, "yuk altinda vbat <= alt", false);
		}
		break;
	case D_BEKLE:
		if (dinlenik) {
			s->ocv = s->vbat;
			s->ocv_var = true;
			if (s->ocv <= (int)s->alt_mv)
				kk_karar(s, "bekleme");
		} else if (s->vbus != 0 && kk_yuk_vbat(s) <= (int)s->alt_mv) {
			s->dolduruyor = true;
			kk_sarj_baslat_pencere(s, "yuk altinda vbat <= alt", false);
		}
		break;
	case D_SARJ:
		if (!param_ok) {
			kk_kapat(s, "parametre sinir disi");
			kk_gec(s, D_ENGEL, E_PARAM, "sarj sirasinda parametre sinir disi");
		} else if (kk_tavan_bitir(s)) {
			kk_kapat(s, "vbat tavan");
			if (s->kip == KIP_MOBIL) {
				/* mobil: CV evresine girildi (~%95); yeniden başlama OCV <= alt (%90) */
				s->dolduruyor = false;
				kk_gec(s, D_BEKLE, E_YOK, "mobil: sarj altinda vbat tavana ulasti (CV evresi); bitti");
			} else {
				kk_gec(s, D_DINLENME, E_YOK, "sarj altinda vbat tavana ulasti");
			}
		} else if (kk_gecti(s, s->bu_pencere_sn)) {
			kk_kapat(s, "pencere bitti");
			kk_gec(s, D_DINLENME, E_YOK, "pencere bitti");
		} else if (time_after_eq(jiffies, s->son_besleme + msecs_to_jiffies(s->besleme_sn * 1000))) {
			/* bütün sağlık koşulları bu tikte tuttu: besle */
			if (kk_besle(s, "periyodik")) {
				kk_kapat(s, "besleme basarisiz");
				kk_gec(s, D_ENGEL, E_BESLEME, "besleme basarisiz");
			}
		}
		break;
	default:
		break;
	}
}

static void kk_tik(struct work_struct *w)
{
	struct kk_sarj *s = container_of(to_delayed_work(w), struct kk_sarj, tik);

	mutex_lock(&s->kilit);
	WRITE_ONCE(s->son_tik, jiffies);
	kk_adim(s);
	mutex_unlock(&s->kilit);
	if (!atomic_read(&s->sigorta))
		schedule_delayed_work(&s->tik, msecs_to_jiffies(s->tik_ms));
}

/* ---------------- sigorta ---------------- */

static void kk_sigorta_isi(struct work_struct *w)
{
	struct kk_sarj *s = container_of(w, struct kk_sarj, sigorta_isi);
	u8 c0;
	int r;

	/* politika kilidi ALINMAZ (bir tik takılı olabilir); yalnız CHG_EN=0 */
	r = s->a.oku(s->a.ctx, KK_HI_CHG0, &c0);
	if (!r && (c0 & KK_HI_CHG_EN))
		r = s->a.chg0_yaz(s->a.ctx, c0 & ~KK_HI_CHG_EN);
	if (!r)
		r = s->a.oku(s->a.ctx, KK_HI_CHG0, &c0);
	dev_emerg(s->dev, "kk: sarj: %s: CHG_EN=0 %s (0x90=0x%02x, r=%d); yazma+geri okuma %s %u ms sonra bitti\n",
		  s->kes_kaynak, !r && !(c0 & KK_HI_CHG_EN) ? "DOGRULANDI" : "DOGRULANAMADI", c0, r,
		  s->kapanista ? "kancadan" : "sigortadan", jiffies_to_msecs(jiffies - s->sigorta_t0));
	complete(&s->sigorta_bitti);
}

/* G42/G43: sigorta ve kapanış kancasının ortak yolu. Çağıran s->sigorta'yı 1 yapmış olmalı (artık CHG_EN=1 yok,
 * besleme yok). CHG_EN=0 + geri okuma ayrı işte; en çok zaman_ms beklenir, sonra her koşulda dönülür. */
static void kk_zamanli_kes(struct kk_sarj *s, unsigned int zaman_ms, const char *kaynak)
{
	unsigned long t0 = jiffies;

	reinit_completion(&s->sigorta_bitti);
	s->sigorta_t0 = t0;
	s->kes_kaynak = kaynak;
	queue_work(system_unbound_wq, &s->sigorta_isi);
	if (!wait_for_completion_timeout(&s->sigorta_bitti, msecs_to_jiffies(zaman_ms)))
		dev_emerg(s->dev, "kk: sarj: %s: CHG_EN=0 %u ms'de tamamlanmadi; reboot GECIKTIRILMIYOR\n", kaynak, zaman_ms);
	else
		dev_emerg(s->dev, "kk: sarj: %s: CHG_EN=0 islemi %u ms'de bitti\n", kaynak,
			  jiffies_to_msecs(jiffies - t0));
}

void kk_sarj_otg_ayarla(bool aktif)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);

	if (!s)
		return;
	WRITE_ONCE(s->otg_aktif, aktif);
}
EXPORT_SYMBOL_GPL(kk_sarj_otg_ayarla);

int kk_sarj_otg_bilgi(int *vbus, int *yuzde)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);

	if (!s)
		return -ENODEV;
	mutex_lock(&s->kilit);
	if (vbus)
		*vbus = s->vbus;
	if (yuzde)
		*yuzde = s->cap_var ? clamp((kk_kalan_pm(s) + 5) / 10, 0, 100) : -1;
	mutex_unlock(&s->kilit);
	return 0;
}
EXPORT_SYMBOL_GPL(kk_sarj_otg_bilgi);

void kk_sarj_sigorta(unsigned int zaman_ms)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);

	kk_fcp_sigorta();
	kk_otg_sigorta_kes();
	if (!s || atomic_xchg(&s->sigorta, 1))
		return;
	kk_zamanli_kes(s, zaman_ms, "sigorta");
}

/* ---------------- G43: kapanış kancası ---------------- */

#define KK_KANCA_MS 300

/* reboot/halt/poweroff (kernel_restart_prepare vb.; aygıtlar kapanmadan, I2C hâlâ çalışırken). Panikte çağrılmaz. */
static int kk_kapanis_kancasi(struct notifier_block *nb, unsigned long olay, void *veri)
{
	struct kk_sarj *s = container_of(nb, struct kk_sarj, kapanis_nb);
	const char *ad = olay == SYS_RESTART ? "restart" : olay == SYS_HALT ? "halt" :
			 olay == SYS_POWER_OFF ? "power-off" : "?";
	enum kk_durum d;

	if (atomic_xchg(&s->sigorta, 1)) {
		kk_otg_sigorta_kes();
		dev_emerg(s->dev, "kk: sarj: kapanis kancasi (%s): sigorta zaten atmis / politika durmus; atlandi\n", ad);
		return NOTIFY_DONE;
	}
	kk_otg_sigorta_kes();
	s->kapanista = true;
	/* kilit alınmaz (bir tik I2C'de takılı olabilir). Bayrak kalktıktan sonra süren bir tik CHG_EN=1 yazamaz ve
	 * besleyemez; pencere tam bu anda açılıyorsa ilk besleme -EPERM alır ve tik kendisi CHG_EN=0 yazar. */
	d = data_race(READ_ONCE(s->d));
	if (d != D_SARJ) {
		dev_emerg(s->dev, "kk: sarj: kapanis kancasi (%s): durum %s, SARJ degil -> yazma yok; politika durduruldu\n",
			  ad, kk_durum_ad[d]);
		return NOTIFY_DONE;
	}
	dev_emerg(s->dev, "kk: sarj: kapanis kancasi (%s): durum SARJ -> CHG_EN=0 (en cok %u ms; takilirsa reboot gecikmez)\n",
		  ad, KK_KANCA_MS);
	kk_zamanli_kes(s, KK_KANCA_MS, "kapanis kancasi");
	return NOTIFY_DONE;
}

/* ---------------- sysfs (yalnız daraltma) ---------------- */

#if IS_ENABLED(CONFIG_KK_SARJ_TEST)
/* G87 E2-2b (YALNIZ test imajı): ölçüm düzeni için salt okuma — SARJ durumundaysa pencere başından geçen ms, değilse -1 */
int kk_sarj_pencere_ms(void)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	int r = -1;

	if (!s)
		return -ENODEV;
	mutex_lock(&s->kilit);
	if (s->d == D_SARJ)
		r = jiffies_to_msecs(jiffies - s->d_bas);
	mutex_unlock(&s->kilit);
	return r;
}
EXPORT_SYMBOL_GPL(kk_sarj_pencere_ms);
#endif

static ssize_t durum_show(struct device *dev, struct device_attribute *at, char *buf)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	int o;

	if (!s)
		return -ENODEV;
	mutex_lock(&s->kilit);
	o = sysfs_emit(buf, "durum=%s%s%s dolduruyor=%u vbus=%d vbat=%d ibat=%d pil=%d%s ocv=%d CHG_EN=%u VTERM=%d ICHG=%d IIN=%d | bant %u-%u mV sicak/soguk %d/%d pencere(tam/kisa/bu)/dinlenme %u/%u/%u/%u sn yakin %u mV tik %u ms etkin=%u | gecis %u pencere %u yazma %u okuma_hata %u yazma_hata %u sigorta=%d | WDT=0x%02x besleme %u/%u sn (hata %u, pencerede %u, en uzun %u ms) wdt_kur %u dusus %u%s (arka uc %s)\n",
		       kk_durum_ad[s->d], s->d == D_ENGEL ? ":" : "", s->d == D_ENGEL ? kk_engel_ad[s->e] : "",
		       s->dolduruyor, s->vbus, s->vbat, s->ibat, s->pil_mc, s->sic_gecerli ? "" : "(gecersiz)",
		       s->ocv_var ? s->ocv : -1, !!(s->c0 & KK_HI_CHG_EN), kk_hi_vterm_mv(s->c2), kk_hi_ichg_ma(s->c1),
		       kk_hi_iin_ma(s->b0), s->alt_mv, s->ust_mv, s->sicak_mc, s->soguk_mc, s->pencere_sn,
		       s->kisa_pencere_sn, s->bu_pencere_sn, s->dinlenme_sn, s->yakin_mv, s->tik_ms, s->etkin, s->n_gecis, s->n_pencere, s->n_yazma, s->n_okuma_hata,
		       s->n_yazma_hata, atomic_read(&s->sigorta), s->wdt, s->n_besleme, s->besleme_sn, s->n_besleme_hata,
		       s->p_besleme, s->p_besleme_azami_ms, s->n_wdt_kur, s->n_dusus, s->besleme_kes ? " BESLEME-KESIK(TEST)" : "",
		       s->a.ad);
	mutex_unlock(&s->kilit);
	return o;
}
static DEVICE_ATTR_RO(durum);

/* yon: -1 yalnız düşürülebilir, +1 yalnız yükseltilebilir; alt/üst ek sınırla */
static ssize_t kk_daralt(struct device *dev, const char *ad, s32 *p, int yon, s32 alt, s32 ust,
			 const char *buf, size_t n)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	s32 v, eski;

	if (!s)
		return -ENODEV;
	if (kstrtos32(buf, 0, &v))
		return -EINVAL;
	mutex_lock(&s->kilit);
	eski = *p;
	if ((yon < 0 && v >= eski) || (yon > 0 && v <= eski) || v < alt || v > ust) {
		mutex_unlock(&s->kilit);
		dev_warn(dev, "kk: sarj: %s %d -> %d REDDEDILDI (yalniz daraltilabilir; izinli %d..%d)\n", ad, eski,
			 v, alt, ust);
		return -EPERM;
	}
	*p = v;
	mutex_unlock(&s->kilit);
	dev_info(dev, "kk: sarj: %s %d -> %d (daraltma)\n", ad, eski, v);
	return n;
}

#define KK_ESIK(ad, alan, yon, altf, ustf)							\
static ssize_t ad##_show(struct device *dev, struct device_attribute *at, char *buf)		\
{												\
	struct kk_sarj *s = READ_ONCE(kk_tek);							\
	return s ? sysfs_emit(buf, "%d\n", (int)s->alan) : -ENODEV;				\
}												\
static ssize_t ad##_store(struct device *dev, struct device_attribute *at, const char *buf, size_t n) \
{												\
	struct kk_sarj *s = READ_ONCE(kk_tek);							\
	if (!s)											\
		return -ENODEV;									\
	return kk_daralt(dev, #ad, (s32 *)&s->alan, yon, altf, ustf, buf, n);			\
}												\
static DEVICE_ATTR_RW(ad)

/* üst yalnız düşer (alt+20'nin altına inemez); alt yalnız yükselir (üst-20'yi geçemez) */
KK_ESIK(ust_mv, ust_mv, -1, (s32)s->alt_mv + 20, 4400);
KK_ESIK(alt_mv, alt_mv, +1, 3000, (s32)s->ust_mv - 20);
/* sıcak yalnız düşer (soğuk+1000'in altına inemez); soğuk yalnız düşer */
KK_ESIK(sicak_mc, sicak_mc, -1, s->soguk_mc + 1000, 60000);
KK_ESIK(soguk_mc, soguk_mc, -1, 0, s->sicak_mc - 1000);
/* pencere yalnız kısalır; dinlenme yalnız uzar */
KK_ESIK(pencere_sn, pencere_sn, -1, 1, 7200);
KK_ESIK(dinlenme_sn, dinlenme_sn, +1, 1, 7200);
/* G40: kısa pencere yalnız kısalır; "yakın" eşiği yalnız büyür (daha sık kısa pencere = daha az taşma) */
KK_ESIK(kisa_pencere_sn, kisa_pencere_sn, -1, 1, (s32)s->pencere_sn);
KK_ESIK(yakin_mv, yakin_mv, +1, 0, 300);

static ssize_t etkin_show(struct device *dev, struct device_attribute *at, char *buf)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);

	return s ? sysfs_emit(buf, "%u\n", s->etkin) : -ENODEV;
}
static ssize_t etkin_store(struct device *dev, struct device_attribute *at, const char *buf, size_t n)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	bool v;

	if (!s)
		return -ENODEV;
	if (kstrtobool(buf, &v))
		return -EINVAL;
	if (v) {
		dev_warn(dev, "kk: sarj: etkin 1 REDDEDILDI (yalniz kapatilabilir)\n");
		return -EPERM;
	}
	mutex_lock(&s->kilit);
	s->etkin = false;
	mutex_unlock(&s->kilit);
	dev_info(dev, "kk: sarj: etkin -> 0 (sarj kalici kapali; reboot'a kadar)\n");
	return n;
}
static DEVICE_ATTR_RW(etkin);

#if IS_ENABLED(CONFIG_KK_SARJ_TEST)
/* YALNIZ test imajı: sürmekte olan pencerede beslemeyi durdurur; CHG_EN'e dokunmaz. Pencere bitince kalkar. */
static ssize_t test_besleme_kes_store(struct device *dev, struct device_attribute *at, const char *buf, size_t n)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	bool v;

	if (!s)
		return -ENODEV;
	if (kstrtobool(buf, &v) || !v)
		return -EINVAL;
	mutex_lock(&s->kilit);
	if (s->d != D_SARJ) {
		mutex_unlock(&s->kilit);
		return -EBUSY;
	}
	s->besleme_kes = true;
	dev_warn(dev, "kk: sarj: TEST: besleme KESILDI (CHG_EN'e dokunulmadi; 0x90=0x%02x 0xE9=0x%02x); son beslemeden %u ms, son yazmadan %u ms\n",
		 s->c0, s->wdt, jiffies_to_msecs(jiffies - s->son_besleme), jiffies_to_msecs(jiffies - s->son_yazma));
	mutex_unlock(&s->kilit);
	return n;
}
static DEVICE_ATTR_WO(test_besleme_kes);
#endif

/* G123: kip (sunucu | mobil). Profiller çekirdekte tanımlı; sayı yazarak bant genişletilemez. Kip değişince bant o kipin
 * değerlerine döner; şarj açıksa kapatılır, durum DINLENME'ye alınır (taze OCV ile yeniden karar). */
static ssize_t kip_show(struct device *dev, struct device_attribute *at, char *buf)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);

	return s ? sysfs_emit(buf, "%s\n", kk_kip_ad[s->kip]) : -ENODEV;
}

static ssize_t kip_store(struct device *dev, struct device_attribute *at, const char *buf, size_t n)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	enum kk_kip yeni;
	const struct kk_profil *p;

	if (!s)
		return -ENODEV;
	if (sysfs_streq(buf, "sunucu"))
		yeni = KIP_SUNUCU;
	else if (sysfs_streq(buf, "mobil"))
		yeni = KIP_MOBIL;
	else
		return -EINVAL;
	mutex_lock(&s->kilit);
	if (atomic_read(&s->sigorta)) {
		mutex_unlock(&s->kilit);
		return -EPERM;
	}
	if (yeni == s->kip) {
		mutex_unlock(&s->kilit);
		return n;
	}
	p = yeni == KIP_MOBIL ? &kk_mobil : &s->sunucu;
	if (s->d == D_SARJ) {
		if (kk_kapat(s, "kip degisti"))
			kk_gec(s, D_ENGEL, E_YAZMA, "kip degisti; CHG_EN=0 yazilamadi");
		else
			kk_gec(s, D_DINLENME, E_YOK, "kip degisti");
	} else if (s->d == D_BEKLE) {
		kk_gec(s, D_DINLENME, E_YOK, "kip degisti");
	}
	dev_info(dev, "kk: sarj: kip %s -> %s: bant %u-%u -> %u-%u mV, vbat tavan %u -> %u mV, yakin %u -> %u mV\n",
		 kk_kip_ad[s->kip], kk_kip_ad[yeni], s->alt_mv, s->ust_mv, p->alt_mv, p->ust_mv, s->vbat_tavan_mv,
		 p->vbat_tavan_mv, s->yakin_mv, p->yakin_mv);
	s->alt_mv = p->alt_mv;
	s->ust_mv = p->ust_mv;
	s->vbat_tavan_mv = p->vbat_tavan_mv;
	s->yakin_mv = p->yakin_mv;
	s->dolduruyor = false;
	s->kip = yeni;
	s->n_kip++;
	mutex_unlock(&s->kilit);
	return n;
}
static DEVICE_ATTR_RW(kip);

/* yuzde (0-100) ve kalan_mah: çapa yoksa -1 */
static ssize_t yuzde_show(struct device *dev, struct device_attribute *at, char *buf)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	int o;

	if (!s)
		return -ENODEV;
	mutex_lock(&s->kilit);
	o = sysfs_emit(buf, "%d\n", s->cap_var ? clamp((kk_kalan_pm(s) + 5) / 10, 0, 100) : -1);
	mutex_unlock(&s->kilit);
	return o;
}
static DEVICE_ATTR_RO(yuzde);

/* G126: VBUS (STATUS0 b7 buck_ok): 1 var, 0 yok, -1 bilinmiyor; son tikin degeri (okuma yok) */
static ssize_t vbus_show(struct device *dev, struct device_attribute *at, char *buf)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);

	if (!s)
		return -ENODEV;
	return sysfs_emit(buf, "%d\n", READ_ONCE(s->vbus));
}
static DEVICE_ATTR_RO(vbus);

static ssize_t kalan_mah_show(struct device *dev, struct device_attribute *at, char *buf)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	int o;

	if (!s)
		return -ENODEV;
	mutex_lock(&s->kilit);
	o = sysfs_emit(buf, "%d\n", s->cap_var ? (int)div_s64(s->kalan_mams, 3600000) : -1);
	mutex_unlock(&s->kilit);
	return o;
}
static DEVICE_ATTR_RO(kalan_mah);

static ssize_t kapasite_mah_show(struct device *dev, struct device_attribute *at, char *buf)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);

	return s ? sysfs_emit(buf, "%u\n", s->kap_mah) : -ENODEV;
}
static DEVICE_ATTR_RO(kapasite_mah);

/* ayrıntı: kaynak, çapa yaşı, belirsizlik, çapadan beri sayım, coul donanım sayacı farkı (tanı; ham ve ~µAh) */
static ssize_t kalan_ayrinti_show(struct device *dev, struct device_attribute *at, char *buf)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	unsigned int bel;
	int o, pm;
	u32 d_o, d_i;

	if (!s)
		return -ENODEV;
	mutex_lock(&s->kilit);
	if (!s->cap_var) {
		o = sysfs_emit(buf, "bilinmiyor (capa yok: dinlenik ya da yuk alti OCV bekleniyor) kapasite_mah=%u kip=%s coul_cc=%s\n",
			       s->kap_mah, kk_kip_ad[s->kip], s->cc_kapali ? "kapali" : (s->cc_var ? "okunuyor" : "yok"));
		mutex_unlock(&s->kilit);
		return o;
	}
	bel = kk_belirsiz_pm(s);
	pm = kk_kalan_pm(s);
	d_o = s->cc_o - s->cc_o0;
	d_i = s->cc_i - s->cc_i0;
	o = sysfs_emit(buf, "yuzde=%d,%d kalan_mah=%d kapasite_mah=%u kaynak=%s capa_yas_sn=%u capa=%u belirsizlik=%%%u,%u sayim_mah=%d (capadan beri; - = sarj) kip=%s | coul_cc=%s ham_fark out=%u in=%u yaklasik_net_uAh=%d (DCXO 143153, kalibrasyonsuz; tani)\n",
		       pm / 10, pm % 10, (int)div_s64(s->kalan_mams, 3600000), s->kap_mah,
		       s->cap_tur == 1 ? "dinlenik-ocv" : "yuk-alti-ocv", jiffies_to_msecs(jiffies - s->cap_t) / 1000, s->n_capa,
		       bel / 10, bel % 10, (int)div_s64(s->kalan_capa_mams - s->kalan_mams, 3600000), kk_kip_ad[s->kip],
		       s->cc_kapali ? "kapali" : (s->cc_var ? "okunuyor" : "yok"), d_o, d_i,
		       (int)div_s64(((s64)d_o - (s64)d_i) * 143153, 10000000));
	mutex_unlock(&s->kilit);
	return o;
}
static DEVICE_ATTR_RO(kalan_ayrinti);

static struct attribute *kk_sarj_attrs[] = {
	&dev_attr_kip.attr, &dev_attr_vbus.attr, &dev_attr_yuzde.attr, &dev_attr_kalan_mah.attr, &dev_attr_kapasite_mah.attr,
	&dev_attr_kalan_ayrinti.attr,
	&dev_attr_durum.attr, &dev_attr_ust_mv.attr, &dev_attr_alt_mv.attr, &dev_attr_sicak_mc.attr,
	&dev_attr_soguk_mc.attr, &dev_attr_pencere_sn.attr, &dev_attr_dinlenme_sn.attr, &dev_attr_etkin.attr,
	&dev_attr_kisa_pencere_sn.attr, &dev_attr_yakin_mv.attr,
#if IS_ENABLED(CONFIG_KK_SARJ_TEST)
	&dev_attr_test_besleme_kes.attr,
#endif
	NULL
};
static const struct attribute_group kk_sarj_grup = { .name = "sarj", .attrs = kk_sarj_attrs };

/* ---------------- başlat / durdur ---------------- */

static u32 kk_dt(struct device *dev, const char *p, u32 vars)
{
	u32 v;

	return of_property_read_u32(dev->of_node, p, &v) ? vars : v;
}

struct kk_sarj *kk_sarj_baslat(struct device *dev, const struct kk_sarj_arka *a)
{
	struct kk_sarj *s;
	int r;

	if (kk_tek)
		return ERR_PTR(-EBUSY);
	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return ERR_PTR(-ENOMEM);
	s->dev = dev;
	s->a = *a;
	s->vbus = -1;	/* G126: ilk tikten once bilinmiyor */
	mutex_init(&s->kilit);
	init_completion(&s->sigorta_bitti);
	INIT_WORK(&s->sigorta_isi, kk_sigorta_isi);
	INIT_DELAYED_WORK(&s->tik, kk_tik);
	/* varsayılanlar cihaz değerleri; QEMU DT zaman ölçeğini kısaltır */
	s->tik_ms = kk_dt(dev, "karakutu,sarj-tik-ms", 5000);
	s->pencere_sn = kk_dt(dev, "karakutu,sarj-pencere-sn", 1200);
	s->dinlenme_sn = kk_dt(dev, "karakutu,sarj-dinlenme-sn", 180);
	s->kisa_pencere_sn = kk_dt(dev, "karakutu,sarj-kisa-pencere-sn", 300);
	s->yakin_mv = kk_dt(dev, "karakutu,sarj-yakin-mv", 45);
	s->bu_pencere_sn = s->kisa_pencere_sn;
	s->ust_mv = kk_dt(dev, "karakutu,sarj-ust-mv", 3929);
	s->alt_mv = kk_dt(dev, "karakutu,sarj-alt-mv", 3844);
	s->ocv_ibat_ma = kk_dt(dev, "karakutu,sarj-ocv-ibat-ma", 30);
	s->vbat_tavan_mv = kk_dt(dev, "karakutu,sarj-vbat-tavan-mv", 4150);
	s->sicak_mc = kk_dt(dev, "karakutu,sarj-sicak-mc", 42000);
	s->soguk_mc = kk_dt(dev, "karakutu,sarj-soguk-mc", 38000);
	s->besleme_sn = clamp_t(u32, kk_dt(dev, "karakutu,sarj-besleme-sn", 10), 1, 20);
#if IS_ENABLED(CONFIG_KK_SARJ_TEST)
	if (test_alt_mv || test_ust_mv || test_pencere_sn || test_dinlenme_sn) {
		u32 alt = test_alt_mv ? test_alt_mv : s->alt_mv, ust = test_ust_mv ? test_ust_mv : s->ust_mv;

		if (alt < 3700 || ust > 4100 || ust < alt + 10 || (test_pencere_sn && (test_pencere_sn < 30 || test_pencere_sn > 1200)) ||
		    (test_dinlenme_sn && (test_dinlenme_sn < 10 || test_dinlenme_sn > 600))) {
			dev_warn(dev, "kk: sarj: TEST parametreleri REDDEDILDI (alt %u ust %u pencere %u dinlenme %u); uretim degerleri kullaniliyor\n",
				 alt, ust, test_pencere_sn, test_dinlenme_sn);
		} else {
			s->alt_mv = alt;
			s->ust_mv = ust;
			if (test_pencere_sn)
				s->pencere_sn = test_pencere_sn;
			if (test_dinlenme_sn)
				s->dinlenme_sn = test_dinlenme_sn;
			dev_warn(dev, "kk: sarj: TEST IMAJI: cmdline ile bant %u-%u mV, pencere %u sn, dinlenme %u sn\n",
				 s->alt_mv, s->ust_mv, s->pencere_sn, s->dinlenme_sn);
		}
	}
#endif
	s->sunucu = (struct kk_profil){ .alt_mv = s->alt_mv, .ust_mv = s->ust_mv, .vbat_tavan_mv = s->vbat_tavan_mv,
				       .yakin_mv = s->yakin_mv };
	s->kip = KIP_SUNUCU;
	s->kap_mah = KK_KAP_MAH;
	s->r_mohm = clamp_t(u32, kk_dt(dev, "karakutu,sarj-r-mohm", KK_R_MOHM), 20, 500);
	s->etkin = true;
	s->d = D_BASLA;
	s->d_bas = jiffies;
	s->son_yazma = s->son_besleme = s->kapanis = s->son_tik = jiffies;
	r = devm_device_add_group(dev, &kk_sarj_grup);
	if (r)
		return ERR_PTR(r);
	WRITE_ONCE(kk_tek, s);
	s->kes_kaynak = "sigorta";
	s->kapanis_nb.notifier_call = kk_kapanis_kancasi;
	s->kapanis_nb.priority = 200;	/* erken: diğer reboot notifier'larından önce */
	register_reboot_notifier(&s->kapanis_nb);
	dev_info(dev, "kk: sarj: politika basladi (arka uc %s): bant %u-%u mV (OCV), pencere %u sn (ust esige < %u mV ya da taze OCV yoksa %u sn) / dinlenme %u sn, tik %u ms, sicak/soguk %d/%d m°C, OCV |ibat|<=%u mA, sarj altinda vbat tavan %u mV; parametre kapisi VTERM<=%d ICHG<=%d IIN<=%d; WDT katmani ACIK: pencere basi 0xE9=3, besleme 0xE8 b0 her %u sn; kapanis kancasi ACIK (SARJ'da CHG_EN=0, %u ms)%s\n",
		 a->ad, s->alt_mv, s->ust_mv, s->pencere_sn, s->yakin_mv, s->kisa_pencere_sn, s->dinlenme_sn, s->tik_ms, s->sicak_mc, s->soguk_mc,
		 s->ocv_ibat_ma, s->vbat_tavan_mv, KK_HI_VTERM_TAVAN, KK_HI_ICHG_TAVAN, KK_HI_IIN_TAVAN, s->besleme_sn, KK_KANCA_MS,
		 IS_ENABLED(CONFIG_KK_SARJ_TEST) ? "; TEST IMAJI (test_besleme_kes var)" : "");
	dev_info(dev, "kk: sarj: kip: %s (varsayilan); kipler cekirdekte tanimli: sunucu %u-%u mV, mobil %u-%u mV (tavan %u); yuzde/kalan_mah: kapasite %u mAh, OCV capasi + coulomb sayimi, R %u mOhm\n",
		 kk_kip_ad[s->kip], s->sunucu.alt_mv, s->sunucu.ust_mv, kk_mobil.alt_mv, kk_mobil.ust_mv, kk_mobil.vbat_tavan_mv,
		 s->kap_mah, s->r_mohm);
	schedule_delayed_work(&s->tik, 0);
	return s;
}

void kk_sarj_durdur(struct kk_sarj *s)
{
	if (IS_ERR_OR_NULL(s))
		return;
	unregister_reboot_notifier(&s->kapanis_nb);
	atomic_set(&s->sigorta, 1);
	cancel_delayed_work_sync(&s->tik);
	cancel_work_sync(&s->sigorta_isi);
	WRITE_ONCE(kk_tek, NULL);
}

int kk_sarj_faz4_bayrak(void *ctx)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	int b = 0;

	if (!s)
		return 0;
	if (READ_ONCE(s->d) == D_SARJ)
		b |= 1;
	if (atomic_read(&s->sigorta) || READ_ONCE(s->kapanista))
		b |= 2;
	if (READ_ONCE(s->otg_aktif))
		b |= 4;
	return b;
}
EXPORT_SYMBOL_GPL(kk_sarj_faz4_bayrak);

void kk_sarj_fcp_bilgi(bool *ust_ulasti, unsigned long *son_tik)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	bool u = false;

	if (!s) {
		if (ust_ulasti)
			*ust_ulasti = false;
		if (son_tik)
			*son_tik = jiffies;
		return;
	}
	if (ust_ulasti) {
		mutex_lock(&s->kilit);
		/* G186-C.2: ust sinir yalniz dinlenik OCV veya BEKLE durumuna gore (yuklu vbat 4300 mV kk-fcp'de) */
		if (s->ocv_var && s->ocv >= (int)s->ust_mv)
			u = true;
		else if (s->d == D_BEKLE)
			u = true;
		mutex_unlock(&s->kilit);
		*ust_ulasti = u;
	}
	if (son_tik)
		*son_tik = READ_ONCE(s->son_tik);
}
EXPORT_SYMBOL_GPL(kk_sarj_fcp_bilgi);

int kk_sarj_ust_mv(void)
{
	struct kk_sarj *s = READ_ONCE(kk_tek);
	int ust = 4284;

	if (!s)
		return ust;
	mutex_lock(&s->kilit);
	ust = (int)s->ust_mv;
	mutex_unlock(&s->kilit);
	return ust;
}
EXPORT_SYMBOL_GPL(kk_sarj_ust_mv);
