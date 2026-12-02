/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G77 (G76 karari (b) + bayat cerceve kurali): BSS gecisleri tek yoldan, ayril + baglan.
 *
 *  - Bagliyken connect (wpa roam: ayni ag blogu, prev_bssid ile cfg80211'den gecer) kapida -EALREADY ile geri cevrilir;
 *    kapi ve surucu durumu degismez. wpa 2.10 driver_nl80211.c:6474-6486 -EALREADY'de kendiliginden ayrilip
 *    (NL80211_CMD_DISCONNECT) yeniden connect yapar. "Bagli" = onayli BSSID var VE (cfg80211 bagli YA DA kabul edilmis
 *    connect'in sonucu gelmedi).
 *  - Onayli BSSID yalniz bagli degilken atanir. Ayrilma (disconnect op, surucu KICK_USER'i bitirip yanit verdikten sonra;
 *    ayrilma cercevesi o anda kapidan gecmistir: hmac_config_kick_user -> STAGE_1 -> hcc_tx es zamanli) onayi birakir.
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
	int yerel_ayrilma;	/* bizim ayrilmamiz basarili; surucunun bir sonraki ayrilma bildirimi yerel */
	struct kk_bayat bayat;
};

static inline void kk_bayat_birak(struct kk_bayat *b, const unsigned char *bssid, unsigned long simdi_ms)
{
	memcpy(b->eski, bssid, 6);
	b->var = 1;
	b->bas_ms = simdi_ms;
}

/* connect kapisi. 1 = bagliyken (durum DEGISMEZ, cagiran -EALREADY doner); 0 = kabul, onay = yeni.
 * Bagli degilken onceki onay farkliysa bayat penceresine gecer (degistirilen). */
static inline int kk_gecis_connect(struct kk_gecis *g, const unsigned char *yeni, int cfg_bagli, unsigned long simdi_ms)
{
	if (g->onay_var && (cfg_bagli || g->baglaniyor))
		return 1;
	if (g->onay_var && memcmp(g->onay, yeni, 6))
		kk_bayat_birak(&g->bayat, g->onay, simdi_ms);
	memcpy(g->onay, yeni, 6);
	g->onay_var = 1;
	g->baglaniyor = 1;
	return 0;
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
	g->yerel_ayrilma = 1;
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
