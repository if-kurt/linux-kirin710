/* SPDX-License-Identifier: GPL-2.0 */
/* Kara Kutu G55 M3b: port <-> kk yapıştırıcı arayüzü (kk_m3b.c). Port nesnelerine kk_port_on.h üzerinden girer. */
#ifndef KK_M3B_KAPI_H
#define KK_M3B_KAPI_H
struct sdio_func;
struct oal_sdio;
struct sk_buff;
struct net_device;
int kk_m3b_guc_acik(void);
int kk_m3b_durdu(void);
void kk_m3b_dur(const char *neden);
void kk_m3b_fn_ver(struct sdio_func *f);
int kk_m3b_sdio_devral(struct oal_sdio *hi_sdio);
int kk_m3b_baslat(struct sdio_func *f);
int kk_m3b_msg_red(unsigned int val);
/* HCC tx beyaz listesi: 0 izin, <0 red (red -> kk_m3b_dur) */
int kk_m3b_tx_kapi(unsigned int main_type, unsigned int sub_type, unsigned int ext_len, const void *pay, unsigned int pay_len);
/* G56 M3b-2: cali olayı kaydı / düşürme (DUR yok) ve init'i atlanmış yol koruması (sayaç + kayıt + iş kuyruğundan DUR) */
void kk_m3b_cali_kayit(unsigned int idx, unsigned int netbuf_len, unsigned int kopya, unsigned int ofs, int son);
void kk_m3b_cali_dus(const char *neden, unsigned int idx, unsigned int netbuf_len);
void kk_m3b_koruma(const char *ad);
/* G61-4: SDIO FIFO aktarim sayaci (rw 0 okuma/rx, 1 yazma/tx); yalniz sayar */
void kk_m3b_sdio_say(int rw, unsigned int bayt, unsigned int paket);
#ifdef CONFIG_KK_HI1102_M3C
/* G57 M3c (platform/kk_m3c.c): ortak durum, veri (L3) süzgeci, sayaçlar. Adresler hiçbir satırda basılmaz. */
enum { KK_M3C_S_VERI_IZIN, KK_M3C_S_VERI_RED, KK_M3C_S_EAPOL, KK_M3C_S_DHCP, KK_M3C_S_ARP, KK_M3C_S_ICMP,
       KK_M3C_S_AUTH, KK_M3C_S_ASSOC, KK_M3C_S_DEAUTH, KK_M3C_S_DISASSOC, KK_M3C_S_BA, KK_M3C_S_ANAHTAR,
       KK_M3C_S_ANAHTAR_SIL, KK_M3C_S_VARSAYILAN, KK_M3C_S_ANAHTAR_RED, KK_M3C_S_PS_KURULMADI, KK_M3C_S_HATA_AYIKLAMA,
       KK_M3C_S_MAC_MASKE, KK_M3C_S_TCP, KK_M3C_S_UDP,
       /* G60-2: veri RED turleri (xmit suzgeci; toplami veri_red'e esit) */
       KK_M3C_S_RED_DUR, KK_M3C_S_RED_KISA, KK_M3C_S_RED_MAC, KK_M3C_S_RED_ETHERTYPE, KK_M3C_S_RED_IPV6, KK_M3C_S_RED_BASLIK,
       KK_M3C_S_RED_PARCA, KK_M3C_S_RED_PROTOKOL, KK_M3C_S_RED_UDP, KK_M3C_S_RED_ICMP, KK_M3C_S_RED_HEDEF, KK_M3C_S_RED_KAYNAK,
       /* G77 (kk_m3c_gecis.h): bagliyken connect -> -EALREADY; eski BSSID'ye pencere ici veri cercevesi -> DUSURULDU */
       KK_M3C_S_CONNECT_BAGLIYKEN, KK_M3C_S_BAYAT_VERI,
       /* G77 W5b: baglanirken gelen ikinci connect yutuldu (hata yok; cfg80211 ssid_len korunur) */
       KK_M3C_S_CONNECT_YUTULDU,
       /* G83 get_station (cfg 483 sorgusu): gonderilen, gecerli yanit, onbellekten, zaman asimi, kisa/gecersiz yanit,
          reddedilen (onayli BSSID degil / ilk sorgudan once hiz siniri), gonderim hatasi */
       KK_M3C_S_STA_SORGU, KK_M3C_S_STA_YANIT, KK_M3C_S_STA_ONBELLEK, KK_M3C_S_STA_ZAMAN, KK_M3C_S_STA_KISA,
       KK_M3C_S_STA_RED, KK_M3C_S_STA_HATA,
       /* G118: cfg80211'e verilmeyip dusurulen yonetim cerceveleri (mgmt_stypes yok / wdev yok / kisa cerceve) */
       KK_M3C_S_MGMT_DUSEN,
#ifdef CONFIG_KK_HI1102_M3C_P2P
       /* G122/G134 MS-MICE E0+E1a: netdev'siz P2P_DEVICE + P2P-DEV VAP + 2,4 GHz ROC sayaclari */
       KK_M3C_S_P2P_EKLE, KK_M3C_S_P2P_SIL, KK_M3C_S_P2P_TX_RED, KK_M3C_S_P2P_KAYIT,
       KK_M3C_S_P2P_VAP_AC, KK_M3C_S_P2P_VAP_KAPA, KK_M3C_S_P2P_ROC_IZIN, KK_M3C_S_P2P_ROC_RED, KK_M3C_S_P2P_ROC_BITTI,
#ifdef CONFIG_KK_HI1102_M3C_P2P_E1B
       /* G135 MS-MICE E1b: cfg 314 tip 2 APP_IE, P2P ProbeReq RX, WCTX 8 ProbeRsp TX ve RED sayaclari */
       KK_M3C_S_P2P_APP_IE, KK_M3C_S_P2P_PRBREQ_RX, KK_M3C_S_P2P_PRBRSP_TX, KK_M3C_S_P2P_PRBRSP_RED,
#ifdef CONFIG_KK_HI1102_M3C_MICE_MDNS
       /* G136 MS-MICE E2: yalniz dinle=1 penceresinde kendi adimiz icin mDNS TX ve RED sayaclari */
       KK_M3C_S_MDNS_TX, KK_M3C_S_MDNS_RED,
#endif
#endif
#endif
#ifdef CONFIG_KK_HI1102_M3C_AP
       /* G179 M-6 yedek router AP kipi sayaclari */
       KK_M3C_S_AP_AC, KK_M3C_S_AP_KAPA, KK_M3C_S_AP_RED, KK_M3C_S_AP_MGMT, KK_M3C_S_AP_VERI,
#endif
       KK_M3C_S_SAYI };
void kk_m3c_say(int i);
int kk_m3c_sayac_yaz(char *b, int boy);
void kk_m3c_kendi_mac(struct net_device *dev, const unsigned char *mac);
int kk_m3c_adres_denetle(const unsigned char *a1, const unsigned char *a2, const unsigned char *a3);
int kk_m3c_bssid_mi(const unsigned char *a);
int kk_m3c_bssid_al(unsigned char *a);	/* G83: onayli BSSID'yi kopyalar; yoksa 0 */
extern int kk_m3c_sta_sorgu;		/* G83: kk_m3b.c, get_station (cfg 483) 0/1 */
#ifdef CONFIG_KK_HI1102_M3C_P2P
extern int kk_m3c_p2p_dev;		/* G122/G134: wiphy kaydinda P2P_DEVICE + mgmt_stypes + ROC ilani (0444, varsayilan 1) */
extern int kk_m3c_p2p_dinle;		/* G134: P2P dinleme acma anahtari (0644, varsayilan 0 = kapali; 0->1 pencereyi sifirlar) */
int kk_m3c_gecis_mesgul(void);		/* 1 = STA connect/disconnect gecisi suruyor -> ROC -EBUSY */
void kk_m3c_p2p_vap_ac(int vap_id);
void kk_m3c_p2p_vap_kapa(int vap_id);
int kk_m3c_p2p_vap_id(void);		/* -1 = yok, >= 0 = aktif P2P-DEV VAP id */
void kk_m3c_p2p_pencere_sifirla(void);
unsigned long kk_m3c_p2p_pencere_nesil(void);
void kk_m3c_p2p_roc_son_kapat(void);
#ifdef CONFIG_KK_HI1102_M3C_P2P_E1B
void kk_m3c_p2p_mac_ayarla(const unsigned char *mac);
void kk_m3c_p2p_mac_temizle(void);
int  kk_m3c_p2p_mac_mi(const unsigned char *mac);
void kk_m3c_p2p_roc_kanal_ayarla(int ch);
int  kk_m3c_p2p_roc_kanal(void);
void kk_m3c_p2p_prbreq_kaydet(const unsigned char *sa);
int  kk_m3c_p2p_hedef_izinli(const unsigned char *da);
int  kk_m3c_p2p_prbreq_hiz_doldu(void);
int  kk_m3c_p2p_wal_hiz_al(void);
int  kk_m3c_p2p_hcc_hiz_izinli(void);
void kk_m3c_p2p_pencere_baslat(void);
int  kk_m3c_p2p_pencere_aktif(void);
#endif
#endif
/* G77 gecis kapisi (kk_m3c_gecis.h): KK_GECIS_KABUL (onay = bssid) / _BAGLIYKEN (-EALREADY) / _YUT (0, hicbir sey yapma) */
#ifndef KK_GECIS_KABUL	/* kk_m3c_gecis.h ile ayni */
#define KK_GECIS_KABUL		0
#define KK_GECIS_BAGLIYKEN	1
#define KK_GECIS_YUT		2
#endif
int kk_m3c_baglan_karar(const unsigned char *bssid, int cfg_bagli);
void kk_m3c_baglan_iptal(void);		/* kabul edilen connect surucude hemen basarisiz */
void kk_m3c_ayrilma_basla(void);	/* disconnect op, KICK'ten once: bildirim yerel sayilsin */
void kk_m3c_ayrilma_hata(void);		/* disconnect op basarisiz */
void kk_m3c_ayrildi(void);		/* disconnect op basarili: onay birakilir (bayat penceresi) */
void kk_m3c_baglanti_sonucu(void);	/* surucu connect sonucu bildirdi */
int kk_m3c_ayrilma_bildirimi(void);	/* surucu ayrilma bildirdi: 1 = yerel (bizim ayrilmamiz) */
/* HCC kapisi: 1 = bayat veri cercevesi (eski BSSID, pencere ici; sayilir, hiz sinirli kayit) -> dusur, DUR yok */
int kk_m3c_bayat_veri(const unsigned char *a1, const unsigned char *a2);
extern const char kk_m3c_dusur_neden[];	/* kk_m3c_tx_izinli bu isaretciyi donerse: DUSUR (RED/DUR degil) */
#ifdef CONFIG_KK_HI1102_M3C_AP
#define KK_M3C_AP_MAX_STA	5
extern int kk_m3c_ap_ac;		/* G179: AP anahtari (0600, varsayilan 0 = kapali) */
void kk_m3c_ap_durum_ayarla(int aktif);
int  kk_m3c_ap_aktif(void);
int  kk_m3c_kendi_mac_mi(const unsigned char *a);
#endif
const char *kk_m3c_l3_izinli(unsigned int tur, const unsigned char *l3, unsigned int n, const unsigned char *src, int *sinif);
const char *kk_m3c_l3_izinli_dst(unsigned int tur, const unsigned char *l3, unsigned int n, const unsigned char *src, const unsigned char *dst, int *sinif);
int kk_m3c_veri_suz(struct sk_buff *skb, struct net_device *dev);
const char *kk_m3c_mac_kaynak(void);
struct cfg80211_bss;
struct cfg80211_bss *kk_m3c_bss_al(void);
#endif
#endif
