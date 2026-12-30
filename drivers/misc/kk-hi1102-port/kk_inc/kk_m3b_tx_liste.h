/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G55 M3b: HCC tx beyaz listesi (B1/B2; derleme zamanı tablo). Kaynak: m3b/HCC-PROTOKOL.md §1.2, §2, §6.
 * Tel: hcc_tx'e gelen tampon = 3 B frw ext {nest_type, nest_sub, vap/dev/chip} + yük. Yalnız HCC (WIFI, 0), extend 3.
 * frw tip/alt tip AYGIT (4.9 orj) numaraları; DFS/EDCA_OPT_AP açık derlendiği için host enum'u aynı (Kbuild notu).
 * Liste dışı her tx -> kk_m3b_dur (gönderilmez). İzinliler tek başına çerçeve yayını üretmez [Ç firmware = dmac referansı].
 */
#ifndef KK_M3B_TX_LISTE_H
#define KK_M3B_TX_LISTE_H

#define KK_NEST_HOST_CRX	1
#define KK_NEST_WLAN_CTX	7
#define KK_HCRX_CREATE_CFG_VAP	1
#define KK_HCRX_SYN_CFG		2
#define KK_WCTX_SCAN_REQ	6
#define KK_WCTX_SET_RX_FILTER	23

static inline unsigned int kk_u16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static inline unsigned int kk_u32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned int)p[3] << 24); }

/* TR kanalları (port wal_regdb TR: 2402-2482, 5170-5330, 5490-5710, 5735-5835) */
static inline int kk_tr_kanal(unsigned int ch, unsigned int band)
{
	if (band == 0)
		return ch >= 1 && ch <= 13;
	if (band == 1)
		return (ch >= 36 && ch <= 64 && !(ch % 4)) || (ch >= 100 && ch <= 140 && !(ch % 4)) ||
		       (ch >= 149 && ch <= 165 && (ch % 4) == 1);
	return 0;
}

/* cfg-id (us_len, gövde b) denetimi; NULL = izin */
static const char *kk_cfg_izinli(unsigned int id, const unsigned char *b, unsigned int ul)
{
	unsigned int i;

	switch (id) {
	case 100:	/* ADD_VAP: STA, p2p 0 */
	case 102:	/* DEL_VAP */
		if (ul != 24) return "ADD/DEL_VAP boy";
		if (id == 100 && b[0] != 1) return "ADD_VAP STA degil";
		if (b[5] != 0) return "ADD/DEL_VAP p2p != 0";
		return NULL;
	case 101:	/* START_VAP */
	case 103:	/* DOWN_VAP */
		if (ul != 16) return "START/DOWN_VAP boy";
		if (b[4] != 0) return "START/DOWN_VAP p2p != 0";
		return NULL;
	case 0:		/* STATION_ID */
		if (ul != 8) return "STATION_ID boy";
		if (b[6] != 0) return "STATION_ID p2p != 0";
		if (b[0] & 1) return "STATION_ID cok noktali MAC";
		return NULL;
	case 115:	/* VAP_STATE_SYN: hmac_fsm durum degisimi (1 B durum). G56: yalniz 4 STA_FAKE_UP, 5 STA_WAIT_SCAN, 6 STA_SCAN_COMP
			   (QEMU tel kaydinda gorulenler). 1 UP firmware'de STA keepalive'i baslatir [D src-m3a dmac_config.c:2194-2196] -> RED. */
		return (ul == 1 && (b[0] == 4 || b[0] == 5 || b[0] == 6)) ? NULL : "VAP_STATE_SYN boy/deger (yalniz 4/5/6)";
	case 503:	/* COUNTRY_FOR_DFS */
		return ul == 1 ? NULL : "COUNTRY_FOR_DFS boy";
	case 247:	/* COUNTRY: yalnız TR */
		if (ul < 12) return "COUNTRY boy";
		if (b[0] != 'T' || b[1] != 'R') return "COUNTRY TR degil";
		if (ul != 12u * b[4] + 12u && ul != 12u * b[4] + 16u) return "COUNTRY boy/rc_num";
		return NULL;
	case 570:	/* SET_PM_SWITCH: yalnız 0 (uyku yok) */
		for (i = 0; i < ul; i++)
			if (b[i]) return "SET_PM_SWITCH 0 degil";
		return NULL;
	case 314:	/* SET_WPS_P2P_IE: yalnız PROBE_REQ_IE tipi (pasifte etkisiz) */
		if (ul < 8) return "SET_WPS_P2P_IE boy";
		return b[4] == 1 ? NULL : "SET_WPS_P2P_IE tip";
	case 287:	/* SCAN_ABORT */
	case 118:	/* STOP_SCHED_SCAN */
	case 607:	/* SET_CUS_DTS_CALI (K1: tek açılışta custom cali, 4.9 akışı) */
	case 608: case 606: case 604: case 603: case 605: case 600: case 601: case 602: case 523: case 662: case 571:
		return NULL;	/* ini / güç / RF / log / hcc yapılandırması (4.9 INI ile aynı) */
	}
	return "cfg-id beyaz listede degil";
}

static const char *kk_m3b_tx_izinli(unsigned int main_type, unsigned int sub_type, unsigned int ext_len,
				    const void *pay, unsigned int len)
{
	const unsigned char *d = pay, *p;
	unsigned int nest, nsub, pl, i, n;

	if (main_type != 0 || sub_type != 0)
		return "HCC ana/alt tip (0,0) degil";
	if (ext_len != 3)
		return "extend_len 3 degil (veri/mgmt cercevesi)";
	if (!d || len < 3)
		return "kisa";
	nest = d[0]; nsub = d[1]; p = d + 3; pl = len - 3;
	if (nest == KK_NEST_HOST_CRX) {
		if (nsub == KK_HCRX_CREATE_CFG_VAP)
			return pl == 2 ? NULL : "CREATE_CFG_VAP boy";
		if (nsub == KK_HCRX_SYN_CFG) {
			if (pl < 4)
				return "SYN_CFG kisa";
			if (kk_u16(p + 2) + 4 != pl)
				return "SYN_CFG us_len tutarsiz";
			return kk_cfg_izinli(kk_u16(p), p + 4, kk_u16(p + 2));
		}
		return "HOST_CRX alt tip";
	}
	if (nest == KK_NEST_WLAN_CTX) {
		if (nsub == KK_WCTX_SET_RX_FILTER)
			return pl == 4 ? NULL : "SET_RX_FILTER boy";
		if (nsub == KK_WCTX_SCAN_REQ) {
			if (pl != 520) return "SCAN_REQ boy";
			if (p[1] != 0) return "SCAN_REQ PASIF degil (en_scan_type)";
			if (p[3] != 0) return "SCAN_REQ ssid_num != 0";
			if (p[313] != 0) return "SCAN_REQ probe sayisi != 0";
			if (p[502] & 0x10) return "SCAN_REQ P2P_LISTEN (M3b disi)";
			n = p[496];
			if (n == 0 || n > 43) return "SCAN_REQ kanal sayisi";
			for (i = 0; i < n; i++)
				if (!kk_tr_kanal(p[324 + 4 * i], p[324 + 4 * i + 1]))
					return "SCAN_REQ kanal TR listesinde degil";
			return NULL;
		}
		return "WLAN_CTX alt tip (ACTION/MGMT/SCHED_SCAN/kullanici/...)";
	}
	return "frw tip (HOST_DRX veri, WLAN_DTX, diger)";
}

#ifdef CONFIG_KK_HI1102_M3C
/*
 * G57 M3c (G57 çerçevesi; G56 taslağından daraltıldı): M3b listesinin ÜSTÜNE bağlanma türleri. Kaynak TASARIM-M3C.md §1.4
 * (4.9 dosya:satır). Dönüş: NULL = M3c listesinde; *sinif = kayıt adı; *gizli = 1 ise yük onaltılık BASILMAZ.
 * CİHAZDA M3c türlerinin HİÇBİRİ onaltılık basılmaz (SSID / BSSID / anahtar / IP içerebilir); yalnız QEMU'da (M3C_QEMU)
 * gizli olmayan sınıflar basılır (tel düzeni kanıtı). Liste dışı / değer dışı -> RED + DUR (kk_m3b.c).
 * Çerçeve (MGMT/ACTION/HOST_DRX) ext = 3 (frw) + 19 (mac_tx_ctl_cut, packed) + 36 (MAX_MAC_HEAD_LEN) = 58;
 * 802.11 başlığı p[22..45] (FC 22, a1 26, a2 32, a3 38), gövde p[58..] [D hmac_hcc_adapt.c:208-275, hmac_ext_if.h:285-326].
 * Boylar: 4.9 tel düzeni (yapi/yapi-karsilastir-g57.txt; 484 = 44, WLAN_CTX 14 = 128, BA_SYNC = dolgulu).
 */
#define KK_NEST_HOST_DRX	2
#define KK_M3C_EXT_CERCEVE	58
#define KK_M3C_FC		22
#define KK_M3C_A1		26
#define KK_M3C_A2		32
#define KK_M3C_A3		38
#define KK_M3C_GOVDE		58
#define KK_SIFRE_TKIP		0x000FAC02u
#define KK_SIFRE_CCMP		0x000FAC04u
#define KK_M3C_BA_SYNC_BOY	32	/* dmac_ctx_action_event_stru 4.9 (WMMAC) duzeni; port dolgulu, BUILD_BUG_ON hmac_hcc_adapt.c */
#ifdef CONFIG_KK_HI1102_M3C_P2P
#define KK_M3C_P2P_CANCEL_ROC_BOY	112	/* 4.9 mac_p2p_info_stru (arm64 LP64); dmac puc_param'i okumaz, sifir dolgulu */
static inline int kk_p2p_sosyal_kanal(unsigned int ch) { return ch == 1 || ch == 6 || ch == 11; }
#ifdef CONFIG_KK_HI1102_M3C_P2P_E1B
#include "kk_p2p_e1b.h"
#endif
#endif
#ifdef CONFIG_KK_HI1102_M3C_AP
static inline int kk_ap_kanal_izinli(unsigned int band, unsigned int ch)
{
	if (band == 0)
		return ch >= 1 && ch <= 13;
	if (band == 1)
		return ch == 36 || ch == 40 || ch == 44 || ch == 48;
	return 0;
}
#endif
extern int kk_m3c_5g;	/* G75 W3: kk_m3b.c (0/1/2) */

static const char *kk_m3c_cfg(unsigned int id, unsigned int frw_vap, const unsigned char *b, unsigned int ul, const char **sinif, int *gizli)
{
	unsigned int i, sifre;
#ifdef CONFIG_KK_HI1102_M3C_P2P
	int p2p_vap = kk_m3c_p2p_vap_id();
	int p2p_bu = (p2p_vap >= 0 && frw_vap == (unsigned int)p2p_vap);
#endif

	switch (id) {
#ifdef CONFIG_KK_HI1102_M3C_AP
	case 5:		/* SSID: AP kipi */
		*sinif = "ap: cfg 5 SSID"; *gizli = 1;
		if (!READ_ONCE(kk_m3c_ap_ac) || !kk_m3c_ap_aktif())
			return "ap SSID kapali";
		return (ul >= 4 && ul <= 40) ? NULL : "ap SSID boy";
	case 6:		/* BEACON_INTERVAL */
	case 7:		/* DTIM_PERIOD */
	case 80:	/* SHORTGI */
	case 82:	/* CURRENT_CHANEL */
	case 105:	/* MODE */
	case 108:	/* PROT_MODE */
	case 538:	/* SET_MAX_USER */
		*sinif = "ap: cfg param";
		if (!READ_ONCE(kk_m3c_ap_ac) || !kk_m3c_ap_aktif())
			return "ap cfg param kapali";
		if (id == 538 && (ul < 1 || b[0] > KK_M3C_AP_MAX_STA))
			return "ap SET_MAX_USER > 5";
		return NULL;
	case 208:	/* KICK_USER: AP kapanisinda da izinli */
		*sinif = "ap: cfg 208 KICK_USER"; *gizli = 1;
		if (!kk_m3c_ap_aktif())
			return "ap KICK_USER AP aktif degil";
		return ul == 8 ? NULL : "ap KICK_USER boy";
	case 292:	/* CFG80211_SET_CHANNEL: {band, bw, ch, rsv} = 4 B, yalniz DFS disi TR */
		*sinif = "ap: cfg 292 SET_CHANNEL";
		if (!READ_ONCE(kk_m3c_ap_ac) || !kk_m3c_ap_aktif())
			return "ap SET_CHANNEL kapali";
		if (ul != 4)
			return "ap SET_CHANNEL boy 4 degil";
		return kk_ap_kanal_izinli(b[0], b[2]) ? NULL : "ap SET_CHANNEL DFS/TR disi kanal";
	case 295:	/* CFG80211_CONFIG_BEACON */
		*sinif = "ap: cfg 295 CONFIG_BEACON"; *gizli = 1;
		if (!READ_ONCE(kk_m3c_ap_ac) || !kk_m3c_ap_aktif())
			return "ap CONFIG_BEACON kapali";
		return ul >= 16 ? NULL : "ap CONFIG_BEACON kisa";
	case 510:	/* G184-A: WLAN_CFGID_UAPSD_UPDATE {assoc_id[2], flag[1], uapsd_status[12]} = 15 B */
		*sinif = "ap: cfg 510 UAPSD_UPDATE";
		if (!READ_ONCE(kk_m3c_ap_ac) || !kk_m3c_ap_aktif())
			return "ap UAPSD_UPDATE kapali";
		return ul == 15 ? NULL : "ap UAPSD_UPDATE boy 15 degil";
#endif
#ifdef CONFIG_KK_HI1102_M3C_P2P
	case 100:	/* ADD_VAP: STA + P2P_DEV(2) veya G179 AP(2) + p2p 0 */
#ifdef CONFIG_KK_HI1102_M3C_AP
		if (ul == 24 && b[0] == 2 && b[5] == 0) {
			*sinif = "ap: cfg 100 ADD_VAP(AP)";
			if (!READ_ONCE(kk_m3c_ap_ac))
				return "ap ADD_VAP kapali";
			return NULL;
		}
#endif
		*sinif = "p2p: cfg 100 ADD_VAP";
		if (ul != 24) return "p2p ADD_VAP boy 24 degil";
		if (b[0] != 1) return "p2p ADD_VAP STA degil";
		if (b[5] != 2) return "p2p ADD_VAP p2p_mode != 2";
		if (!kk_m3c_p2p_dinle) return "p2p ADD_VAP dinleme kapali";
		if (p2p_vap >= 0) return "p2p ADD_VAP zaten 1 P2P VAP var";
		return NULL;
	case 102:	/* DEL_VAP: P2P_DEV(2), yalniz eklenmis P2P VAP id'si (kapanisa dinleme=0 iken de izin) */
		*sinif = "p2p: cfg 102 DEL_VAP";
		if (ul != 24) return "p2p DEL_VAP boy 24 degil";
		if (b[5] != 2) return "p2p DEL_VAP p2p_mode != 2";
		if (!p2p_bu) return "p2p DEL_VAP eklenmis P2P VAP degil";
		return NULL;
	case 101:	/* START_VAP: P2P_DEV(2), yalniz P2P VAP, dinleme acikken */
		*sinif = "p2p: cfg 101 START_VAP";
		if (ul != 16) return "p2p START_VAP boy 16 degil";
		if (b[4] != 2) return "p2p START_VAP p2p_mode != 2";
		if (!kk_m3c_p2p_dinle) return "p2p START_VAP dinleme kapali";
		if (!p2p_bu) return "p2p START_VAP eklenmis P2P VAP degil";
		return NULL;
	case 103:	/* DOWN_VAP: P2P_DEV(2), yalniz P2P VAP (kapanisa dinleme=0 iken de izin) */
		*sinif = "p2p: cfg 103 DOWN_VAP";
		if (ul != 16) return "p2p DOWN_VAP boy 16 degil";
		if (b[4] != 2) return "p2p DOWN_VAP p2p_mode != 2";
		if (!p2p_bu) return "p2p DOWN_VAP eklenmis P2P VAP degil";
		return NULL;
	case 0:		/* STATION_ID: P2P_DEV(2), yerel yonetimli tekil MAC, yalniz P2P VAP */
		*sinif = "p2p: cfg 0 STATION_ID"; *gizli = 1;
		if (ul != 8) return "p2p STATION_ID boy 8 degil";
		if (b[6] != 2) return "p2p STATION_ID p2p_mode != 2";
		if (!kk_m3c_p2p_dinle) return "p2p STATION_ID dinleme kapali";
		if (!p2p_bu) return "p2p STATION_ID eklenmis P2P VAP degil";
		if ((b[0] & 1) || !(b[0] & 2)) return "p2p STATION_ID yerel yonetimli tekil MAC degil";
		return NULL;
	case 491:	/* CANCEL_REMAIN_ON_CHANNEL: sabit 4.9 mac_p2p_info_stru boyu (112 B), yalniz P2P VAP */
		*sinif = "p2p: cfg 491 CANCEL_ROC";
		if (ul != KK_M3C_P2P_CANCEL_ROC_BOY) return "p2p CANCEL_ROC boy 112 degil";
		if (!p2p_bu) return "p2p CANCEL_ROC eklenmis P2P VAP degil";
		return NULL;
#endif
	case 115:	/* VAP_STATE_SYN: bağlanma durumları + UP (1: keepalive başlar — bağlı STA'da beklenen); 0 VAP silme */
#ifdef CONFIG_KK_HI1102_M3C_P2P
		if (p2p_bu) {
			*sinif = (ul == 1 && b[0] == 14) ? "p2p: cfg 115 VAP_STATE_SYN(LISTEN)" : "p2p: cfg 115 VAP_STATE_SYN";
			if (ul != 1) return "p2p VAP_STATE_SYN boy 1 degil";
			if (b[0] == 14)
				return kk_m3c_p2p_dinle ? NULL : "p2p VAP_STATE_SYN(LISTEN) dinleme kapali";
			if (b[0] == 0 || b[0] == 4 || b[0] == 6)
				return NULL;
			return "p2p VAP_STATE_SYN (UP/diger yasak; yalniz 0/4/6/14)";
		}
		if (ul == 1 && b[0] == 14) {
			*sinif = "p2p: cfg 115 VAP_STATE_SYN(LISTEN)";
			return "VAP_STATE_SYN(14) P2P VAP disinda yasak";
		}
#endif
		*sinif = "cfg 115 VAP_STATE_SYN";
#ifdef CONFIG_KK_HI1102_M3C_AP
		if (ul == 1 && (b[0] == 2 || b[0] == 3) && kk_m3c_ap_aktif())
			return NULL;
#endif
		return (ul == 1 && (b[0] == 0 || b[0] == 1 || (b[0] >= 4 && b[0] <= 11))) ? NULL : "VAP_STATE_SYN (0,1,4-11 disi)";
	case 314:	/* SET_WPS_P2P_IE: 1 PROBE_REQ (pasifte etkisiz), 3 ASSOC_REQ (wpa_s IE'leri: RSN/ext cap) */
		*sinif = "cfg 314 APP_IE"; *gizli = 1;
#ifdef CONFIG_KK_HI1102_M3C_P2P_E1B
		/* G135 E1b (onayli): yalniz P2P-DEV VAP icin OAL_APP_PROBE_RSP_IE (tip 2); temizleme (len=0) her zaman,
		 * yukleme yalniz dinle=1 penceresinde ve yalniz bizim P2P+WSC(MICE)+WFD ("Kara Kutu") IE icerigiyle. */
		if (ul >= 8 && b[4] == 2) {
			unsigned int ie_len = kk_u32(b);

			*sinif = "p2p: cfg 314 APP_IE(PROBE_RSP)";
			if (!p2p_bu)
				return "p2p APP_IE(2) P2P VAP degil";
			if (ie_len > KK_P2P_E1B_APP_IE_MAX || 8u + ie_len > ul)
				return "p2p APP_IE(2) boy tutarsiz";
			if (ie_len == 0)
				return NULL;
			if (!kk_m3c_p2p_dinle || !kk_m3c_p2p_pencere_aktif())
				return "p2p APP_IE(2) dinleme/pencere kapali";
			return kk_p2p_e1b_app_ie_dogrula(b + 8, ie_len);
		}
#endif
		return (ul >= 8 && (b[4] == 1 || b[4] == 3
#ifdef CONFIG_KK_HI1102_M3C_AP
			|| (READ_ONCE(kk_m3c_ap_ac) && kk_m3c_ap_aktif() && (b[4] == 0 || b[4] == 2 || b[4] == 4))
#endif
		)) ? NULL : "SET_WPS_P2P_IE tip (1/3 disi)";
	case 484:	/* CONNECT_REQ: 4.9 düzeni 44 B; WEP yok, MFP yok, WPS yok, 11R dolgusu 0; auth OPEN(0)/AUTOMATIC(8) */
		*sinif = "cfg 484 CONNECT_REQ"; *gizli = 1;
		if (ul != 44) return "CONNECT_REQ boy 44 (4.9 duzeni) degil";
		if (b[1] != 0 && b[1] != 8) return "CONNECT_REQ auth acik sistem degil";
		if (b[2] != 0) return "CONNECT_REQ WEP anahtari";
		if (b[17] != 0) return "CONNECT_REQ MFP";
		if (b[19] != 0) return "CONNECT_REQ WPS";
		for (i = 32; i < 40; i++)
			if (b[i]) return "CONNECT_REQ 11R dolgusu 0 degil";
		return NULL;
	case 120:	/* ADD_KEY: mac_addkey_param_stru 68 B {idx, ikili, mac[6], key[32], seq[16], key_len, seq_len, cipher} */
		*sinif = "cfg 120 ADD_KEY"; *gizli = 1;
		if (ul != 68) return "ADD_KEY boy";
		if (b[0] > 3 || b[1] > 1) return "ADD_KEY indeks/ikili";
		sifre = kk_u32(b + 64);
		if (sifre == KK_SIFRE_CCMP && kk_u32(b + 56) == 16) ;
		else if (sifre == KK_SIFRE_TKIP && !b[1] && kk_u32(b + 56) == 32) ;
		else return "ADD_KEY sifre (ikili CCMP / grup CCMP-TKIP) disi";
		if (b[1] && !kk_m3c_bssid_mi(b + 2)) {
#ifdef CONFIG_KK_HI1102_M3C_AP
			if (READ_ONCE(kk_m3c_ap_ac) && kk_m3c_ap_aktif() &&
			    sifre == KK_SIFRE_CCMP && !(b[2] & 1))
				return NULL;
#endif
			return "ADD_KEY ikili adres onayli BSSID degil";
		}
		return NULL;
	case 121:	/* DEFAULT_KEY */
		*sinif = "cfg 121 DEFAULT_KEY";
		return (ul == 4 && b[0] <= 3) ? NULL : "DEFAULT_KEY boy/indeks";
	case 123:	/* REMOVE_KEY: {idx, ikili, mac[6]} */
		*sinif = "cfg 123 REMOVE_KEY"; *gizli = 1;
		return (ul == 8 && b[0] <= 3) ? NULL : "REMOVE_KEY boy/indeks";
	case 2004:	/* INIT_SECURTIY_PORT {mac[6], rsv[2]} — AP adresi içerir */
		*sinif = "cfg 2004 INIT_SECURITY_PORT"; *gizli = 1;
		if (ul != 8) return "INIT_SECURITY_PORT boy";
#ifdef CONFIG_KK_HI1102_M3C_AP
		if (READ_ONCE(kk_m3c_ap_ac) && kk_m3c_ap_aktif() && !(b[0] & 1))
			return NULL;
#endif
		return kk_m3c_bssid_mi(b) ? NULL : "INIT_SECURITY_PORT adres onayli BSSID degil";
	case 483:	/* G83 QUERY_STATION_STATS: dmac_query_request_event {query_event, sta_addr[6]} = 7 B; salt okuma sorgusu
			   (dmac yalniz sayac + TX hiz okur, yanit DMAC_TO_HMAC_SYN_CFG 483). Yalniz STATION_INFO (1) + onayli BSSID veya AP istemcisi. */
		*sinif = "cfg 483 QUERY_STATION_STATS"; *gizli = 1;
		if (ul != 7) return "QUERY_STATION_STATS boy 7 degil";
		if (b[0] != 1) return "QUERY_STATION_STATS olay STATION_INFO (1) degil";
#ifdef CONFIG_KK_HI1102_M3C_AP
		if (READ_ONCE(kk_m3c_ap_ac) && kk_m3c_ap_aktif() && !(b[1] & 1))
			return NULL;
#endif
		return kk_m3c_bssid_mi(b + 1) ? NULL : "QUERY_STATION_STATS adres onayli BSSID degil";
	case 352: *sinif = "cfg 352 SET_PROTECTION"; return ul == 28 ? NULL : "SET_PROTECTION boy";
	case 119: *sinif = "cfg 119 STA_VAP_INFO_SYN"; return ul == 4 ? NULL : "STA_VAP_INFO_SYN boy";
	case 524: *sinif = "cfg 524 NSS"; return ul == 4 ? NULL : "NSS boy";
	case 2001: *sinif = "cfg 2001 USR_INFO_SYN"; return ul == 12 ? NULL : "USR_INFO_SYN boy";
	case 2002: *sinif = "cfg 2002 USER_ASOC_STATE_SYN"; return ul == 4 ? NULL : "USER_ASOC_STATE_SYN boy";
	case 2005: *sinif = "cfg 2005 USER_RATE_SYN"; return ul == 104 ? NULL : "USER_RATE_SYN boy";
#ifdef CONFIG_KK_HI1102_M3C_AP
	case 2006:	/* G185/G186: WLAN_CFGID_UPDATE_OPMODE (mac_user_opmode_stru = 8 B, AP VHT istemci ASSOC/opmode) */
		*sinif = "ap: cfg 2006 UPDATE_OPMODE";
		if (!READ_ONCE(kk_m3c_ap_ac) || !kk_m3c_ap_aktif())
			return "ap UPDATE_OPMODE kapali";
		return ul == 8 ? NULL : "ap UPDATE_OPMODE boy 8 degil";
#endif
	case 2007: *sinif = "cfg 2007 USER_CAP_SYN"; return ul == 8 ? NULL : "USER_CAP_SYN boy";
	case 2008:	/* SUSPEND_ACTION_SYN: yalnız uyanık (in_suspend 0) */
		*sinif = "cfg 2008 SUSPEND_ACTION_SYN";
		return (ul == 2 && b[0] == 0) ? NULL : "SUSPEND_ACTION_SYN boy / in_suspend != 0";
	case 494:	/* SET_PS_MODE: yalnız NO_POWERSAVE (0) */
		*sinif = "cfg 494 SET_PS_MODE";
		return (ul == 1 && b[0] == 0) ? NULL : "SET_PS_MODE != NO_POWERSAVE";
	case 232:	/* SET_STA_PM_ON: {ctrl_type, enable}; yalnız enable 0 */
		*sinif = "cfg 232 SET_STA_PM_ON";
		return (ul == 2 && b[1] == 0) ? NULL : "SET_STA_PM_ON enable != 0";
	}
	*sinif = "cfg (M3c listesinde yok)";
	return "cfg-id M3c listesinde degil";
}

/* 802.11 adresleri: a1 = onaylı BSSID (tek noktalı), a2 = kendi MAC, (yönetimde) a3 = BSSID */
static const char *kk_m3c_adres(const unsigned char *d, int a3_bssid)
{
	switch (kk_m3c_adres_denetle(d + KK_M3C_A1, d + KK_M3C_A2, a3_bssid ? d + KK_M3C_A3 : NULL)) {
	case 0: return NULL;
	case -1: return "addr1 onayli BSSID degil";
	case -2: return "addr2 kendi MAC degil";
	case -3: return "addr3 onayli BSSID degil";
	}
	return "onayli BSSID / kendi MAC yok";
}

static const char *kk_m3c_tx_izinli(unsigned int ext_len, const void *pay, unsigned int len, const char **sinif, int *gizli)
{
	const unsigned char *d = pay, *p, *g;
	unsigned int nest, nsub, pl, fc, gl;
	const char *n;
	int s;

	*sinif = "?";
	*gizli = 0;
	if (!d || len < 3)
		return "kisa";
	nest = d[0]; nsub = d[1]; p = d + 3; pl = len - 3;
	if (ext_len == 3 && nest == KK_NEST_HOST_CRX && nsub == KK_HCRX_SYN_CFG && pl >= 4 && kk_u16(p + 2) + 4 == pl)
		return kk_m3c_cfg(kk_u16(p), d[2] >> 4, p + 4, kk_u16(p + 2), sinif, gizli);
	if (ext_len == 3 && nest == KK_NEST_WLAN_CTX) {
		*gizli = 1;
		switch (nsub) {
#ifdef CONFIG_KK_HI1102_M3C_P2P
		case 6: {	/* SCAN_REQ (P2P_LISTEN = 0x10): tek sosyal 2,4 GHz kanal (1/6/11), pasif, <= 500 ms, P2P VAP */
			int p2p_vap = kk_m3c_p2p_vap_id();
			unsigned int st;

			*sinif = "p2p: WCTX 6 SCAN_REQ(P2P_LISTEN)"; *gizli = 0;
			if (pl != 520) return "p2p SCAN_REQ boy 520 degil";
			if (!kk_m3c_p2p_dinle) return "p2p SCAN_REQ dinleme kapali";
			if (p2p_vap < 0 || (d[2] >> 4) != (unsigned int)p2p_vap || p[503] != (unsigned int)p2p_vap)
				return "p2p SCAN_REQ P2P VAP degil";
			if (p[502] != 0x10) return "p2p SCAN_REQ scan_func != 0x10";
			if (p[1] != 0) return "p2p SCAN_REQ PASIF degil";
			if (p[3] != 0) return "p2p SCAN_REQ ssid_num != 0";
			if (p[313] != 0) return "p2p SCAN_REQ probe sayisi != 0";
#ifdef CONFIG_KK_HI1102_M3C_P2P_E1B
			if (!kk_m3c_p2p_pencere_aktif()) return "p2p SCAN_REQ 600 sn pencere doldu";
			if (p[321] & 1) {
				if (!kk_p2p_sosyal_kanal(p[10]) || p[10] != p[324])
					return "p2p SCAN_REQ listen_channel kanal ile uyusmuyor";
			}
#else
			if (p[321] & 1) return "p2p SCAN_REQ bit_is_p2p0_scan != 0";
#endif
			if (p[496] != 1) return "p2p SCAN_REQ kanal sayisi != 1";
			if (p[325] != 0) return "p2p SCAN_REQ band != 0 (2,4 GHz)";
			if (!kk_p2p_sosyal_kanal(p[324])) return "p2p SCAN_REQ kanal 1/6/11 disi";
			st = kk_u16(p + 498);
			if (st == 0 || st > 500) return "p2p SCAN_REQ sure 1..500 ms disi";
			return NULL;
		}
#endif
		case 1: *sinif = "WLAN_CTX 1 ADD_USER"; return pl == 80 ? NULL : "ADD_USER boy";
		case 2: *sinif = "WLAN_CTX 2 NOTIFY_ALG_ADD_USER"; return pl == 80 ? NULL : "NOTIFY_ALG_ADD_USER boy";
		case 3: *sinif = "WLAN_CTX 3 DEL_USER"; return pl == 80 ? NULL : "DEL_USER boy";
		case 4: *sinif = "WLAN_CTX 4 BA_SYNC"; return pl == KK_M3C_BA_SYNC_BOY ? NULL : "BA_SYNC boy (4.9 duzeni)";
#ifdef CONFIG_KK_HI1102_M3C_AP
		case 9:		/* G185/G186: DMAC_WLAN_CTX_EVENT_SUB_TYPE_RESET_PSM (u16 user_id = 2 B, AP AUTH/ASSOC) */
			*sinif = "ap: WLAN_CTX 9 RESET_PSM"; *gizli = 0;
			if (!kk_m3c_ap_aktif())
				return "ap RESET_PSM AP aktif degil";
			return pl == 2 ? NULL : "ap RESET_PSM boy 2 degil";
		case 17:	/* G185/G186: DMAC_WALN_CTX_EVENT_SUB_TYPR_SELECT_CHAN (dmac_set_chan_stru = 32 B, hmac_chan_sync AP ASSOC) */
			*sinif = "ap: WLAN_CTX 17 SELECT_CHAN"; *gizli = 0;
			if (!READ_ONCE(kk_m3c_ap_ac) || !kk_m3c_ap_aktif())
				return "ap SELECT_CHAN kapali";
			if (pl != 32)
				return "ap SELECT_CHAN boy 32 degil";
			return kk_ap_kanal_izinli(p[1], p[0]) ? NULL : "ap SELECT_CHAN DFS/TR disi kanal";
		case 22:	/* G185/G186: DMAC_WLAN_CTX_EVENT_SUB_TYPE_PSM_OPMODE_NOTIFY (u16 user_id = 2 B, AP VHT opmode) */
			*sinif = "ap: WLAN_CTX 22 PSM_OPMODE_NOTIFY"; *gizli = 0;
			if (!READ_ONCE(kk_m3c_ap_ac) || !kk_m3c_ap_aktif())
				return "ap PSM_OPMODE_NOTIFY kapali";
			return pl == 2 ? NULL : "ap PSM_OPMODE_NOTIFY boy 2 degil";
#endif
		case 10:	/* JOIN_SET_REG {bssid[6] @0, beacon_period, kanal {num @8, band @9, ..}, .., ssid[33] @20} */
			*sinif = "WLAN_CTX 10 JOIN_SET_REG";
			if (pl != 56) return "JOIN_SET_REG boy";
			if (!kk_m3c_bssid_mi(p)) return "JOIN_SET_REG BSSID onayli degil";
			if (p[9] == 0)
				return kk_tr_kanal(p[8], 0) ? NULL : "JOIN_SET_REG kanal 2,4 GHz TR degil";
			/* G75 W3: band 1 (5 GHz) yalniz kk_m3c_5g >= 1; DFS kanallari (52-64, 100-140) yalniz >= 2 (cfg80211 kapisiyla ayni).
			 * mac_channel_stru {num, band, bandwidth, idx}: DFS bayragi tasimaz (4.9 ile ayni yapi, boy 56 degismez). */
			if (p[9] != 1 || kk_m3c_5g < 1 || !kk_tr_kanal(p[8], 1)) return "JOIN_SET_REG kanal 5 GHz TR degil / 5 GHz kapali";
			if (kk_m3c_5g < 2 && ((p[8] >= 52 && p[8] <= 64) || (p[8] >= 100 && p[8] <= 140))) return "JOIN_SET_REG DFS kanali (kk_m3c_5g < 2)";
			return NULL;
		case 26:	/* G75 (onayli, 4.9 davranisi): DSCR_OPT {durum (0/1)}; hmac_pkt_mem_opt_stat_reset,
				 * tx uyarlayici hmac_hcc_tx_convert_event_to_netbuf_uint8 -> yuk 1 B (HCC toplam 4 B) */
			*sinif = "WLAN_CTX 26 DSCR_OPT"; *gizli = 0;
			if (pl != 1) return "DSCR_OPT boy 1 degil";
			return p[0] <= 1 ? NULL : "DSCR_OPT durum 0/1 degil";
		case 11: *sinif = "WLAN_CTX 11 JOIN_DTIM_TSF_REG"; *gizli = 0; return pl == 16 ? NULL : "JOIN_DTIM_TSF_REG boy";
		case 12: *sinif = "WLAN_CTX 12 CONN_RESULT"; *gizli = 0; return pl == 4 ? NULL : "CONN_RESULT boy";
		case 13: *sinif = "WLAN_CTX 13 ASOC_WRITE_REG"; *gizli = 0; return pl == 4 ? NULL : "ASOC_WRITE_REG boy";
		case 14: *sinif = "WLAN_CTX 14 STA_SET_EDCA_REG"; *gizli = 0;
			if (pl != 128) return "STA_SET_EDCA_REG boy 128 (4.9 duzeni) degil";
			for (gl = 116; gl < 128; gl++)
				if (p[gl]) return "STA_SET_EDCA_REG WMMAC dolgusu 0 degil";
			return NULL;
		}
		*gizli = 0;
		*sinif = "WLAN_CTX (M3c listesinde yok)";
		return "WLAN_CTX alt tip M3c listesinde degil";
	}
	if (ext_len == KK_M3C_EXT_CERCEVE && len >= KK_M3C_GOVDE) {
		fc = d[KK_M3C_FC];
		g = d + KK_M3C_GOVDE; gl = len - KK_M3C_GOVDE;
		*gizli = 1;	/* çerçevelerin hiçbiri basılmaz (adres / SSID / veri) */
		if (nest == KK_NEST_WLAN_CTX && nsub == 8) {	/* MGMT */
			*sinif = "MGMT";
			if (d[KK_M3C_FC + 1] & 0x03) return "MGMT ToDS/FromDS";
			switch (fc) {
#ifdef CONFIG_KK_HI1102_M3C_AP
			case 0x10: /* ASSOC_RSP */
			case 0x30: /* REASSOC_RSP */
				if (kk_m3c_ap_aktif() && READ_ONCE(kk_m3c_ap_ac)) {
					*sinif = "ap: MGMT RSP";
					if (!kk_m3c_kendi_mac_mi(d + KK_M3C_A2) || !kk_m3c_kendi_mac_mi(d + KK_M3C_A3))
						return "ap MGMT SA/BSSID kendi MAC degil";
					kk_m3c_say(KK_M3C_S_AP_MGMT);
					return NULL;
				}
				return "MGMT ASSOC/REASSOC_RSP AP kapali";
#ifndef CONFIG_KK_HI1102_M3C_P2P_E1B
			case 0x50: /* PROBE_RSP (AP SME) */
				if (kk_m3c_ap_aktif() && READ_ONCE(kk_m3c_ap_ac)) {
					*sinif = "ap: MGMT PROBE_RSP";
					if (!kk_m3c_kendi_mac_mi(d + KK_M3C_A2) || !kk_m3c_kendi_mac_mi(d + KK_M3C_A3))
						return "ap PROBE_RSP SA/BSSID kendi MAC degil";
					kk_m3c_say(KK_M3C_S_AP_MGMT);
					return NULL;
				}
				return "MGMT PROBE_RSP AP kapali";
#endif
#endif
			case 0xb0:
				*sinif = "MGMT AUTH";
				if (gl < 6) return "AUTH kisa";
				if (kk_u16(g) != 0) return "AUTH algoritma acik sistem degil";
#ifdef CONFIG_KK_HI1102_M3C_AP
				if (kk_m3c_ap_aktif() && READ_ONCE(kk_m3c_ap_ac) && kk_u16(g + 2) == 2) {
					*sinif = "ap: MGMT AUTH_RSP";
					if (!kk_m3c_kendi_mac_mi(d + KK_M3C_A2) || !kk_m3c_kendi_mac_mi(d + KK_M3C_A3))
						return "ap AUTH_RSP SA/BSSID kendi MAC degil";
					kk_m3c_say(KK_M3C_S_AP_MGMT);
					return NULL;
				}
#endif
				if (kk_u16(g + 2) != 1) return "AUTH sira 1 degil";
				break;
			case 0x00: *sinif = "MGMT ASSOC_REQ"; break;	/* gövdede SSID IE */
			case 0x20: *sinif = "MGMT REASSOC_REQ"; break;
			case 0xc0: *sinif = "MGMT DEAUTH"; break;
			case 0xa0: *sinif = "MGMT DISASSOC"; break;
#ifdef CONFIG_KK_HI1102_M3C_P2P_E1B
			/* G135 E1b (onayli): yalniz dinle=1 penceresinde, P2P VAP, aktif ROC ch 1/6/11, gorulen P2P ProbeReq
			 * esine, bizim P2P+WSC(MICE)+WFD ("Kara Kutu") IE icerigiyle, saniyede <= 10 Probe Response TX. */
			case 0x50: {
#ifdef CONFIG_KK_HI1102_M3C_AP
				if (kk_m3c_ap_aktif() && READ_ONCE(kk_m3c_ap_ac)) {
					*sinif = "ap: MGMT PROBE_RSP";
					if (!kk_m3c_kendi_mac_mi(d + KK_M3C_A2) || !kk_m3c_kendi_mac_mi(d + KK_M3C_A3))
						return "ap PROBE_RSP SA/BSSID kendi MAC degil";
					kk_m3c_say(KK_M3C_S_AP_MGMT);
					return NULL;
				}
#endif
				int p2p_v = kk_m3c_p2p_vap_id();
				int rch = kk_m3c_p2p_roc_kanal();
				const char *er;

				*sinif = "p2p: MGMT PROBE_RSP";
				if (!kk_m3c_p2p_dinle || !kk_m3c_p2p_pencere_aktif())
					return "p2p PROBE_RSP dinleme/pencere kapali";
				if (p2p_v < 0 || (d[2] >> 4) != (unsigned int)p2p_v)
					return "p2p PROBE_RSP P2P VAP degil";
				if (!kk_p2p_sosyal_kanal((unsigned int)rch))
					return "p2p PROBE_RSP aktif ROC 1/6/11 yok";
				if (len > KK_M3C_GOVDE + KK_P2P_E1B_PRBRSP_MAX)
					return "p2p PROBE_RSP boy asimi";
				if (d[KK_M3C_A1] & 1)
					return "p2p PROBE_RSP DA tekil degil";
				if (!kk_m3c_p2p_hedef_izinli(d + KK_M3C_A1))
					return "p2p PROBE_RSP hedef P2P ProbeReq gorulmedi";
				if (!kk_m3c_p2p_mac_mi(d + KK_M3C_A2) || !kk_m3c_p2p_mac_mi(d + KK_M3C_A3))
					return "p2p PROBE_RSP SA/BSSID P2P MAC degil";
				er = kk_p2p_e1b_prbrsp_dogrula(g, gl, rch);
				if (er)
					return er;
				if (!kk_m3c_p2p_hcc_hiz_izinli())
					return "p2p PROBE_RSP hiz siniri (>10/sn)";
				return NULL;
			}
#endif
			default: return "MGMT alt tip (probe/beacon/action/...) M3c listesinde degil";
			}
			/* G77: G76'nin roam tek ayrilma cercevesi izni kaldirildi (bagliyken connect artik -EALREADY; ayrilma
			 * cercevesi disconnect yolunda onayli BSSID'ye gider). Eski BSSID'ye yonetim cercevesi -> RED -> DUR. */
#ifdef CONFIG_KK_HI1102_M3C_AP
			if (kk_m3c_ap_aktif() && (fc == 0xc0 || fc == 0xa0) &&
			    kk_m3c_kendi_mac_mi(d + KK_M3C_A2) && kk_m3c_kendi_mac_mi(d + KK_M3C_A3)) {
				*sinif = "ap: MGMT DEAUTH/DISASSOC";
				kk_m3c_say(KK_M3C_S_AP_MGMT);
				return NULL;
			}
#endif
			return kk_m3c_adres(d, 1);
		}
		if (nest == KK_NEST_WLAN_CTX && nsub == 0) {	/* ACTION: yalnız BlockAck (3) */
			*sinif = "ACTION BA";
			if (fc != 0xd0 || (d[KK_M3C_FC + 1] & 0x03)) return "ACTION FC";
#ifdef CONFIG_KK_HI1102_M3C_P2P_E2
			/* ERTELENDI (derlemede kapali): WFA P2P Public Action (kat 4, eylem 9, OUI 50:6F:9A) */
			if (gl >= 6 && g[0] == 4 && g[1] == 9 && g[2] == 0x50 && g[3] == 0x6f && g[4] == 0x9a &&
			    kk_m3c_p2p_dinle && kk_m3c_p2p_vap_id() >= 0 && (d[2] >> 4) == (unsigned int)kk_m3c_p2p_vap_id()) {
				*sinif = "p2p: ACTION PUBLIC";
				return NULL;
			}
#endif
			if (gl < 1 || g[0] != 3) return "ACTION kategori BA (3) degil";
#ifdef CONFIG_KK_HI1102_M3C_AP
			if (kk_m3c_ap_aktif() && READ_ONCE(kk_m3c_ap_ac) &&
			    kk_m3c_kendi_mac_mi(d + KK_M3C_A2) && kk_m3c_kendi_mac_mi(d + KK_M3C_A3))
				return NULL;
#endif
			return kk_m3c_adres(d, 1);
		}
		if (nest == KK_NEST_HOST_DRX && nsub == 0) {	/* veri: STA -> AP (ToDS) veya G179 AP -> STA (FromDS) */
			*sinif = "HOST_DRX veri";
			if (fc != 0x08 && fc != 0x88) return "HOST_DRX Data/QoS Data degil";
			if (d[KK_M3C_FC + 1] & 0x40) return "HOST_DRX Protected biti (host sifrelemez)";
#ifdef CONFIG_KK_HI1102_M3C_AP
			if ((d[KK_M3C_FC + 1] & 3) == 2 && kk_m3c_ap_aktif() && READ_ONCE(kk_m3c_ap_ac)) {
				if (!kk_m3c_kendi_mac_mi(d + KK_M3C_A2))
					return "ap HOST_DRX addr2 kendi MAC degil";
				/* G185/G186: AP W2W istemciden-istemciye / broadcast yankisini (A3 != kendi MAC) DUR olmadan dusur */
				if (!kk_m3c_kendi_mac_mi(d + KK_M3C_A3)) {
					*sinif = "ap: HOST_DRX w2w dusur";
					return kk_m3c_dusur_neden;
				}
				if (gl < 8 || g[0] != 0xaa || g[1] != 0xaa || g[2] != 0x03 || g[3] || g[4] || g[5])
					return "ap HOST_DRX LLC/SNAP degil";
				n = kk_m3c_l3_izinli_dst((g[6] << 8) | g[7], g + 8, gl - 8, d + KK_M3C_A3, d + KK_M3C_A1, &s);
				if (n) return n;
				*sinif = "ap: HOST_DRX veri";
				kk_m3c_say(KK_M3C_S_AP_VERI);
				return NULL;
			}
#endif
			if ((d[KK_M3C_FC + 1] & 3) != 1) return "HOST_DRX ToDS/FromDS != 1/0";
			n = kk_m3c_adres(d, 0);
			/* G77: birakilan / degistirilen onayli BSSID'ye pencere ici veri (a1 = eski, a2 = kendi) -> DUSUR (DUR degil) */
			if (n && kk_m3c_bayat_veri(d + KK_M3C_A1, d + KK_M3C_A2)) {
				*sinif = "HOST_DRX bayat (eski BSSID)";
				return kk_m3c_dusur_neden;
			}
			if (n) return n;
			if (gl < 8 || g[0] != 0xaa || g[1] != 0xaa || g[2] != 0x03 || g[3] || g[4] || g[5])
				return "HOST_DRX LLC/SNAP degil (A-MSDU / ham)";
#ifdef CONFIG_KK_HI1102_M3C_MICE_MDNS
			n = kk_m3c_l3_izinli_dst((g[6] << 8) | g[7], g + 8, gl - 8, NULL, d + KK_M3C_A3, &s);
#else
			n = kk_m3c_l3_izinli((g[6] << 8) | g[7], g + 8, gl - 8, NULL, &s);
#endif
			if (n) return n;
			switch (s) {
			case KK_M3C_S_EAPOL: *sinif = "HOST_DRX EAPOL"; break;
			case KK_M3C_S_ARP: *sinif = "HOST_DRX ARP"; break;
			case KK_M3C_S_DHCP: *sinif = "HOST_DRX DHCP"; break;
			case KK_M3C_S_ICMP: *sinif = "HOST_DRX ICMP"; break;
			case KK_M3C_S_TCP: *sinif = "HOST_DRX TCP"; break;
			case KK_M3C_S_UDP: *sinif = "HOST_DRX UDP"; break;
#ifdef CONFIG_KK_HI1102_M3C_MICE_MDNS
			case KK_M3C_S_MDNS_TX: *sinif = "HOST_DRX mDNS"; break;
#endif
			}
			return NULL;
		}
	}
	*gizli = 0;
	*sinif = "(M3c listesinde yok)";
	return "frw tip/alt tip M3c listesinde degil";
}
#endif /* CONFIG_KK_HI1102_M3C */
#endif
