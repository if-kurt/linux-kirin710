/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G76 P: m3b yoklama karari (saf mantik; cekirdek kk_yokla ve kullanici alani model sinamasi ayni kodu kullanir).
 * Yeni SDIO yazma sinifi YOK: ayni oal_sdio_do_isr okumalari, yalniz aralari degisir.
 *  kip 0 (eski, G55-G75): her okumadan sonra 10 ms uyku; 1 sn veri yoksa 100 ms.
 *  kip 1 (uyarlanir): okuma veri isledi ise (func1 data/msg kesme sayaci artti) UYUMADAN yeniden okur; ust sinir
 *        KK_YK_ARDISIK okuma ya da KK_YK_DILIM_US dilim. Dilim veri varken dolduysa kisa uyku (KK_YK_KISA_US; baska islere
 *        yer acar); okuma veri bulmadiysa eski uyku (10 ms; 1 sn bossa 100 ms) -> bosta uyanma hizi kip 0 ile ayni.
 */
#ifndef KK_M3B_YOKLAMA_H
#define KK_M3B_YOKLAMA_H
#define KK_YK_ARDISIK		16	/* bir dilimde en cok okuma (veri okumasi ~2-5 ms: dilim once dolar; kucuk paketlerde sinir) */
#define KK_YK_DILIM_US		5000	/* bir dilimin en uzun suresi */
#define KK_YK_KISA_US		1000	/* dilim veri varken dolunca uyku (usleep_range alt siniri; ust = 2x) */
#define KK_YK_NORMAL_MS		10	/* KK_M3B_YOKLAMA_MS */
#define KK_YK_BOS_MS		100	/* KK_M3B_BOS_MS */
#define KK_YK_BOS_ESIK_MS	1000	/* bu kadar veri yoksa bos uyku */
#define KK_YK_KES_YEDEK_MS	1000	/* G149: kesme (kip 2) etkinken yedek yoklama zaman asimi (>= 1000 ms) */
#define KK_YK_KES_YEDEK_ALT	100
#define KK_YK_KES_YEDEK_UST	5000

enum { KK_YK_DEVAM, KK_YK_UYU_KISA, KK_YK_UYU_NORMAL, KK_YK_UYU_BOS };

/* bir okumadan sonra: kip, bu okuma veri isledi mi, dilimdeki okuma sayisi (bu dahil), dilim basindan gecen us,
 * son veriden beri gecen ms */
static inline int kk_yk_karar(int kip, int veri, int adim, unsigned long gecen_us, unsigned long verisiz_ms)
{
	if (kip >= 1 && veri) {	/* G81: kip 2 (kesme) veri varken kip 1 gibi surer */
		if (adim < KK_YK_ARDISIK && gecen_us < KK_YK_DILIM_US)
			return KK_YK_DEVAM;
		return KK_YK_UYU_KISA;
	}
	return verisiz_ms > KK_YK_BOS_ESIK_MS ? KK_YK_UYU_BOS : KK_YK_UYU_NORMAL;
}

/*
 * Kara Kutu G80 P2: TX akis denetimi/kredi bekliyorken (kuyrukta veri var, gonderilemiyor) yoklama veri varmis gibi surer
 * (uyumadan, ust sinirlar P ile ayni: KK_YK_ARDISIK / KK_YK_DILIM_US, sonra kisa uyku). Kredi ve akis denetimi iletileri
 * ancak do_isr turunda gelir; P2 kapaliyken bekleme 10 ms (1 sn bossa 100 ms) uykuya kalir. Bir bekleme bolumu
 * KK_YK_P2_AZAMI_MS'yi asarsa P2 o bolumde birakir (cihaz kredi vermiyorsa yoklama ~500/sn'de takilmasin). Yalniz kip 1.
 */
#define KK_YK_P2_AZAMI_MS	2000
/*
 * G81 kip 2 (kesme): veri yokken uyku yerine Hi1102 wake pini (AO PL061 pin 3, yukselen kenar) kesmesini bekler; yedek
 * yoklama KK_YK_BOS_MS (100 ms). Kesme kayitli degilse ya da firtina korumasi kapattiysa kip 1 gibi uyur.
 * Firtina: veri getirmeyen kesme uyanmasi 1 sn'de KK_YK_KES_BOS_AZAMI'yi asarsa kesme kapatilir, kip 1'e dusulur.
 */
#define KK_YK_KES_BOS_AZAMI	200
enum { KK_YK_BEKLE_UYKU, KK_YK_BEKLE_KESME };
static inline int kk_yk_bekleme(int kip, int kesme_hazir, int karar)
{
	if (kip == 2 && kesme_hazir && (karar == KK_YK_UYU_NORMAL || karar == KK_YK_UYU_BOS))
		return KK_YK_BEKLE_KESME;
	return KK_YK_BEKLE_UYKU;
}
/* 1 sn pencerede veri getirmeyen kesme uyanmasi sayisi esigi asti mi */
static inline int kk_yk_firtina(unsigned int bos_kesme_pencere)
{
	return bos_kesme_pencere > KK_YK_KES_BOS_AZAMI;
}
/*
 * G80 P2 kip 2 ("TX etkin"): son yoklama turundan beri cihaza paket gonderildiyse (gonderim akiyor) normal/bos uyku yerine
 * kisa uyku (KK_YK_KISA_US): gelen TCP ACK'leri ~16 ms yerine ~1-2 ms icinde okunur. Gonderim yokken davranis ayni.
 */
static inline int kk_yk_p2_tx(int karar, int p2, int tx_etkin)
{
	if (p2 >= 2 && tx_etkin && (karar == KK_YK_UYU_NORMAL || karar == KK_YK_UYU_BOS))
		return KK_YK_UYU_KISA;
	return karar;
}
static inline int kk_yk_veri_p2(int veri, int p2, int tx_bekle, unsigned long bekle_ms)
{
	return veri || (p2 && tx_bekle && bekle_ms < KK_YK_P2_AZAMI_MS);
}
#endif
