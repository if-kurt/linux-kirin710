/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G76 (G75 karari (a), 4.9 davranisi): bagliyken yeni BSS'e connect (wpa roam / bant degisimi) gelince
 * surucu once ESKI AP'ye deauth gonderir (hmac_config.c hmac_config_connect "vap is connecting or connected" ->
 * hmac_mgmt_send_deauth_frame(eski kullanici, MAC_AUTH_NOT_VALID)). Connect kapisi onayli BSSID'yi yeniye cevirdigi icin
 * bu cerceve G75'te RED -> m3b DUR oldu. Kural: connect gecisinde (onayli BSSID degisti) ESKI BSSID'ye TEK bir ayrilma
 * cercevesi (DEAUTH 0xc0 / DISASSOC 0xa0; a1 = a3 = eski BSSID, a2 = kendi MAC), gecisten sonra en cok KK_AYR_PENCERE_MS
 * icinde. Ikinci cerceve, baska adres, pencere disi, gecis disi -> hak yok (kapi eskisi gibi RED -> DUR).
 * Saf mantik (cekirdek ve kullanici alani birim sinamasi ayni kodu kullanir); kilit ve zaman cagirandadir.
 */
#ifndef KK_M3C_AYRILMA_H
#define KK_M3C_AYRILMA_H
#define KK_AYR_PENCERE_MS	3000

struct kk_ayr {
	unsigned char eski[6];
	int hak;		/* 1 = tek ayrilma cercevesi hakki var */
	unsigned long bas_ms;	/* gecis ani (ms; cagiran saati) */
};

/* onayli BSSID eski -> yeni degisirken: eski gecerli ve yeniden farkliysa tek hak (onceki hak her durumda silinir) */
static inline void kk_ayr_gecis(struct kk_ayr *a, const unsigned char *eski, int eski_var, const unsigned char *yeni,
				unsigned long simdi_ms)
{
	a->hak = eski_var && memcmp(eski, yeni, 6) != 0;
	if (a->hak) {
		memcpy(a->eski, eski, 6);
		a->bas_ms = simdi_ms;
	}
}

/* 0: izin (hak tuketildi). <0: izin yok (-1 hak yok, -2 pencere doldu (hak silinir), -3 adres/kendi MAC uymuyor) */
static inline int kk_ayr_dene(struct kk_ayr *a, const unsigned char *a1, const unsigned char *a2, const unsigned char *a3,
			      const unsigned char *kendi, int kendi_var, unsigned long simdi_ms)
{
	if (!a->hak)
		return -1;
	if (simdi_ms - a->bas_ms > KK_AYR_PENCERE_MS) {
		a->hak = 0;
		return -2;
	}
	if (!kendi_var || memcmp(a1, a->eski, 6) || memcmp(a3, a->eski, 6) || memcmp(a2, kendi, 6))
		return -3;
	a->hak = 0;
	return 0;
}
#endif
