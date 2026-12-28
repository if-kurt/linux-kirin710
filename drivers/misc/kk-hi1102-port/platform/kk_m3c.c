// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G57 M3c: ana hatta Hi1102 ile TEK AP'ye bağlanma (açık / WPA2-PSK), G57 çerçevesi.
 * Bu dosya port başlığı kullanmaz (yalnız çekirdek API'si): kapıların ortak durumu + veri (L3) süzgeci + sayaçlar.
 *
 *  - kendi MAC (wlan0 = MIB StationID; wal_set_mac_addr / wal_set_random_mac_to_mib) ve onaylı BSSID (connect kapısı)
 *    HCC kapısının adres denetimi içindir; HİÇBİR satırda basılmaz (BSSID dosyaya düşmez).
 *  - Veri süzgeci (ndo_start_xmit önü + HCC kapısında yeniden): yalnız EAPOL (888E), ARP (gönderen MAC = kendi),
 *    IPv4 UDP 68 -> 67 (DHCP istemcisi) ve ICMP echo isteği (hedef wlan0 alt ağında). Başka her çerçeve DÜŞER
 *    (tele inmez, sayılır; yük basılmaz). HCC kapısında liste dışı = RED + DUR (son savunma hattı).
 *  - IPv6 çekirdekte yok (CONFIG_IPV6 kapalı); çok noktalı IP / IGMP yok.
 *  - G60-2: kk_m3c_l3_genis=1 (Kconfig L3_GENIS açıkken) IPv4 unicast TCP/UDP/ICMP her hedefe geçer; RED'ler türüne göre sayılır
 *    (m3c_durum red_*; toplamı veri_red).
 */
#include <linux/kernel.h>
#include <linux/atomic.h>
#include <linux/string.h>
#include <linux/skbuff.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/if_ether.h>
#include <linux/ip.h>
#include <linux/udp.h>
#include <linux/icmp.h>
#include <net/ip.h>
#include <linux/inetdevice.h>
#include <linux/rcupdate.h>
#include <linux/spinlock.h>
#include <linux/moduleparam.h>
#include <linux/tcp.h>
#include <linux/jiffies.h>
#include "kk_m3b_kapi.h"
#include "kk_m3b_log.h"
#include "kk_m3c_gecis.h"
#ifdef CONFIG_KK_HI1102_M3C_MICE_MDNS
#include "kk_mice_mdns.h"
#endif

static u8 kk_kendi[ETH_ALEN];
static bool kk_kendi_var;
static struct net_device *kk_dev;
static DEFINE_SPINLOCK(kk_m3c_kilit);
/* G77: onayli BSSID + gecis durumu + bayat penceresi (kk_m3c_gecis.h; kk_m3c_kilit altinda) */
static struct kk_gecis kk_g;
#define kk_bssid	kk_g.onay
#define kk_bssid_var	kk_g.onay_var
static struct kk_log_s kk_log_bayat;	/* bayat veri DUSURULDU kaydi: ilk 10, sonra dakikada 1 */
const char kk_m3c_dusur_neden[] = "bayat veri cercevesi (eski BSSID, pencere ici): DUSURULDU";

atomic_t kk_m3c_sayac[KK_M3C_S_SAYI];
static struct kk_log_s kk_log_veri[KK_LOG_SLOT];	/* G61-4: veri DUSURULDU log hiz siniri (red turu basina) */
static const char *const kk_m3c_sayac_ad[KK_M3C_S_SAYI] = {
	[KK_M3C_S_VERI_IZIN] = "veri_izin", [KK_M3C_S_VERI_RED] = "veri_red", [KK_M3C_S_EAPOL] = "eapol",
	[KK_M3C_S_DHCP] = "dhcp", [KK_M3C_S_ARP] = "arp", [KK_M3C_S_ICMP] = "icmp",
	[KK_M3C_S_AUTH] = "auth", [KK_M3C_S_ASSOC] = "assoc", [KK_M3C_S_DEAUTH] = "deauth", [KK_M3C_S_DISASSOC] = "disassoc",
	[KK_M3C_S_BA] = "ba", [KK_M3C_S_ANAHTAR] = "anahtar_ekle", [KK_M3C_S_ANAHTAR_SIL] = "anahtar_sil",
	[KK_M3C_S_VARSAYILAN] = "varsayilan_anahtar", [KK_M3C_S_ANAHTAR_RED] = "anahtar_red",
	[KK_M3C_S_PS_KURULMADI] = "ps_zamanlayici_kurulmadi", [KK_M3C_S_HATA_AYIKLAMA] = "hata_ayiklama_gonderilmedi",
	[KK_M3C_S_MAC_MASKE] = "oam_mac_maskeli",
	[KK_M3C_S_TCP] = "tcp", [KK_M3C_S_UDP] = "udp",
	[KK_M3C_S_RED_DUR] = "red_dur", [KK_M3C_S_RED_KISA] = "red_kisa", [KK_M3C_S_RED_MAC] = "red_mac",
	[KK_M3C_S_RED_ETHERTYPE] = "red_ethertype", [KK_M3C_S_RED_IPV6] = "red_ipv6", [KK_M3C_S_RED_BASLIK] = "red_baslik",
	[KK_M3C_S_RED_PARCA] = "red_parca", [KK_M3C_S_RED_PROTOKOL] = "red_protokol", [KK_M3C_S_RED_UDP] = "red_udp",
	[KK_M3C_S_RED_ICMP] = "red_icmp", [KK_M3C_S_RED_HEDEF] = "red_hedef", [KK_M3C_S_RED_KAYNAK] = "red_kaynak",
	[KK_M3C_S_CONNECT_BAGLIYKEN] = "connect_bagliyken", [KK_M3C_S_BAYAT_VERI] = "bayat_veri",
	[KK_M3C_S_CONNECT_YUTULDU] = "connect_yutuldu",
	[KK_M3C_S_STA_SORGU] = "sta_sorgu", [KK_M3C_S_STA_YANIT] = "sta_yanit", [KK_M3C_S_STA_ONBELLEK] = "sta_onbellek",
	[KK_M3C_S_STA_ZAMAN] = "sta_zaman_asimi", [KK_M3C_S_STA_KISA] = "sta_kisa", [KK_M3C_S_STA_RED] = "sta_red",
	[KK_M3C_S_STA_HATA] = "sta_hata", [KK_M3C_S_MGMT_DUSEN] = "mgmt_dusen",
#ifdef CONFIG_KK_HI1102_M3C_P2P
	[KK_M3C_S_P2P_EKLE] = "p2pdev_ekle", [KK_M3C_S_P2P_SIL] = "p2pdev_sil",
	[KK_M3C_S_P2P_TX_RED] = "p2pdev_tx_red", [KK_M3C_S_P2P_KAYIT] = "p2pdev_kayit",
	[KK_M3C_S_P2P_VAP_AC] = "p2p_vap_ac", [KK_M3C_S_P2P_VAP_KAPA] = "p2p_vap_kapa",
	[KK_M3C_S_P2P_ROC_IZIN] = "roc_izin", [KK_M3C_S_P2P_ROC_RED] = "roc_red",
	[KK_M3C_S_P2P_ROC_BITTI] = "roc_bitti",
#ifdef CONFIG_KK_HI1102_M3C_P2P_E1B
	[KK_M3C_S_P2P_APP_IE] = "p2p_app_ie", [KK_M3C_S_P2P_PRBREQ_RX] = "p2p_prbreq_rx",
	[KK_M3C_S_P2P_PRBRSP_TX] = "p2p_prbrsp_tx", [KK_M3C_S_P2P_PRBRSP_RED] = "p2p_prbrsp_red",
#ifdef CONFIG_KK_HI1102_M3C_MICE_MDNS
	[KK_M3C_S_MDNS_TX] = "mdns_tx", [KK_M3C_S_MDNS_RED] = "mdns_red",
#endif
#endif
#endif
#ifdef CONFIG_KK_HI1102_M3C_AP
	[KK_M3C_S_AP_AC] = "ap_ac", [KK_M3C_S_AP_KAPA] = "ap_kapa",
	[KK_M3C_S_AP_RED] = "ap_red", [KK_M3C_S_AP_MGMT] = "ap_mgmt", [KK_M3C_S_AP_VERI] = "ap_veri",
#endif
};

void kk_m3c_say(int i)
{
	if (i >= 0 && i < KK_M3C_S_SAYI)
		atomic_inc(&kk_m3c_sayac[i]);
}

int kk_m3c_sayac_yaz(char *b, int boy)
{
	int i, n = 0;

	for (i = 0; i < KK_M3C_S_SAYI && n < boy; i++)
		n += scnprintf(b + n, boy - n, "%s%s=%d", i ? " " : "", kk_m3c_sayac_ad[i], atomic_read(&kk_m3c_sayac[i]));
	return n;
}

void kk_m3c_kendi_mac(struct net_device *dev, const unsigned char *mac)
{
	unsigned long f;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	memcpy(kk_kendi, mac, ETH_ALEN);
	kk_kendi_var = is_valid_ether_addr(mac);
	if (dev)
		kk_dev = dev;
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
}

static unsigned long kk_ms(void)
{
	return (unsigned long)jiffies64_to_msecs(get_jiffies_64());
}

/* G77 gecis kapisi (kk_m3c_gecis.h). BSSID hicbir satirda basilmaz. */
int kk_m3c_baglan_karar(const unsigned char *bssid, int cfg_bagli)
{
	unsigned long f;
	int r, onceki, bayat;

	if (!is_valid_ether_addr(bssid))
		return -EINVAL;
	spin_lock_irqsave(&kk_m3c_kilit, f);
	onceki = kk_g.onay_var;
	bayat = kk_g.bayat.var;
	r = kk_gecis_connect(&kk_g, bssid, cfg_bagli, kk_ms());
	bayat = !bayat && kk_g.bayat.var;	/* bu cagri eski onayi bayat penceresine gecirdi mi (degistirilen) */
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
	if (r == KK_GECIS_BAGLIYKEN) {
		kk_m3c_say(KK_M3C_S_CONNECT_BAGLIYKEN);
		pr_info("kk: m3c: bagliyken connect (onay %d) -> -EALREADY; kapi/surucu degismez, wpa ayrilip yeniden baglanir (toplam %d)\n",
			onceki, atomic_read(&kk_m3c_sayac[KK_M3C_S_CONNECT_BAGLIYKEN]));
		return r;
	}
	if (r == KK_GECIS_YUT) {
		kk_m3c_say(KK_M3C_S_CONNECT_YUTULDU);
		pr_info("kk: m3c: baglanirken ikinci connect -> yutuldu (0; bekleyen baglanma suruyor, kapi/surucu degismez; toplam %d)\n",
			atomic_read(&kk_m3c_sayac[KK_M3C_S_CONNECT_YUTULDU]));
		return r;
	}
	if (onceki)
		pr_info("kk: m3c: onayli BSSID bagli degilken yenilendi%s\n",
			bayat ? " (eskisi bayat veri penceresine gecti)" : "");
	return 0;
}

void kk_m3c_baglan_iptal(void)
{
	unsigned long f;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	kk_gecis_connect_hata(&kk_g);
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
}

void kk_m3c_ayrilma_basla(void)
{
	unsigned long f;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	kk_gecis_ayrilma_basla(&kk_g);
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
}

void kk_m3c_ayrilma_hata(void)
{
	unsigned long f;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	kk_gecis_ayrilma_hata(&kk_g);
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
}

void kk_m3c_ayrildi(void)
{
	unsigned long f;
	int onceki;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	onceki = kk_g.onay_var;
	kk_gecis_ayrildi(&kk_g, kk_ms());
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
	pr_info("kk: m3c: ayrilma tamam: onayli BSSID %s (bayat veri penceresi %d ms)\n", onceki ? "birakildi" : "zaten yoktu",
		KK_BAYAT_PENCERE_MS);
}

void kk_m3c_baglanti_sonucu(void)
{
	unsigned long f;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	kk_gecis_sonuc(&kk_g);
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
}

int kk_m3c_ayrilma_bildirimi(void)
{
	unsigned long f;
	int y;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	y = kk_gecis_ayrilma_bildirimi(&kk_g);
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
	pr_info("kk: m3c: surucu ayrilma bildirdi: %s\n", y ? "yerel (bizim ayrilmamiz)" : "AP / surucu kaynakli");
	return y;
}

int kk_m3c_bayat_veri(const unsigned char *a1, const unsigned char *a2)
{
	unsigned long f, gecen;
	int r, n, bast;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	r = kk_bayat_dene(&kk_g.bayat, a1, a2, kk_kendi, kk_kendi_var, kk_ms(), &gecen);
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
	if (r)
		return 0;
	n = atomic_inc_return(&kk_m3c_sayac[KK_M3C_S_BAYAT_VERI]);
	if (kk_log_izin(&kk_log_bayat, 10, KK_LOG_ARALIK_S, &bast))
		pr_info("kk: m3c: bayat veri DUSURULDU #%d: eski BSSID'ye (birakildiktan %lu ms sonra); havaya cikmaz (BSSID basilmaz; +%d satir bastirildi)\n",
			n, gecen, bast);
	return 1;
}

/* 0: a1 = onaylı BSSID ve a2 = kendi MAC (a3 NULL değilse a3 = BSSID); ayrıca *a1_bssid / *a2_kendi */
int kk_m3c_adres_denetle(const unsigned char *a1, const unsigned char *a2, const unsigned char *a3)
{
	unsigned long f;
	int r = 0;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	if (!kk_bssid_var || !kk_kendi_var)
		r = -ENOENT;
	else if (!ether_addr_equal(a1, kk_bssid))
		r = -1;
	else if (!ether_addr_equal(a2, kk_kendi))
		r = -2;
	else if (a3 && !ether_addr_equal(a3, kk_bssid))
		r = -3;
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
	return r;
}

/* G83: onayli BSSID'nin kopyasi (dump_station icin); yoksa 0. Adres basilmaz. */
int kk_m3c_bssid_al(unsigned char *a)
{
	unsigned long f;
	int r;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	r = kk_bssid_var;
	if (r)
		ether_addr_copy(a, kk_bssid);
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
	return r;
}

int kk_m3c_bssid_mi(const unsigned char *a)
{
	unsigned long f;
	int r;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	r = kk_bssid_var && ether_addr_equal(a, kk_bssid);
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
	return r;
}

#ifdef CONFIG_KK_HI1102_M3C_AP
static atomic_t kk_ap_aktif = ATOMIC_INIT(0);

void kk_m3c_ap_durum_ayarla(int aktif)
{
	atomic_set(&kk_ap_aktif, aktif ? 1 : 0);
}

int kk_m3c_ap_aktif(void)
{
	return atomic_read(&kk_ap_aktif);
}

int kk_m3c_kendi_mac_mi(const unsigned char *a)
{
	unsigned long f;
	int r;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	r = kk_kendi_var && a && ether_addr_equal(a, kk_kendi);
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
	return r;
}
#endif

#ifdef CONFIG_KK_HI1102_M3C_P2P
static atomic_t kk_p2p_vap = ATOMIC_INIT(-1);
static atomic_long_t kk_p2p_nesil = ATOMIC_LONG_INIT(0);
#ifdef CONFIG_KK_HI1102_M3C_P2P_E1B
#define KK_P2P_ES_N		16
#define KK_P2P_ES_TTL_MS	2000ULL
#define KK_P2P_HIZ_N		10
#define KK_P2P_HIZ_MS		1000ULL
#define KK_P2P_PENCERE_MS	600000ULL

static DEFINE_SPINLOCK(kk_p2p_e1b_kilit);
static u8 kk_p2p_mac[ETH_ALEN];
static bool kk_p2p_mac_var;
static atomic_t kk_p2p_roc_ch = ATOMIC_INIT(0);
static u64 kk_p2p_pencere_bas;
static bool kk_p2p_pencere_var;
static struct { u8 mac[ETH_ALEN]; u64 ms; bool var; } kk_p2p_es[KK_P2P_ES_N];
static unsigned int kk_p2p_es_yaz;
static u64 kk_p2p_rx_ts[KK_P2P_HIZ_N], kk_p2p_wal_ts[KK_P2P_HIZ_N], kk_p2p_hcc_ts[KK_P2P_HIZ_N];
static unsigned int kk_p2p_rx_n, kk_p2p_wal_n, kk_p2p_hcc_n;

static u64 kk_p2p_ms64(void) { return jiffies64_to_msecs(get_jiffies_64()); }

#ifdef CONFIG_KK_HI1102_M3C_MICE_MDNS
static u64 kk_mdns_xmit_ts[KK_MICE_MDNS_MAX_SN], kk_mdns_hcc_ts[KK_MICE_MDNS_MAX_SN];
static unsigned int kk_mdns_xmit_n, kk_mdns_hcc_n;

static int kk_mdns_hiz_slot_al(u64 *ts, unsigned int *yaz, u64 now)
{
	unsigned int i, say = 0;

	for (i = 0; i < KK_MICE_MDNS_MAX_SN; i++)
		if (ts[i] && now >= ts[i] && (now - ts[i]) < KK_P2P_HIZ_MS)
			say++;
	if (say >= KK_MICE_MDNS_MAX_SN)
		return 0;
	ts[(*yaz)++ % KK_MICE_MDNS_MAX_SN] = now;
	return 1;
}

static int kk_m3c_mdns_hiz_al(bool hcc)
{
	unsigned long f;
	int ok;

	spin_lock_irqsave(&kk_p2p_e1b_kilit, f);
	ok = hcc ? kk_mdns_hiz_slot_al(kk_mdns_hcc_ts, &kk_mdns_hcc_n, kk_p2p_ms64())
		 : kk_mdns_hiz_slot_al(kk_mdns_xmit_ts, &kk_mdns_xmit_n, kk_p2p_ms64());
	spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
	return ok;
}
#endif

static int kk_p2p_hiz_slot_al(u64 *ts, unsigned int *yaz, u64 now)
{
	unsigned int i, say = 0;

	for (i = 0; i < KK_P2P_HIZ_N; i++)
		if (ts[i] && now >= ts[i] && (now - ts[i]) < KK_P2P_HIZ_MS)
			say++;
	if (say >= KK_P2P_HIZ_N)
		return 0;
	ts[(*yaz)++ % KK_P2P_HIZ_N] = now;
	return 1;
}
#endif

int kk_m3c_gecis_mesgul(void)
{
	unsigned long f;
	int m;

	spin_lock_irqsave(&kk_m3c_kilit, f);
	m = kk_g.baglaniyor || kk_g.yerel_ayrilma;
	spin_unlock_irqrestore(&kk_m3c_kilit, f);
	return m;
}

void kk_m3c_p2p_vap_ac(int vap_id)
{
	atomic_set(&kk_p2p_vap, vap_id);
}

void kk_m3c_p2p_vap_kapa(int vap_id)
{
	if (vap_id < 0 || atomic_read(&kk_p2p_vap) == vap_id)
		atomic_set(&kk_p2p_vap, -1);
}

int kk_m3c_p2p_vap_id(void)
{
	return atomic_read(&kk_p2p_vap);
}

void kk_m3c_p2p_pencere_sifirla(void)
{
	atomic_long_inc(&kk_p2p_nesil);
#ifdef CONFIG_KK_HI1102_M3C_P2P_E1B
	{
		unsigned long f;

		spin_lock_irqsave(&kk_p2p_e1b_kilit, f);
		kk_p2p_pencere_var = false;
		kk_p2p_pencere_bas = 0;
		memset(kk_p2p_es, 0, sizeof(kk_p2p_es));
		memset(kk_p2p_rx_ts, 0, sizeof(kk_p2p_rx_ts));
		memset(kk_p2p_wal_ts, 0, sizeof(kk_p2p_wal_ts));
		memset(kk_p2p_hcc_ts, 0, sizeof(kk_p2p_hcc_ts));
		kk_p2p_es_yaz = kk_p2p_rx_n = kk_p2p_wal_n = kk_p2p_hcc_n = 0;
#ifdef CONFIG_KK_HI1102_M3C_MICE_MDNS
		memset(kk_mdns_xmit_ts, 0, sizeof(kk_mdns_xmit_ts));
		memset(kk_mdns_hcc_ts, 0, sizeof(kk_mdns_hcc_ts));
		kk_mdns_xmit_n = kk_mdns_hcc_n = 0;
#endif
		spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
	}
#endif
}

unsigned long kk_m3c_p2p_pencere_nesil(void)
{
	return (unsigned long)atomic_long_read(&kk_p2p_nesil);
}

#ifdef CONFIG_KK_HI1102_M3C_P2P_E1B
void kk_m3c_p2p_mac_ayarla(const unsigned char *mac)
{
	unsigned long f;

	spin_lock_irqsave(&kk_p2p_e1b_kilit, f);
	if (mac && is_valid_ether_addr(mac)) {
		ether_addr_copy(kk_p2p_mac, mac);
		kk_p2p_mac_var = true;
	} else {
		memset(kk_p2p_mac, 0, ETH_ALEN);
		kk_p2p_mac_var = false;
	}
	spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
}

void kk_m3c_p2p_mac_temizle(void)
{
	kk_m3c_p2p_mac_ayarla(NULL);
}

int kk_m3c_p2p_mac_mi(const unsigned char *mac)
{
	unsigned long f;
	int ok;

	if (!mac)
		return 0;
	spin_lock_irqsave(&kk_p2p_e1b_kilit, f);
	ok = kk_p2p_mac_var && ether_addr_equal(mac, kk_p2p_mac);
	spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
	return ok;
}

void kk_m3c_p2p_roc_kanal_ayarla(int ch)
{
	atomic_set(&kk_p2p_roc_ch, ch);
}

int kk_m3c_p2p_roc_kanal(void)
{
	return atomic_read(&kk_p2p_roc_ch);
}

void kk_m3c_p2p_pencere_baslat(void)
{
	unsigned long f;
	u64 now = kk_p2p_ms64();

	spin_lock_irqsave(&kk_p2p_e1b_kilit, f);
	if (!kk_p2p_pencere_var) {
		kk_p2p_pencere_var = true;
		kk_p2p_pencere_bas = now;
	}
	spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
}

int kk_m3c_p2p_pencere_aktif(void)
{
	unsigned long f;
	u64 now = kk_p2p_ms64();
	int ok;

	spin_lock_irqsave(&kk_p2p_e1b_kilit, f);
	ok = !kk_p2p_pencere_var || (now >= kk_p2p_pencere_bas && (now - kk_p2p_pencere_bas) <= KK_P2P_PENCERE_MS);
	spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
	return ok;
}

void kk_m3c_p2p_prbreq_kaydet(const unsigned char *sa)
{
	unsigned long f;
	u64 now = kk_p2p_ms64();
	int i;

	if (!sa || (sa[0] & 1))
		return;
	spin_lock_irqsave(&kk_p2p_e1b_kilit, f);
	kk_p2p_rx_ts[kk_p2p_rx_n++ % KK_P2P_HIZ_N] = now;
	for (i = 0; i < KK_P2P_ES_N; i++) {
		if (kk_p2p_es[i].var && ether_addr_equal(kk_p2p_es[i].mac, sa)) {
			kk_p2p_es[i].ms = now;
			spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
			return;
		}
	}
	i = (int)(kk_p2p_es_yaz++ % KK_P2P_ES_N);
	ether_addr_copy(kk_p2p_es[i].mac, sa);
	kk_p2p_es[i].ms = now;
	kk_p2p_es[i].var = true;
	spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
}

int kk_m3c_p2p_hedef_izinli(const unsigned char *da)
{
	unsigned long f;
	u64 now = kk_p2p_ms64();
	int i, ok = 0;

	if (!da || (da[0] & 1))
		return 0;
	spin_lock_irqsave(&kk_p2p_e1b_kilit, f);
	for (i = 0; i < KK_P2P_ES_N; i++) {
		if (kk_p2p_es[i].var && ether_addr_equal(kk_p2p_es[i].mac, da) &&
		    now >= kk_p2p_es[i].ms && (now - kk_p2p_es[i].ms) <= KK_P2P_ES_TTL_MS) {
			ok = 1;
			break;
		}
	}
	spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
	return ok;
}

int kk_m3c_p2p_prbreq_hiz_doldu(void)
{
	unsigned long f;
	u64 now = kk_p2p_ms64();
	unsigned int i, say = 0;

	spin_lock_irqsave(&kk_p2p_e1b_kilit, f);
	for (i = 0; i < KK_P2P_HIZ_N; i++)
		if (kk_p2p_rx_ts[i] && now >= kk_p2p_rx_ts[i] && (now - kk_p2p_rx_ts[i]) < KK_P2P_HIZ_MS)
			say++;
	spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
	return say >= KK_P2P_HIZ_N;
}

int kk_m3c_p2p_wal_hiz_al(void)
{
	unsigned long f;
	int ok;

	spin_lock_irqsave(&kk_p2p_e1b_kilit, f);
	ok = kk_p2p_hiz_slot_al(kk_p2p_wal_ts, &kk_p2p_wal_n, kk_p2p_ms64());
	spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
	return ok;
}

int kk_m3c_p2p_hcc_hiz_izinli(void)
{
	unsigned long f;
	int ok;

	spin_lock_irqsave(&kk_p2p_e1b_kilit, f);
	ok = kk_p2p_hiz_slot_al(kk_p2p_hcc_ts, &kk_p2p_hcc_n, kk_p2p_ms64());
	spin_unlock_irqrestore(&kk_p2p_e1b_kilit, f);
	return ok;
}
#endif
#endif

/* hedef IPv4 wlan0'ın (birincil) alt ağında mı */
static bool kk_alt_agda(__be32 d)
{
	struct in_device *in;
	const struct in_ifaddr *ifa;
	bool r = false;

	if (!kk_dev)
		return false;
	rcu_read_lock();
	in = __in_dev_get_rcu(kk_dev);
	if (in)
		in_dev_for_each_ifa_rcu(ifa, in)
			if (ifa->ifa_mask && !((ifa->ifa_local ^ d) & ifa->ifa_mask)) {
				r = true;
				break;
			}
	rcu_read_unlock();
	return r;
}

#ifdef CONFIG_KK_HI1102_M3C_L3_GENIS
/* G59-C: genis L3 suzgeci anahtari. 0 (varsayilan, parametre yok) = M3c listesi aynen; 1 = IPv4 unicast TCP/UDP/ICMP de gecer. */
static int kk_m3c_l3_genis;
core_param(kk_m3c_l3_genis, kk_m3c_l3_genis, int, 0444);

/* d wlan0'in yerel adreslerinden (yayin = true: alt ag yayin adreslerinden) biri mi */
static bool kk_adres_bu(__be32 d, bool yayin)
{
	struct in_device *in;
	const struct in_ifaddr *ifa;
	bool r = false;

	if (!kk_dev)
		return false;
	rcu_read_lock();
	in = __in_dev_get_rcu(kk_dev);
	if (in)
		in_dev_for_each_ifa_rcu(ifa, in)
			if (yayin ? ifa->ifa_broadcast == d : ifa->ifa_local == d) {
				r = true;
				break;
			}
	rcu_read_unlock();
	return r;
}

#ifdef CONFIG_KK_HI1102_M3C_MICE_MDNS
static bool kk_wlan_ip_al(unsigned char out[4])
{
	struct in_device *in;
	const struct in_ifaddr *ifa;
	bool r = false;

	if (!kk_dev)
		return false;
	rcu_read_lock();
	in = __in_dev_get_rcu(kk_dev);
	if (in)
		in_dev_for_each_ifa_rcu(ifa, in) {
			if (ifa->ifa_local) {
				memcpy(out, &ifa->ifa_local, 4);
				r = true;
				break;
			}
		}
	rcu_read_unlock();
	return r;
}
#endif

/* genis kip: NULL = izin. Kaynak = wlan0'in kendi IPv4'u (veya AP router kipinde hedef AP alt agindayken yonlendirilen unicast); hedef unicast */
static const char *kk_genis_unicast(const struct iphdr *ip, int *red)
{
	if (ipv4_is_multicast(ip->daddr) || ipv4_is_lbcast(ip->daddr) || (ip->daddr & htonl(0xff000000)) == 0 || ipv4_is_loopback(ip->daddr) ||
	    kk_adres_bu(ip->daddr, true)) {
		*red = KK_M3C_S_RED_HEDEF;
		return "IPv4 hedef unicast degil (genis kip)";
	}
#ifdef CONFIG_KK_HI1102_M3C_AP
	if (READ_ONCE(kk_m3c_ap_ac) && kk_m3c_ap_aktif() && kk_alt_agda(ip->daddr)) {
		if (ipv4_is_multicast(ip->saddr) || ipv4_is_lbcast(ip->saddr) ||
		    (ip->saddr & htonl(0xff000000)) == 0 || ipv4_is_loopback(ip->saddr)) {
			*red = KK_M3C_S_RED_KAYNAK;
			return "IPv4 kaynak AP router icin gecersiz";
		}
		return NULL;
	}
#endif
	if (!kk_adres_bu(ip->saddr, false)) {
		*red = KK_M3C_S_RED_KAYNAK;
		return "IPv4 kaynak wlan0 adresi degil (genis kip)";
	}
	return NULL;
}
#else
#define kk_m3c_l3_genis 0
#endif

/*
 * L3 beyaz listesi. tur = ethertype (konak düzeni), l3 = ethertype'tan sonraki ilk bayt, n = kalan boy, src = 802.3 kaynak MAC.
 * NULL = izin (*sinif sayaç indeksi), değilse neden.
 */
/* G60-2: RED turu (*red = KK_M3C_S_RED_*) tek yerden atanir; izin verilince *red = -1. */
static const char *kk_l3_karar(unsigned int tur, const unsigned char *l3, unsigned int n,
			       const unsigned char *src, const unsigned char *dst, bool hcc,
			       int *sinif, int *red)
{
	const struct iphdr *ip;
	unsigned int ihl;

	*sinif = -1;
	*red = -1;
	if (src && (!kk_kendi_var || !ether_addr_equal(src, kk_kendi))) {
		*red = KK_M3C_S_RED_MAC;
		return "kaynak MAC kendi MAC degil";
	}
	switch (tur) {
	case ETH_P_PAE:
		*sinif = KK_M3C_S_EAPOL;
		if (n < 4) { *red = KK_M3C_S_RED_KISA; return "EAPOL kisa"; }
		return NULL;
	case ETH_P_ARP:
		*sinif = KK_M3C_S_ARP;
		if (n < 28) { *red = KK_M3C_S_RED_KISA; return "ARP kisa"; }
		*red = KK_M3C_S_RED_BASLIK;
		if (l3[0] != 0 || l3[1] != 1 || l3[2] != 0x08 || l3[3] != 0x00 || l3[4] != 6 || l3[5] != 4) return "ARP Ethernet/IPv4 degil";
		if (l3[6] != 0 || (l3[7] != 1 && l3[7] != 2)) return "ARP islem 1/2 degil";
		*red = KK_M3C_S_RED_MAC;
		if (!kk_kendi_var || !ether_addr_equal(l3 + 8, kk_kendi)) return "ARP gonderen MAC kendi degil";
		*red = -1;
		return NULL;
	case ETH_P_IP:
		if (n < sizeof(struct iphdr)) { *red = KK_M3C_S_RED_KISA; return "IPv4 kisa"; }
		ip = (const struct iphdr *)l3;
		ihl = ip->ihl * 4;
		if (ip->version != 4 || ihl < 20 || n < ihl) { *red = KK_M3C_S_RED_BASLIK; return "IPv4 baslik"; }
		if (ip->frag_off & htons(IP_MF | IP_OFFSET)) { *red = KK_M3C_S_RED_PARCA; return "IPv4 parca"; }
		if (ip->protocol == IPPROTO_UDP) {
			const struct udphdr *u = (const void *)(l3 + ihl);

			*sinif = KK_M3C_S_DHCP;
			if (n < ihl + 8) { *red = KK_M3C_S_RED_KISA; return "UDP kisa"; }
			if (u->source == htons(68) && u->dest == htons(67))
				return NULL;
#ifdef CONFIG_KK_HI1102_M3C_AP
			if (READ_ONCE(kk_m3c_ap_ac) && kk_m3c_ap_aktif() &&
			    u->source == htons(67) && u->dest == htons(68))
				return NULL;
#endif
#ifdef CONFIG_KK_HI1102_M3C_MICE_MDNS
			if (kk_m3c_l3_genis && u->source == htons(KK_MICE_MDNS_PORT) &&
			    u->dest == htons(KK_MICE_MDNS_PORT) && ip->daddr == htonl(0xe00000fb)) {
				unsigned char wip[4];
				const char *mr;

				if (!READ_ONCE(kk_m3c_p2p_dinle)) {
					*red = KK_M3C_S_MDNS_RED;
					return "mDNS dinleme kapali";
				}
				kk_m3c_p2p_pencere_baslat();
				if (!kk_m3c_p2p_pencere_aktif()) {
					*red = KK_M3C_S_MDNS_RED;
					return "mDNS 600 sn pencere doldu";
				}
				if (!dst || !kk_wlan_ip_al(wip)) {
					*red = KK_M3C_S_MDNS_RED;
					return "mDNS wlan0 IP veya hedef MAC yok";
				}
				mr = kk_mice_mdns_ipv4_dogrula(dst, l3, n, wip);
				if (mr) {
					*red = KK_M3C_S_MDNS_RED;
					return mr;
				}
				if (!kk_m3c_mdns_hiz_al(hcc)) {
					*red = KK_M3C_S_MDNS_RED;
					return "mDNS hiz siniri (>4/sn)";
				}
				*sinif = KK_M3C_S_MDNS_TX;
				return NULL;
			}
#else
			(void)dst;
			(void)hcc;
#endif
#ifdef CONFIG_KK_HI1102_M3C_L3_GENIS
			if (kk_m3c_l3_genis) {
				const char *g = kk_genis_unicast(ip, red);

				if (!g) *sinif = KK_M3C_S_UDP;
				return g;
			}
#endif
			*red = KK_M3C_S_RED_UDP;
			return "UDP 68->67 (DHCP istemcisi) degil";
		}
#ifdef CONFIG_KK_HI1102_M3C_L3_GENIS
		if (kk_m3c_l3_genis && ip->protocol == IPPROTO_TCP) {
			const char *g;

			*sinif = KK_M3C_S_TCP;
			if (n < ihl + sizeof(struct tcphdr)) { *red = KK_M3C_S_RED_KISA; return "TCP kisa"; }
			g = kk_genis_unicast(ip, red);
			if (g) return g;
			return NULL;
		}
#endif
		if (ip->protocol == IPPROTO_ICMP) {
			const struct icmphdr *c = (const void *)(l3 + ihl);

			*sinif = KK_M3C_S_ICMP;
			if (n < ihl + 8) { *red = KK_M3C_S_RED_KISA; return "ICMP kisa"; }
#ifdef CONFIG_KK_HI1102_M3C_L3_GENIS
			/* genis kip: unicast her hedef (alt ag yayin adresi dahil DEGIL: echo -> alt ag yayini RED_HEDEF) */
			if (kk_m3c_l3_genis)
				return kk_genis_unicast(ip, red);
#endif
			if (c->type == ICMP_ECHO && c->code == 0 && kk_alt_agda(ip->daddr))
				return NULL;
			*red = KK_M3C_S_RED_ICMP;
			if (c->type != ICMP_ECHO || c->code != 0) return "ICMP echo istegi degil";
			return "ICMP hedefi wlan0 alt aginda degil";
		}
		*red = KK_M3C_S_RED_PROTOKOL;
		return kk_m3c_l3_genis ? "IPv4 protokol (UDP / TCP / ICMP disi)" : "IPv4 protokol (UDP-DHCP / ICMP disi)";
	}
	*red = tur == 0x86DD ? KK_M3C_S_RED_IPV6 : KK_M3C_S_RED_ETHERTYPE;
	return "ethertype (EAPOL/ARP/IPv4 disi)";
}

/* HCC kapisi (kk_m3b_tx_liste.h) icin arayuzler */
const char *kk_m3c_l3_izinli_dst(unsigned int tur, const unsigned char *l3, unsigned int n,
				 const unsigned char *src, const unsigned char *dst, int *sinif)
{
	int red;

	return kk_l3_karar(tur, l3, n, src, dst, true, sinif, &red);
}

const char *kk_m3c_l3_izinli(unsigned int tur, const unsigned char *l3, unsigned int n, const unsigned char *src, int *sinif)
{
	return kk_m3c_l3_izinli_dst(tur, l3, n, src, NULL, sinif);
}

/* ndo_start_xmit önü: 0 = ilet; 1 = düştü (skb serbest) */
int kk_m3c_veri_suz(struct sk_buff *skb, struct net_device *dev)
{
	const struct ethhdr *e;
	const char *neden;
	int s, n, red = -1, bast;

	if (kk_m3b_durdu()) {
		neden = "DUR";
		s = -1;
		red = KK_M3C_S_RED_DUR;
	} else if (!skb || skb->len < ETH_HLEN || skb_linearize(skb)) {
		neden = "kisa / dogrusal degil";
		s = -1;
		red = KK_M3C_S_RED_KISA;
	} else {
		e = (const struct ethhdr *)skb->data;
		neden = kk_l3_karar(ntohs(e->h_proto), skb->data + ETH_HLEN, skb->len - ETH_HLEN,
				    e->h_source, e->h_dest, false, &s, &red);
	}
	if (!neden) {
		atomic_inc(&kk_m3c_sayac[KK_M3C_S_VERI_IZIN]);
		kk_m3c_say(s);
		return 0;
	}
	n = atomic_inc_return(&kk_m3c_sayac[KK_M3C_S_VERI_RED]);
	kk_m3c_say(red);
	/* G61-4: red turu basina ilk 10 satir, sonra dakikada en cok 1 (ozet); turune gore sayac m3c_durum'da */
	if (kk_log_izin(kk_log_slot(kk_log_veri, red < 0 ? 0 : red), 10, KK_LOG_ARALIK_S, &bast))
		pr_info("kk: m3c: veri DUSURULDU #%d: %s (%u B, ethertype 0x%04x); tele inmez (+%d satir bastirildi)\n", n, neden, skb ? skb->len : 0,
			(skb && skb->len >= ETH_HLEN) ? ntohs(((const struct ethhdr *)skb->data)->h_proto) : 0, bast);
	if (skb)
		dev_kfree_skb_any(skb);
	return 1;
}
