/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G77 (G76 karari (b) + bayat cerceve kurali): BSS gecisleri tek yoldan, ayril + baglan.
 *
 *  - Bagliyken connect (wpa roam: ayni ag blogu, prev_bssid ile cfg80211'den gecer) kapida -EALREADY ile geri cevrilir;
 *    kapi ve surucu durumu degismez. wpa 2.10 driver_nl80211.c:6474-6486 -EALREADY'de kendiliginden ayrilip
 *    (NL80211_CMD_DISCONNECT) yeniden connect yapar. "Bagli" = cfg80211 bagli (wdev->connected). cfg80211 bu durumda
 *    hatada ssid_len'i KORUR (sme.c cfg80211_connect: "if (!wdev->connected) ssid_len = 0").
 *  - G77 W5b (cihazda W5 T2 roam 2 kilidi): cfg80211 bagli DEGILKEN connect op'tan donen HER hata ssid_len'i sifirlar;
 *    bekleyen bir connect sonra basarili olursa cfg80211 "bagli, ssid_len 0" kalir ve hicbir disconnect surucuye inmez
 *    (cfg80211_disconnect yalniz ssid_len != 0 iken rdev_disconnect). Bu yuzden baglanirken (kabul edilmis connect'in
 *    sonucu gelmedi) gelen ikinci connect HATA ALMAZ: durum degismeden yutulur (0), bekleyen connect sonuclanir.
 *  - Onayli BSSID yalniz bagli degilken atanir. Ayrilma (disconnect op, surucu KICK_USER'i bitirip yanit verdikten sonra;
 *    ayrilma cercevesi o anda kapidan gecmistir: hmac_config_kick_user -> STAGE_1 -> hcc_tx es zamanli) onayi birakir.
 *    Yerel ayrilma bayragi KICK'ten ONCE kurulur: surucunun ayrilma bildirimi KICK yanitindan once islenebilir (W5 T2).
 *  - Bayat veri: birakilan / degistirilen onayli BSSID'ye giden VERI cercevesi (HOST_DRX; a1 = eski BSSID, a2 = kendi MAC),
 *    birakildiktan sonraki KK_BAYAT_PENCERE_MS icinde HCC kapisinda DUSURULUR (havaya cikmaz, sayilir). Pencere disi,
 *    baska adres, a2 uymaz, veri disi tur -> kapi eskisi gibi RED -> DUR.
 *  - Bizim ayrilmamizin surucu bildirimi (wal_disasoc_comp_proc_sta) cfg80211'e "yerel" (locally_generated) gider; boylece
 *    wpa'nin beklenen yerel ayrilma olayi (ignore_next_local_disconnect) yeniden baglanmayi bozmaz. AP kaynakli ayrilma
 *    eskisi gibi "AP'den".
 * Saf mantik (cekirdek ve kullanici alani birim sinamasi ayni kodu kullanir); kilit ve saat cagirandadir.
 */
#ifndef KK_M3C_GECIS_H
#define KK_M3C_GECIS_H
#define KK_BAYAT_PENCERE_MS	3000

struct kk_bayat {
	unsigned char eski[6];
	int var;
	unsigned long bas_ms;	/* birakma / degistirme ani (ms; cagiran saati) */
};

struct kk_gecis {
	unsigned char onay[6];	/* onayli BSSID (HCC kapisinin adres denetimi) */
	int onay_var;
	int baglaniyor;		/* connect kabul edildi, sonuc (cfg80211 connect result) gelmedi */
	int yerel_ayrilma;	/* bizim ayrilmamiz suruyor / bitti; surucunun bir sonraki ayrilma bildirimi yerel */
	struct kk_bayat bayat;
};

static inline void kk_bayat_birak(struct kk_bayat *b, const unsigned char *bssid, unsigned long simdi_ms)
{
	memcpy(b->eski, bssid, 6);
	b->var = 1;
	b->bas_ms = simdi_ms;
}

#ifndef KK_GECIS_KABUL	/* kk_m3b_kapi.h ile ayni */
#define KK_GECIS_KABUL		0
#define KK_GECIS_BAGLIYKEN	1	/* cfg80211 bagli: cagiran -EALREADY doner (cfg80211 ssid_len'i korur) */
#define KK_GECIS_YUT		2	/* baglaniyor: cagiran 0 doner, hicbir sey yapmaz (bekleyen connect sonuclanir) */
#endif

/* connect kapisi; BAGLIYKEN / YUT'ta durum DEGISMEZ. KABUL: onay = yeni; onceki onay farkliysa bayat penceresine gecer
 * (degistirilen: AP atmis, cfg80211 bagli degil). Ayrildiktan sonra cfg80211 ayrilma olayini henuz islemediyse (hala
 * bagli) BAGLIYKEN doner: o olay yeni baglanmanin ssid_len'ini sifirlamasin. */
static inline int kk_gecis_connect(struct kk_gecis *g, const unsigned char *yeni, int cfg_bagli, unsigned long simdi_ms)
{
	if (cfg_bagli)
		return KK_GECIS_BAGLIYKEN;
	if (g->baglaniyor)
		return KK_GECIS_YUT;
	if (g->onay_var && memcmp(g->onay, yeni, 6))
		kk_bayat_birak(&g->bayat, g->onay, simdi_ms);
	memcpy(g->onay, yeni, 6);
	g->onay_var = 1;
	g->baglaniyor = 1;
	return KK_GECIS_KABUL;
}

/* disconnect op KICK'ten once: surucunun bu ayrilma bildirimi (yanittan once de gelebilir) yerel sayilsin */
static inline void kk_gecis_ayrilma_basla(struct kk_gecis *g)
{
	g->yerel_ayrilma = 1;
}

/* disconnect op basarisiz: bildirim beklenmez */
static inline void kk_gecis_ayrilma_hata(struct kk_gecis *g)
{
	g->yerel_ayrilma = 0;
}

/* kabul edilen connect surucude hemen basarisiz (tele hicbir sey gitmedi): onay geri alinir, bayat penceresi korunur */
static inline void kk_gecis_connect_hata(struct kk_gecis *g)
{
	g->onay_var = 0;
	g->baglaniyor = 0;
}

/* disconnect op basarili (KICK_USER bitti): onay birakilir -> bayat penceresi */
static inline void kk_gecis_ayrildi(struct kk_gecis *g, unsigned long simdi_ms)
{
	if (g->onay_var)
		kk_bayat_birak(&g->bayat, g->onay, simdi_ms);
	g->onay_var = 0;
	g->baglaniyor = 0;
}

/* surucu connect sonucunu bildirdi (basarili ya da degil) */
static inline void kk_gecis_sonuc(struct kk_gecis *g)
{
	g->baglaniyor = 0;
	g->yerel_ayrilma = 0;
}

/* surucu ayrilma bildirdi: 1 = yerel (bizim ayrilmamizin bildirimi; bayrak tuketilir). Yerel degilse (AP / surucu kaynakli)
 * baglanma da bitmistir. Onay burada birakilmaz (bayat bildirim yeni onayi silmesin); cfg80211 bagli degil olunca
 * sonraki connect kabul edilir ve eski onay bayat penceresine gecer. */
static inline int kk_gecis_ayrilma_bildirimi(struct kk_gecis *g)
{
	int y = g->yerel_ayrilma;

	g->yerel_ayrilma = 0;
	if (!y)
		g->baglaniyor = 0;
	return y;
}

/* HCC kapisi, adres denetimi tutmayan VERI cercevesi: 0 = bayat (dusur). <0: kural disi (-1 kayit yok, -2 pencere doldu
 * (kayit silinir), -3 a1 eski BSSID degil, -4 a2 kendi MAC degil). *gecen = birakmadan beri ms. */
static inline int kk_bayat_dene(struct kk_bayat *b, const unsigned char *a1, const unsigned char *a2,
				const unsigned char *kendi, int kendi_var, unsigned long simdi_ms, unsigned long *gecen)
{
	*gecen = 0;
	if (!b->var)
		return -1;
	*gecen = simdi_ms - b->bas_ms;
	if (*gecen > KK_BAYAT_PENCERE_MS) {
		b->var = 0;
		return -2;
	}
	if (memcmp(a1, b->eski, 6))
		return -3;
	if (!kendi_var || memcmp(a2, kendi, 6))
		return -4;
	return 0;
}
#endif
