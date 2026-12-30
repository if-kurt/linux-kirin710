// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G55 Wi-Fi M3b: port host katmanlarının (oal/hcc/frw/oam + wal/hmac) M3a'nın üstüne bağlanması.
 *
 * Eller kararları (G55): K1 tek güç açılışı (P-D motoru indirir + WLAN_READY; burada GPIO, mmc_hw_reset, dosyadan
 * firmware YOK), K2 CFG80211=y / PM-PM_SLEEP-GPIOLIB kapalı, K3 tek SDIO sürücüsü (kk-wifi; port fn1'i devralır,
 * alım YOKLAMA), B1/B2 HCC tx derleme zamanı beyaz listesi (dışı -> DUR), B3 0xF0<-0 yalnız motorda (1 kez).
 *
 * Akış: kk-hi1102-yukle (A0-A10 M3A TAMAM) -> kk_m3b_baslat(fn1) -> "kk-m3b" iş parçacığı:
 *   ini_cfg_init (gömülü INI) -> oal_main_init (bellek havuzu + hcc_module_init -> kk_m3b_sdio_devral) -> oam -> frw ->
 *   low_power_init (pm verisi; uyku yok) -> hcc_enable (yalnız host durumu) -> yoklama iş parçacığı -> host_main_init
 *   (hwifi_config_init DTS/NV, hmac, wal: wiphy + wlan0, wlan_pm_open = K1 + custom cali).
 * DUR: kk_m3b_dur(neden) -> yoklama durur, sdio durumu kapanır, hcc tx kapısı kapanır; başka erişim yok, reboot eski hâl.
 */
#include <linux/module.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/atomic.h>
#include <linux/workqueue.h>
#include <linux/mmc/sdio_func.h>
#include <linux/mmc/host.h>
#include <linux/mmc/card.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/of.h>
#include "oal_sdio.h"
#include "oal_sdio_comm.h"
#include "oal_sdio_host_if.h"
#include "plat_type.h"
#include "plat_pm_wlan.h"
#include "plat_pm.h"
#include "oal_hcc_host_if.h"
#include "plat_cali.h"
#include "kk_m3b_kapi.h"
#include "kk_m3b_log.h"
#include "kk_m3b_yoklama.h"
netdev_tx_t kk_m3b_xmit_dusur(struct sk_buff *skb, struct net_device *dev);

extern int ini_cfg_init(void);
extern oal_uint32 oal_mem_init_pool(oal_void);
extern int low_power_init(void);
extern oal_int32 oal_main_init(oal_void);
extern oal_int32 oam_main_init(oal_void);
extern oal_int32 frw_main_init(oal_void);
extern oal_int32 hi1102_host_main_init(oal_void);
extern oal_int32 oal_sdio_do_isr(struct oal_sdio *hi_sdio);

#define KK_M3B_YOKLAMA_MS	10
#define KK_M3B_BOS_MS		100	/* 1 sn iletisiz -> 100 ms (A10 ile aynı) */

static struct sdio_func *kk_fn;
struct net_device *kk_m3b_cfg_netdev;	/* G55: kaydedilmeyen cfg VAP netdev (Hisilicon0) ic tutamaci */
static atomic_t kk_dur_var = ATOMIC_INIT(0);
static char kk_dur_neden[160] = "-";
static int kk_asama;			/* 0 bekliyor, 1 baslatiliyor, 2 host init, 3 hazir, 9 DUR */
static const char *kk_asama_ad[] = { "bekliyor", "baslatiliyor", "host-init", "HAZIR", "", "", "", "", "", "DUR" };
static struct task_struct *kk_yokla_ts, *kk_bas_ts;
static bool kk_baslatildi;

/* sayaçlar (sysfs durum + dur ölçütleri) */
atomic_t kk_m3b_tx_izin = ATOMIC_INIT(0), kk_m3b_tx_red = ATOMIC_INIT(0), kk_m3b_tx_engel = ATOMIC_INIT(0);
atomic_t kk_m3b_xmit_dusen = ATOMIC_INIT(0), kk_m3b_tarama_istek = ATOMIC_INIT(0);
atomic_t kk_m3b_tarama_ssid_atilan = ATOMIC_INIT(0), kk_m3b_tarama_red = ATOMIC_INIT(0);
atomic_t kk_m3b_isr_tur = ATOMIC_INIT(0), kk_m3b_isr_hata = ATOMIC_INIT(0), kk_m3b_msg_red_n = ATOMIC_INIT(0);
/* G56 M3b-2: cali (D2H CALI_TO_HMAC) ve koruma sayaçları */
static atomic_t kk_cali_paket = ATOMIC_INIT(0), kk_cali_bayt = ATOMIC_INIT(0), kk_cali_tamam = ATOMIC_INIT(0);
static atomic_t kk_cali_dusen = ATOMIC_INIT(0), kk_koruma_n = ATOMIC_INIT(0);
/* G61-4 / G186-A.2: log hiz siniri (kk_m3b_log.h) ve hiz sayaclari (sysfs hiz). */
atomic_t kk_log_bast_top = ATOMIC_INIT(0);
static struct kk_log_s kk_log_m3c_tx[KK_LOG_SLOT], kk_log_tx[KK_LOG_SLOT], kk_log_tx_engel[KK_LOG_SLOT], kk_log_xmit, kk_log_cali, kk_log_cali_dus;
static atomic64_t kk_hiz_rx_bayt = ATOMIC64_INIT(0), kk_hiz_tx_bayt = ATOMIC64_INIT(0);
static atomic_t kk_hiz_rx_paket = ATOMIC_INIT(0), kk_hiz_tx_paket = ATOMIC_INIT(0);
static atomic_t kk_hiz_rx_akt = ATOMIC_INIT(0), kk_hiz_tx_akt = ATOMIC_INIT(0);
static unsigned long kk_hiz_bas_j;	/* ilk sayim anı (hiz sysfs: up_sn) */

/* oal_sdio_host.c: SDIO FIFO aktarimi bitti (rw: 0 okuma/rx, 1 yazma/tx; yalniz basarili aktarim). Yalniz sayac. */
void kk_m3b_sdio_say(int rw, unsigned int bayt, unsigned int paket)
{
	if (rw) {
		atomic64_add(bayt, &kk_hiz_tx_bayt);
		atomic_add(paket, &kk_hiz_tx_paket);
		atomic_inc(&kk_hiz_tx_akt);
	} else {
		atomic64_add(bayt, &kk_hiz_rx_bayt);
		atomic_add(paket, &kk_hiz_rx_paket);
		atomic_inc(&kk_hiz_rx_akt);
	}
}

int kk_m3b_durdu(void)
{
	return atomic_read(&kk_dur_var);
}

int kk_m3b_guc_acik(void)
{
	return kk_baslatildi && !kk_m3b_durdu();
}

void kk_m3b_dur(const char *neden)
{
	struct oal_sdio *s;

	if (atomic_xchg(&kk_dur_var, 1))
		return;
	snprintf(kk_dur_neden, sizeof(kk_dur_neden), "%s", neden ? neden : "?");
	kk_asama = 9;
	pr_err("kk: m3b: DUR: %s (surucu durur; yoklama ve hcc tx kapandi, baska erisim yok)\n", kk_dur_neden);
	s = oal_get_sdio_default_handler();
	if (s)
		oal_disable_sdio_state(s, OAL_SDIO_ALL);
}

/*
 * G56 M3b-2: D2H kalibrasyon yüklemesi (hmac_save_cali_event). Yalnız uzunluk/sayaç kaydı (veri içeriği basılmaz).
 * Tampon (g_pucCaliDataBuf) M3b init'inde kk_bas'ta ayrılır; yoksa ya da paket sınır dışıysa olay DÜŞER (DUR yok).
 */
void kk_m3b_cali_kayit(unsigned int idx, unsigned int netbuf_len, unsigned int kopya, unsigned int ofs, int son)
{
	int n = atomic_inc_return(&kk_cali_paket);
	int t = atomic_add_return(kopya, &kk_cali_bayt), bast;

	if (son)
		atomic_inc(&kk_cali_tamam);
	if (kk_log_izin(&kk_log_cali, KK_LOG_ILK, KK_LOG_ARALIK_S, &bast))
		pr_info("kk: m3b: cali paketi #%d: idx %u, netbuf %u B, kopya %u B @%u, son %d; toplam %d/%u B (+%d satir bastirildi)\n", n, idx,
			netbuf_len, kopya, ofs, son, t, (unsigned int)OAL_WIFI_CALI_DATA_UPLOAD_LEN, bast);
}

void kk_m3b_cali_dus(const char *neden, unsigned int idx, unsigned int netbuf_len)
{
	int n = atomic_inc_return(&kk_cali_dusen), bast;

	if (kk_log_izin(&kk_log_cali_dus, KK_LOG_ILK, KK_LOG_ARALIK_S, &bast))
		pr_err("kk: m3b: cali olayi DUSURULDU #%d (%s): idx %u, netbuf %u B (+%d satir bastirildi)\n", n, neden, idx, netbuf_len, bast);
}

/* Init'i M3b'de atlanmış (4.9 plat init / GPIO / BFGX) bir yola girildi: sayaç + kayıt; DUR iş kuyruğundan (atomik bağlam olabilir). */
static void kk_koruma_dur_is(struct work_struct *w)
{
	kk_m3b_dur("koruma: init'i atlanmis yol (statik tarama tablosu)");
}
static DECLARE_WORK(kk_koruma_work, kk_koruma_dur_is);
void kk_m3b_koruma(const char *ad)
{
	int n = atomic_inc_return(&kk_koruma_n);

	if (n <= 5)
		pr_err("kk: m3b: KORUMA #%d: %s (init kurulmadi; cagri atlandi) -> DUR\n", n, ad);
	schedule_work(&kk_koruma_work);
}

/* ndo_start_xmit yerine: hiçbir çerçeve tele inmez (M3b'de bağlanma yok); sayılır ve düşürülür. */
netdev_tx_t kk_m3b_xmit_dusur(struct sk_buff *skb, struct net_device *dev)
{
	int n = atomic_inc_return(&kk_m3b_xmit_dusen), bast;

	if (kk_log_izin(&kk_log_xmit, 3, KK_LOG_ARALIK_S, &bast))
		pr_info("kk: m3b: xmit DUSURULDU #%d (%s, %u B, proto 0x%04x); tele inmez (+%d satir bastirildi)\n", n, dev ? dev->name : "-",
			skb ? skb->len : 0, skb ? ntohs(skb->protocol) : 0, bast);
	if (skb)
		dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}

struct file *kk_m3b_dosya_red(const char *ad)
{
	pr_err("kk: m3b: port dosya erisimi (%s) REDDEDILDI\n", ad);
	kk_m3b_dur("port dosya erisimi istendi (derlenmedi)");
	return ERR_PTR(-EPERM);
}
ssize_t kk_m3b_dosya_io_red(const char *ad)
{
	kk_m3b_dosya_red(ad);
	return -EPERM;
}

/* Port'un H2D ileti yolu (oal_sdio_send_msg: CMD53 fn1 0x24) M3b'de TAMAMEN kapalı (Y9/B8/B9 RED). */
int kk_m3b_msg_red(unsigned int val)
{
	atomic_inc(&kk_m3b_msg_red_n);
	pr_err("kk: m3b: H2D ileti 0x%x REDDEDILDI (oal_sdio_send_msg derlenmis ama kapali)\n", val);
	kk_m3b_dur("H2D ileti istegi (tablo disi yazma turu)");
	return -EPERM;
}

/*
 * B1/B2 HCC tx kapısı. Her tx kayda geçer (ilk 48 B onaltılık; tarama isteği çözülür). Beyaz liste kk_m3b_tx_izinli()
 * (derleme zamanı tablo). Liste dışı -> kk_m3b_dur, gönderilmez.
 */
#ifdef CONFIG_KK_HI1102_M3C
/* G75 W3: 5 GHz anahtari (0 = yalniz 2,4 GHz [varsayilan, bugunku]; 1 = + 5 GHz DFS disi; 2 = + DFS kanallari).
 * Ayni deger iki kapiyi birlikte acar: cfg80211 baglanma kapisi (wal_linux_cfg80211.c) ve HCC tx JOIN_SET_REG (kk_m3b_tx_liste.h).
 * Kullanici alani (kk-wifi-yukle) /var/lib/kk-kok/wifi-bant5'ten wpa freq_list ile birlikte yazar; yalniz 0..2 kabul. */
int kk_m3c_5g;
static int kk_m3c_5g_yaz(const char *v, const struct kernel_param *kp)
{
	int n, r = kstrtoint(v, 0, &n);

	if (r || n < 0 || n > 2)
		return -EINVAL;
	*(int *)kp->arg = n;
	pr_info("kk: m3c: 5 GHz anahtari %d (0 yalniz 2,4 / 1 + 5 GHz DFS disi / 2 + DFS)\n", n);
	return 0;
}
static const struct kernel_param_ops kk_m3c_5g_ops = { .set = kk_m3c_5g_yaz, .get = param_get_int };
core_param_cb(kk_m3c_5g, &kk_m3c_5g_ops, &kk_m3c_5g, 0644); /* sysfs: /sys/module/hi1102_plat/parameters/kk_m3c_5g (onek KBUILD_MODNAME) */

/*
 * G82: host TX BlockAck (A-MPDU) oturumu. G57 M3c'de host ADDBA istegi baslatmiyordu (hmac_tid_need_ba_session basinda kapi;
 * trafik <= 5 ping iken). Sonuc: cihazin gonderdigi her cerceve tek MPDU (A-MPDU yok) -> gonderim ~3,5 MB/s tavani.
 * kk_m3c_tx_ba: 0 = G57 kapisi (eski), 1 = 4.9 gibi host TID basina ADDBA istegi baslatir (varsayilan). Kullanilan HCC iletileri mevcut
 * beyaz listede: WLAN_CTX ACTION (kategori 3 BA: ADDBA istek/yanit, DELBA) ve WLAN_CTX 4 BA_SYNC (4.9 duzeni). Yeni sinif yok.
 * sysfs: /sys/module/hi1102_plat/parameters/kk_m3c_tx_ba
 */
int kk_m3c_tx_ba = 1;	/* G82: varsayilan 4.9 gibi (ABAB: gonderim 3,4-3,9 -> 7,2-9,7 MB/s) */
static int kk_m3c_tx_ba_yaz(const char *v, const struct kernel_param *kp)
{
	int n, r = kstrtoint(v, 0, &n);

	if (r || n < 0 || n > 1)
		return -EINVAL;
	*(int *)kp->arg = n;
	pr_info("kk: m3c: host TX BlockAck %s\n", n ? "ACIK (4.9 gibi ADDBA istegi)" : "kapali (G57)");
	return 0;
}
static const struct kernel_param_ops kk_m3c_tx_ba_ops = { .set = kk_m3c_tx_ba_yaz, .get = param_get_int };
core_param_cb(kk_m3c_tx_ba, &kk_m3c_tx_ba_ops, &kk_m3c_tx_ba, 0644);

/*
 * G83: get_station (iw link / station dump). 1 = cipe WLAN_CFGID_QUERY_STATION_STATS (483) sorgusu (4.9 duzeni; salt okuma:
 * dmac yalniz VAP sayaclarini ve TX hiz algoritmasinin o anki degerini okuyup yanit olayi gonderir); 0 = -EOPNOTSUPP (eski).
 * sysfs: /sys/module/hi1102_plat/parameters/kk_m3c_sta_sorgu
 */
int kk_m3c_sta_sorgu = 1;
static int kk_m3c_sta_sorgu_yaz(const char *v, const struct kernel_param *kp)
{
	int n, r = kstrtoint(v, 0, &n);

	if (r || n < 0 || n > 1)
		return -EINVAL;
	*(int *)kp->arg = n;
	pr_info("kk: m3c: get_station sorgusu %s\n", n ? "ACIK (cfg 483)" : "kapali");
	return 0;
}
static const struct kernel_param_ops kk_m3c_sta_sorgu_ops = { .set = kk_m3c_sta_sorgu_yaz, .get = param_get_int };
core_param_cb(kk_m3c_sta_sorgu, &kk_m3c_sta_sorgu_ops, &kk_m3c_sta_sorgu, 0644);
#ifdef CONFIG_KK_HI1102_M3C_P2P
/*
 * G122/G134 MS-MICE E0+E1a:
 *  - kk_m3c_p2p_dev (0444, varsayilan 1): wiphy kaydinda netdev'siz P2P_DEVICE + mgmt_stypes (yalniz RX Action+ProbeReq) +
 *    ROC ilani. wpa_supplicant p2p_disabled=1 ile acildigindan bu bayrak tek basina hicbir P2P VAP/TX olusturmaz.
 *    hi1102_plat.kk_m3c_p2p_dev=0 ile eski wiphy kisitlamasina birebir donulur.
 *  - kk_m3c_p2p_dinle (0644, varsayilan 0 = KAPALI): P2P dinleme acma anahtari. 0 iken start_p2p_device / ROC -EPERM,
 *    HCC kapisi yeni P2P VAP/ROC tx'lerini reddeder (acik VAP'in kapanisina izin verir). 0->1 gecisi 10 dk ROC penceresini sifirlar.
 */
int kk_m3c_p2p_dev = 1;
static int kk_m3c_p2p_dev_yaz(const char *v, const struct kernel_param *kp)
{
	int n, r = kstrtoint(v, 0, &n);

	if (r || n < 0 || n > 1)
		return -EINVAL;
	*(int *)kp->arg = n;
	pr_info("kk: m3c: p2p: P2P_DEVICE (netdev'siz) %s\n", n ? "ACIK" : "kapali");
	return 0;
}
static const struct kernel_param_ops kk_m3c_p2p_dev_ops = { .set = kk_m3c_p2p_dev_yaz, .get = param_get_int };
core_param_cb(kk_m3c_p2p_dev, &kk_m3c_p2p_dev_ops, &kk_m3c_p2p_dev, 0444);

int kk_m3c_p2p_dinle;
static int kk_m3c_p2p_dinle_yaz(const char *v, const struct kernel_param *kp)
{
	int n, eski, r = kstrtoint(v, 0, &n);

	if (r || n < 0 || n > 1)
		return -EINVAL;
	eski = READ_ONCE(*(int *)kp->arg);
	WRITE_ONCE(*(int *)kp->arg, n);
	if (!eski && n) {
		kk_m3c_p2p_pencere_sifirla();
		pr_info("kk: m3c: p2p: dinleme ACIK (ROC penceresi 600 sn sifirlandi)\n");
	} else {
		pr_info("kk: m3c: p2p: dinleme %s\n", n ? "ACIK" : "KAPALI");
	}
	return 0;
}
static const struct kernel_param_ops kk_m3c_p2p_dinle_ops = { .set = kk_m3c_p2p_dinle_yaz, .get = param_get_int };
core_param_cb(kk_m3c_p2p_dinle, &kk_m3c_p2p_dinle_ops, &kk_m3c_p2p_dinle, 0644);
#endif
#ifdef CONFIG_KK_HI1102_M3C_AP
/*
 * G179 M-6 yedek router AP kapisi: varsayilan 0 (KAPALI). Yalniz root (0600) Modem modu icin acar.
 * 0 iken AP acma/degistirme cfg80211 ve HCC TX yollari -EPERM ile reddedilir; kapanis/STA'ya donus izinli kalir.
 */
int kk_m3c_ap_ac;
static int kk_m3c_ap_ac_yaz(const char *v, const struct kernel_param *kp)
{
	int n, r = kstrtoint(v, 0, &n);

	if (r || n < 0 || n > 1)
		return -EINVAL;
	WRITE_ONCE(*(int *)kp->arg, n);
	pr_info("kk: m3c: ap: yedek router AP kapisi %s\n", n ? "ACIK" : "KAPALI");
	return 0;
}
static const struct kernel_param_ops kk_m3c_ap_ac_ops = { .set = kk_m3c_ap_ac_yaz, .get = param_get_int };
core_param_cb(kk_m3c_ap_ac, &kk_m3c_ap_ac_ops, &kk_m3c_ap_ac, 0600);
#endif
#endif
#include "kk_m3b_tx_liste.h"
#ifdef CONFIG_KK_HI1102_M3C
static atomic_t kk_m3c_izin = ATOMIC_INIT(0), kk_m3c_disi = ATOMIC_INIT(0);
#ifdef CONFIG_KK_HI1102_M3C_QEMU
/* G56/G57 (YALNIZ QEMU): kk_m3c_kayit=1 -> M3c listesi disi da GECER ama "LISTE DISI" kaydi dusulur (olcum araci).
   0 (varsayilan) -> liste disi RED + DUR (cihaz davranisi; cihaz yapisinda bu parametre YOK). */
static int kk_m3c_kayit;
core_param(kk_m3c_kayit, kk_m3c_kayit, int, 0444);
#else
#define kk_m3c_kayit 0
#endif
static void kk_m3c_sinif_say(const char *sinif)
{
	if (!strcmp(sinif, "MGMT AUTH")) kk_m3c_say(KK_M3C_S_AUTH);
	else if (!strcmp(sinif, "MGMT ASSOC_REQ") || !strcmp(sinif, "MGMT REASSOC_REQ")) kk_m3c_say(KK_M3C_S_ASSOC);
	else if (!strcmp(sinif, "MGMT DEAUTH")) kk_m3c_say(KK_M3C_S_DEAUTH);
	else if (!strcmp(sinif, "MGMT DISASSOC")) kk_m3c_say(KK_M3C_S_DISASSOC);
	else if (!strcmp(sinif, "ACTION BA")) kk_m3c_say(KK_M3C_S_BA);
}
#endif
int kk_m3b_tx_kapi(unsigned int main_type, unsigned int sub_type, unsigned int ext_len, const void *pay, unsigned int pay_len)
{
	const char *neden = NULL;
	int n, bast;

	if (kk_m3b_durdu()) {
		atomic_inc(&kk_m3b_tx_red);
		return -EIO;
	}
	neden = kk_m3b_tx_izinli(main_type, sub_type, ext_len, pay, pay_len);
#ifdef CONFIG_KK_HI1102_M3C
	if (neden && main_type == 0 && sub_type == 0) {
		const char *sinif, *n3;
		int gizli;
		const u8 *b = pay;

		n3 = kk_m3c_tx_izinli(ext_len, pay, pay_len, &sinif, &gizli);
		/* G77: bayat veri cercevesi (eski BSSID, pencere ici): gonderilmez, DUR yok. Kapi hcc_tx'in basinda (kuyruk ve akis
		 * denetimi sayaclarindan once); -EIO -> hcc_tx -OAL_EIO -> hmac_hcc_tx_netbuf netbuf'u serbest birakir (SUCC doner).
		 * Sayac ve hiz sinirli kayit kk_m3c_bayat_veri'de. */
		if (n3 == kk_m3c_dusur_neden)
			return -EIO;
		if (!n3) {
			n = atomic_inc_return(&kk_m3c_izin);
			atomic_inc(&kk_m3b_tx_izin);
			kk_m3c_sinif_say(sinif);
#ifdef CONFIG_KK_HI1102_M3C_QEMU
			/* G61-4: sinif basina ilk KK_LOG_ILK satir, sonra dakikada en cok 1 (ozet: bastirilan sayisi); sayac kk_m3c_sayac'ta */
			if (!kk_log_izin(kk_log_slot(kk_log_m3c_tx, kk_log_hash(sinif)), KK_LOG_ILK, KK_LOG_ARALIK_S, &bast))
				return 0;
#ifdef CONFIG_KK_HI1102_M3C_P2P
			if (!strncmp(sinif, "p2p: ", 5)) {
				if (!gizli)
					pr_info("kk: m3c: %s izin (#%d; frw %u/%u vap %u ext %u len %u +%d): %*phN\n", sinif, n,
						pay_len > 1 ? b[0] : 0, pay_len > 1 ? b[1] : 0, pay_len > 2 ? (b[2] >> 4) : 0,
						ext_len, pay_len, bast, (int)min(pay_len, 160u), pay);
				else
					pr_info("kk: m3c: %s izin (#%d; frw %u/%u vap %u ext %u len %u; yuk basilmaz +%d)\n", sinif, n,
						pay_len > 1 ? b[0] : 0, pay_len > 1 ? b[1] : 0, pay_len > 2 ? (b[2] >> 4) : 0,
						ext_len, pay_len, bast);
				return 0;
			}
#endif
			if (!gizli) {
				pr_info("kk: m3c: HCC tx M3c #%d: %s; frw %u/%u ext %u len %u (+%d satir bastirildi): %*phN\n", n, sinif,
					pay_len > 1 ? b[0] : 0, pay_len > 1 ? b[1] : 0, ext_len, pay_len, bast,
					(int)min(pay_len, 160u), pay);
				return 0;
			}
#else
			if (!kk_log_izin(kk_log_slot(kk_log_m3c_tx, kk_log_hash(sinif)), KK_LOG_ILK, KK_LOG_ARALIK_S, &bast))
				return 0;
#ifdef CONFIG_KK_HI1102_M3C_P2P
			if (!strncmp(sinif, "p2p: ", 5)) {
				pr_info("kk: m3c: %s izin (#%d; frw %u/%u vap %u ext %u len %u; yuk basilmaz +%d)\n", sinif, n,
					pay_len > 1 ? b[0] : 0, pay_len > 1 ? b[1] : 0, pay_len > 2 ? (b[2] >> 4) : 0,
					ext_len, pay_len, bast);
				return 0;
			}
#endif
#endif
			/* cihaz: M3c turlerinin yuku basilmaz (SSID / BSSID / anahtar / IP) */
			pr_info("kk: m3c: HCC tx M3c #%d: %s; frw %u/%u ext %u len %u (yuk basilmaz; +%d satir bastirildi)\n", n, sinif,
				pay_len > 1 ? b[0] : 0, pay_len > 1 ? b[1] : 0, ext_len, pay_len, bast);
			return 0;
		}
		if (kk_m3c_kayit) {
			n = atomic_inc_return(&kk_m3c_disi);
			atomic_inc(&kk_m3b_tx_izin);
			pr_warn("kk: m3c: LISTE DISI #%d (kayit kipi, QEMU, GECIRILDI): %s; %s; frw %u/%u ext %u len %u cfg %u fc 0x%02x\n",
				n, sinif, n3, pay_len > 1 ? b[0] : 0, pay_len > 1 ? b[1] : 0, ext_len, pay_len,
				(ext_len == 3 && pay_len > 4 && b[0] == 1 && b[1] == 2) ? (b[3] | b[4] << 8) : 0xffff,
				(ext_len == 58 && pay_len > 22) ? b[22] : 0xff);
			return 0;
		}
#ifdef CONFIG_KK_HI1102_M3C_P2P
		if (!strncmp(sinif, "p2p: ", 5))
			pr_err("kk: m3c: %s RED: %s (vap %u len %u)\n", sinif, n3, pay_len > 2 ? (b[2] >> 4) : 0, pay_len);
#endif
		neden = n3;
	}
#endif
	if (neden) {
		unsigned int frw0 = pay_len > 1 ? ((const u8 *)pay)[0] : 0;
		unsigned int frw1 = pay_len > 1 ? ((const u8 *)pay)[1] : 0;
		unsigned int cfgid = (ext_len == 3 && pay_len > 4 && frw0 == 1 && frw1 == 2) ?
				     (((const u8 *)pay)[3] | ((const u8 *)pay)[4] << 8) : 0xffff;

		atomic_inc(&kk_m3b_tx_red);
		n = atomic_inc_return(&kk_m3b_tx_engel);
		/*
		 * G186-A.2: Beyaz liste disi komut cipe GONDERILMEZ ama SDIO kapatilmaz (DUR yok);
		 * hiz sinirli kayit + sysfs sayaci (/sys/kernel/kk_m3b/tx_engel).
		 * SDIO kapatma yalniz gercek baglanti hatasinda (CRC, zaman asimi vb.) kalir.
		 */
		if (kk_log_izin(kk_log_slot(kk_log_tx_engel, frw0 * 31u + frw1 + (cfgid & 0xffu)),
				KK_LOG_ILK, KK_LOG_ARALIK_S, &bast)) {
#ifdef CONFIG_KK_HI1102_M3C
			pr_warn("kk: m3b: HCC tx ENGELLENDI #%d (+%d bastirildi): ana %u alt %u ext %u len %u: %s; frw %u/%u cfg %u (yuk basilmaz; SDIO acik)\n",
				n, bast, main_type, sub_type, ext_len, pay_len, neden, frw0, frw1, cfgid);
#else
			pr_warn("kk: m3b: HCC tx ENGELLENDI #%d (+%d bastirildi): ana %u alt %u ext %u len %u: %s; frw %u/%u cfg %u (SDIO acik)\n",
				n, bast, main_type, sub_type, ext_len, pay_len, neden, frw0, frw1, cfgid);
#endif
		}
		return -EPERM;
	}
	n = atomic_inc_return(&kk_m3b_tx_izin);
	if (!kk_log_izin(kk_log_slot(kk_log_tx, pay_len > 1 ? ((const u8 *)pay)[0] * 31u + ((const u8 *)pay)[1] : 0), KK_LOG_ILK, KK_LOG_ARALIK_S, &bast))
		return 0;
	pr_info("kk: m3b: HCC tx #%d (+%d satir bastirildi): frw %u/%u cfg %u len %u: %*phN\n", n, bast, pay_len > 1 ? ((const u8 *)pay)[0] : 0, pay_len > 1 ? ((const u8 *)pay)[1] : 0, (pay_len > 4 && ((const u8 *)pay)[0] == 1 && ((const u8 *)pay)[1] == 2) ? (((const u8 *)pay)[3] | ((const u8 *)pay)[4] << 8) : 0xffff, pay_len,
		(int)min(pay_len, 48u), pay);
	return 0;
}

/* G61-4: SDIO saat/mod (yalniz okuma; host->ios). bit: 1 / 4 / 8 */
static void kk_ios_oku(unsigned int *hz, unsigned int *bit, unsigned int *timing)
{
	const struct mmc_host *h = (kk_fn && kk_fn->card) ? kk_fn->card->host : NULL;

	*hz = h ? h->ios.clock : 0;
	*bit = h ? (h->ios.bus_width == MMC_BUS_WIDTH_8 ? 8 : h->ios.bus_width == MMC_BUS_WIDTH_4 ? 4 : 1) : 0;
	*timing = h ? h->ios.timing : 0;
}

/* 60 sn'de bir, yalniz aktarim olduysa tek satir ozet (paket basina satir YOK). Onceki degerler yerel. */
struct kk_hiz_ozet { u64 rx_b, tx_b; int rx_p, tx_p, tur, uy; unsigned long j; };
/* G76 P sayaclari (kk_yokla): veri isleyen okuma, ardisik (uyumadan) okuma, uyku sayisi [kisa, normal, bos] = uyanma */
static atomic_t kk_yk_veri = ATOMIC_INIT(0), kk_yk_ardisik = ATOMIC_INIT(0);
static atomic_t kk_yk_uyku[3] = { ATOMIC_INIT(0), ATOMIC_INIT(0), ATOMIC_INIT(0) };
static int kk_m3b_yoklama_kip = 2;	/* G81: varsayilan kesme kipi (kesme yoksa kip 1 gibi davranir) */
static int kk_yk_uyanma(void)
{
	return atomic_read(&kk_yk_uyku[0]) + atomic_read(&kk_yk_uyku[1]) + atomic_read(&kk_yk_uyku[2]);
}
static void kk_hiz_ozet_bas(struct kk_hiz_ozet *o)
{
	u64 rb = atomic64_read(&kk_hiz_rx_bayt), tb = atomic64_read(&kk_hiz_tx_bayt);
	int rp = atomic_read(&kk_hiz_rx_paket), tp = atomic_read(&kk_hiz_tx_paket), tur = atomic_read(&kk_m3b_isr_tur);
	int uy = kk_yk_uyanma();
	unsigned int hz, bit, tm;

	o->j = jiffies;
	if (rb != o->rx_b || tb != o->tx_b) {
		kk_ios_oku(&hz, &bit, &tm);
		pr_info("kk: m3b: hiz 60sn: rx %llu B/%d pkt, tx %llu B/%d pkt, yoklama %d tur %d uyanma (kip %d), ios %u %u (toplam rx %llu B tx %llu B; bastirilan log %d)\n",
			rb - o->rx_b, rp - o->rx_p, tb - o->tx_b, tp - o->tx_p, tur - o->tur, uy - o->uy, READ_ONCE(kk_m3b_yoklama_kip),
			hz, bit, rb, tb, atomic_read(&kk_log_bast_top));
	}
	o->rx_b = rb; o->tx_b = tb; o->rx_p = rp; o->tx_p = tp; o->tur = tur; o->uy = uy;
}

/* G76 P: yoklama kipi (0 eski / 1 uyarlanir; kk_m3b_yoklama.h), calisma aninda degisir: /sys/module/hi1102_plat/parameters/kk_m3b_yoklama_kip */
static int kk_yk_kip_yaz(const char *v, const struct kernel_param *kp)
{
	int n, r = kstrtoint(v, 0, &n);

	if (r || n < 0 || n > 2)
		return -EINVAL;
	*(int *)kp->arg = n;
	pr_info("kk: m3b: yoklama kipi %d (%s)\n", n, n == 2 ? "kesme: veri yokken wake pini kesmesi, yedek 100 ms" :
		n ? "uyarlanir: veri varken uyumadan, dilim 5 ms / 16 okuma" : "eski: her okumada 10 ms");
	return 0;
}
static const struct kernel_param_ops kk_yk_kip_ops = { .set = kk_yk_kip_yaz, .get = param_get_int };
core_param_cb(kk_m3b_yoklama_kip, &kk_yk_kip_ops, &kk_m3b_yoklama_kip, 0644);

int kk_wal_kuyruk_yaz(char *b, int n);	/* wal_linux_ioctl.c (G80 kuyruk secimi) */

/*
 * G81 K0: AO GPIO bankasi (PL061 fff0f000; Hi1102 wake/veri pini = pin 3) YALNIZ OKUMA. Hicbir yazmaca yazilmaz (GPIOIC dahil).
 * Once SCTRL SCPERCLKEN0/SCPERSTAT0 (fff0a000 + 0x168/0x16c) b21 pclk_ao_gpio4 okunur; ikisi de 1 degilse banka HIC okunmaz
 * (kapali saatli blok okumasi SError riski). Anahtar hi1102_plat.kk_m3b_pin3 (0 kapali, 1 yoklama turunda pin 3 ornegi).
 */
#define KK_AOG_FIZ	0xfff0f000
#define KK_SC_FIZ	0xfff0a000
#define KK_SC_PERCLKEN0	0x168
#define KK_SC_PERSTAT0	0x16c
static void __iomem *kk_aog;		/* NULL = saat dogrulanmadi / eslenmedi */
static int kk_aog_durum;		/* 0 denenmedi, 1 hazir, -1 saat kapali, -2 esleme yok */
static u32 kk_aog_sc_en, kk_aog_sc_st;
static int kk_m3b_pin3;
core_param(kk_m3b_pin3, kk_m3b_pin3, int, 0644);
static atomic_t kk_p3_tur = ATOMIC_INIT(0), kk_p3_yuksek = ATOMIC_INIT(0), kk_p3_yuksek_veri = ATOMIC_INIT(0);
static atomic_t kk_p3_dusuk_veri = ATOMIC_INIT(0), kk_p3_sonra_yuksek = ATOMIC_INIT(0), kk_p3_degisim = ATOMIC_INIT(0);
static int kk_p3_son = -1;

static int kk_aog_hazirla(void)
{
	void __iomem *sc;

	if (kk_aog_durum)
		return kk_aog_durum;
	sc = ioremap(KK_SC_FIZ, 0x1000);
	if (!sc)
		return kk_aog_durum = -2;
	kk_aog_sc_en = readl(sc + KK_SC_PERCLKEN0);
	kk_aog_sc_st = readl(sc + KK_SC_PERSTAT0);
	iounmap(sc);
	if (!(kk_aog_sc_en & BIT(21)) || !(kk_aog_sc_st & BIT(21))) {
		pr_warn("kk: m3b: aogpio: pclk_ao_gpio4 KAPALI (SCPERCLKEN0=0x%08x SCPERSTAT0=0x%08x) -> banka okunmaz\n",
			kk_aog_sc_en, kk_aog_sc_st);
		return kk_aog_durum = -1;
	}
	kk_aog = ioremap(KK_AOG_FIZ, 0x1000);
	if (!kk_aog)
		return kk_aog_durum = -2;
	pr_info("kk: m3b: aogpio: pclk_ao_gpio4 acik (SCPERCLKEN0=0x%08x SCPERSTAT0=0x%08x); fff0f000 yalniz okuma\n",
		kk_aog_sc_en, kk_aog_sc_st);
	return kk_aog_durum = 1;
}

/* pin 3 duzeyi: PL061 DATA adres maskeli okuma (adres bitleri [9:2] = maske; 0x20 = yalniz bit 3) */
static int kk_p3_oku(void)
{
	return (readl(kk_aog + (BIT(3) << 2)) >> 3) & 1;
}

static void kk_p3_ornek(int once, int veri)
{
	int sonra = kk_p3_oku();

	atomic_inc(&kk_p3_tur);
	if (once) {
		atomic_inc(&kk_p3_yuksek);
		if (veri)
			atomic_inc(&kk_p3_yuksek_veri);
	} else if (veri) {
		atomic_inc(&kk_p3_dusuk_veri);
	}
	if (sonra)
		atomic_inc(&kk_p3_sonra_yuksek);
	if (kk_p3_son >= 0 && once != kk_p3_son)
		atomic_inc(&kk_p3_degisim);
	kk_p3_son = sonra;
}

static ssize_t aogpio_show(struct kobject *k, struct kobj_attribute *a, char *b)
{
	int n, i;
	static const u16 off[] = { 0x3fc, 0x400, 0x404, 0x408, 0x40c, 0x410, 0x414, 0x418 };
	static const char * const ad[] = { "DATA", "DIR", "IS", "IBE", "IEV", "IE", "RIS", "MIS" };

	if (kk_aog_hazirla() != 1)
		return sysfs_emit(b, "durum=%d sc_perclken0=0x%08x sc_perstat0=0x%08x (banka okunmadi)\n", kk_aog_durum,
				  kk_aog_sc_en, kk_aog_sc_st);
	n = sysfs_emit(b, "durum=1 sc_perclken0=0x%08x sc_perstat0=0x%08x", kk_aog_sc_en, kk_aog_sc_st);
	for (i = 0; i < ARRAY_SIZE(off); i++)
		n += sysfs_emit_at(b, n, " %s=0x%02x", ad[i], readl(kk_aog + off[i]) & 0xff);
	n += sysfs_emit_at(b, n, " PID=%02x%02x%02x%02x CID=%02x%02x%02x%02x", readl(kk_aog + 0xfec) & 0xff, readl(kk_aog + 0xfe8) & 0xff,
			   readl(kk_aog + 0xfe4) & 0xff, readl(kk_aog + 0xfe0) & 0xff, readl(kk_aog + 0xffc) & 0xff,
			   readl(kk_aog + 0xff8) & 0xff, readl(kk_aog + 0xff4) & 0xff, readl(kk_aog + 0xff0) & 0xff);
	n += sysfs_emit_at(b, n, " pin3_ornek=%d p3=%d tur=%d once_yuksek=%d once_yuksek_veri=%d once_dusuk_veri=%d sonra_yuksek=%d degisim=%d\n",
			   READ_ONCE(kk_m3b_pin3), kk_p3_oku(), atomic_read(&kk_p3_tur), atomic_read(&kk_p3_yuksek),
			   atomic_read(&kk_p3_yuksek_veri), atomic_read(&kk_p3_dusuk_veri), atomic_read(&kk_p3_sonra_yuksek),
			   atomic_read(&kk_p3_degisim));
	return n;
}
static struct kobj_attribute kk_aogpio_attr = __ATTR_RO(aogpio);

/*
 * G81 kesme (onay: GPIOLIB + PL061, yalniz AO bankasi; yalniz pin 3 giris + yukselen kenar). DT: sdio-kapi dugumunde
 * karakutu,wifi-wake-gpios = <&ao_gpio4 3 0>. hi1102_plat.kk_m3b_kesme: 0 = kayit yok (varsayilan), 1 = pin istenir,
 * kesme kaydedilir (yoklama kip 1'de GOLGE: yalniz sayilir; kip 2'de yoklama is parcacigini uyandirir).
 * Firtina: ISR 1 sn'de KK_KES_ISR_AZAMI'yi ya da yoklama 1 sn'de veri getirmeyen KK_YK_KES_BOS_AZAMI uyanmayi asarsa
 * kesme kapatilir (disable_irq_nosync), firtina=1, yoklama kip 1 gibi davranir; kayit kmsg'ye.
 */
#define KK_KES_ISR_AZAMI	5000
static int kk_m3b_kesme = 1;	/* G81: acilista m3b baslarken istenir (kk_bas); basarisizsa 0 */
static DEFINE_MUTEX(kk_kes_kilit);
static struct gpio_desc *kk_kes_gd;
static int kk_kes_irq = -1;
static int kk_kes_firtina;		/* 1 = koruma kapatti */
static DECLARE_WAIT_QUEUE_HEAD(kk_kes_wq);
static atomic_t kk_kes_bekleyen = ATOMIC_INIT(0), kk_kes_say = ATOMIC_INIT(0), kk_kes_uyanma = ATOMIC_INIT(0);
static atomic_t kk_kes_zaman_asimi = ATOMIC_INIT(0), kk_kes_bos = ATOMIC_INIT(0), kk_kes_veri = ATOMIC_INIT(0);
static unsigned long kk_kes_isr_j;
static unsigned int kk_kes_isr_n;

static void kk_kes_firtina_kapat(const char *neden)
{
	if (xchg(&kk_kes_firtina, 1))
		return;
	if (kk_kes_irq >= 0)
		disable_irq_nosync(kk_kes_irq);
	pr_warn("kk: m3b: kesme FIRTINA (%s): kesme kapatildi, yoklama kip 1 gibi; kesme %d bos %d\n", neden,
		atomic_read(&kk_kes_say), atomic_read(&kk_kes_bos));
}

static irqreturn_t kk_kes_isr(int irq, void *d)
{
	atomic_inc(&kk_kes_say);
	if (time_after(jiffies, kk_kes_isr_j + HZ)) {
		kk_kes_isr_j = jiffies;
		kk_kes_isr_n = 0;
	}
	if (++kk_kes_isr_n > KK_KES_ISR_AZAMI) {
		kk_kes_firtina_kapat("ISR hizi");
		return IRQ_HANDLED;
	}
	atomic_set(&kk_kes_bekleyen, 1);
	wake_up(&kk_kes_wq);
	return IRQ_HANDLED;
}

static int kk_kes_hazir(void)
{
	return READ_ONCE(kk_kes_irq) >= 0 && !READ_ONCE(kk_kes_firtina);
}

static int kk_kesme_ayarla(int ac)
{
	struct device_node *np;
	int r = 0;

	mutex_lock(&kk_kes_kilit);
	if (ac && kk_kes_irq < 0) {
		np = of_find_node_by_path("/soc/sdio-kapi");
		if (!np) {
			r = -ENODEV;
			goto son;
		}
		kk_kes_gd = fwnode_gpiod_get_index(of_fwnode_handle(np), "karakutu,wifi-wake", 0, GPIOD_IN, "kk-wifi-wake");
		of_node_put(np);
		if (IS_ERR(kk_kes_gd)) {
			r = PTR_ERR(kk_kes_gd);
			kk_kes_gd = NULL;
			goto son;
		}
		r = gpiod_to_irq(kk_kes_gd);
		if (r < 0)
			goto birak;
		kk_kes_firtina = 0;
		atomic_set(&kk_kes_bekleyen, 0);
		r = request_irq(r, kk_kes_isr, IRQF_TRIGGER_RISING, "kk-wifi-wake", NULL);
		if (r)
			goto birak;
		kk_kes_irq = gpiod_to_irq(kk_kes_gd);
		pr_info("kk: m3b: kesme kayitli: AO PL061 pin 3, irq %d, yukselen kenar (yoklama kipi %d)\n", kk_kes_irq,
			READ_ONCE(kk_m3b_yoklama_kip));
	} else if (!ac && kk_kes_irq >= 0) {
		free_irq(kk_kes_irq, NULL);
		kk_kes_irq = -1;
		wake_up(&kk_kes_wq);
		gpiod_put(kk_kes_gd);
		kk_kes_gd = NULL;
		pr_info("kk: m3b: kesme birakildi (kesme %d)\n", atomic_read(&kk_kes_say));
	}
	goto son;
birak:
	gpiod_put(kk_kes_gd);
	kk_kes_gd = NULL;
son:
	mutex_unlock(&kk_kes_kilit);
	if (r)
		pr_warn("kk: m3b: kesme %s basarisiz (%d)\n", ac ? "kaydi" : "birakma", r);
	return r;
}

static int kk_kes_yaz(const char *v, const struct kernel_param *kp)
{
	int n, r = kstrtoint(v, 0, &n);

	if (r || n < 0 || n > 1)
		return -EINVAL;
	r = kk_kesme_ayarla(n);
	if (r)
		return r;
	*(int *)kp->arg = n;
	return 0;
}
static const struct kernel_param_ops kk_kes_ops = { .set = kk_kes_yaz, .get = param_get_int };
core_param_cb(kk_m3b_kesme, &kk_kes_ops, &kk_m3b_kesme, 0644);

/* G149: kesme (kip 2) etkinken yedek yoklama zaman asimi (ms, 100..5000, varsayilan 1000).
 * Kesme kapaliysa (kip 1/firtina) eski 10/100 ms uyku degismez. */
static int kk_m3b_kesme_yedek_ms = KK_YK_KES_YEDEK_MS;
static int kk_kes_yedek_yaz(const char *v, const struct kernel_param *kp)
{
	int n, r = kstrtoint(v, 0, &n);

	if (r || n < KK_YK_KES_YEDEK_ALT || n > KK_YK_KES_YEDEK_UST)
		return -EINVAL;
	WRITE_ONCE(*(int *)kp->arg, n);
	wake_up(&kk_kes_wq);
	pr_info("kk: m3b: kesme yedek yoklama %d ms\n", n);
	return 0;
}
static const struct kernel_param_ops kk_kes_yedek_ops = { .set = kk_kes_yedek_yaz, .get = param_get_int };
core_param_cb(kk_m3b_kesme_yedek_ms, &kk_kes_yedek_ops, &kk_m3b_kesme_yedek_ms, 0644);

static ssize_t kesme_show(struct kobject *k, struct kobj_attribute *a, char *b)
{
	return sysfs_emit(b, "kesme=%d irq=%d firtina=%d yoklama_kip=%d say=%d uyanma_kesme=%d uyanma_zaman_asimi=%d kesme_veri=%d kesme_bos=%d yedek_ms=%d\n",
			  READ_ONCE(kk_m3b_kesme), READ_ONCE(kk_kes_irq), READ_ONCE(kk_kes_firtina), READ_ONCE(kk_m3b_yoklama_kip),
			  atomic_read(&kk_kes_say), atomic_read(&kk_kes_uyanma), atomic_read(&kk_kes_zaman_asimi),
			  atomic_read(&kk_kes_veri), atomic_read(&kk_kes_bos), READ_ONCE(kk_m3b_kesme_yedek_ms));
}
static struct kobj_attribute kk_kesme_attr = __ATTR_RO(kesme);
/*
 * G80 gonderim teshisi (yalniz okuma/sayma; yoklama turunda olculur): TX bekleme bolumu = kuyrukta veri var ve akis
 * denetimi/kredi yuzunden gonderilemiyor (kk_hcc_tx_bekliyor). Bolum sayisi, toplam/en uzun sure, bolum icinde secilen
 * uykular (kisa/normal/bos), P2 ile uyumadan surulen okuma. P2 anahtari: /sys/module/hi1102_plat/parameters/kk_m3b_p2 (0/1).
 */
static int kk_m3b_p2 = 1;	/* G80: varsayilan 1 (ABAB'da kucuk kazanc, bosta uyanma/CPU ayni); 2 kazanc vermedi */
static int kk_p2_yaz(const char *v, const struct kernel_param *kp)
{
	int n, r = kstrtoint(v, 0, &n);

	if (r || n < 0 || n > 2)
		return -EINVAL;
	*(int *)kp->arg = n;
	pr_info("kk: m3b: P2 %d (%s)\n", n, n == 2 ? "TX beklerken uyumadan + gonderim akarken kisa uyku" : n ? "TX beklerken uyumadan yokla" : "kapali");
	return 0;
}
static const struct kernel_param_ops kk_p2_ops = { .set = kk_p2_yaz, .get = param_get_int };
core_param_cb(kk_m3b_p2, &kk_p2_ops, &kk_m3b_p2, 0644);
static atomic_t kk_txb_bolum = ATOMIC_INIT(0), kk_txb_p2 = ATOMIC_INIT(0), kk_txb_p2tx = ATOMIC_INIT(0);
static atomic_t kk_txb_uyku[3] = { ATOMIC_INIT(0), ATOMIC_INIT(0), ATOMIC_INIT(0) };
static atomic64_t kk_txb_ms_top = ATOMIC64_INIT(0);
static atomic_t kk_txb_ms_azami = ATOMIC_INIT(0), kk_txb_uzun = ATOMIC_INIT(0);
static ktime_t kk_txb_bas;	/* 0 = bekleme yok (yalniz kk_yokla yazar) */
static u32 kk_txb_kuyruk;
#define KK_TXB_UZUN_MS	100	/* bu sureden uzun bolumler ayrica sayilir */

/* bekleme durumunu guncelle; donus: bolum suresi (ms; bekleme yoksa 0) */
static unsigned long kk_txb_guncelle(struct hcc_handler *hcc, int *bekle)
{
	unsigned long ms = 0;

	*bekle = kk_hcc_tx_bekliyor(hcc, &kk_txb_kuyruk);
	if (*bekle) {
		if (!kk_txb_bas) {
			kk_txb_bas = ktime_get();
			atomic_inc(&kk_txb_bolum);
		}
		ms = (unsigned long)ktime_ms_delta(ktime_get(), kk_txb_bas);
	} else if (kk_txb_bas) {
		ms = (unsigned long)ktime_ms_delta(ktime_get(), kk_txb_bas);
		atomic64_add(ms, &kk_txb_ms_top);
		if (ms > (unsigned long)atomic_read(&kk_txb_ms_azami))
			atomic_set(&kk_txb_ms_azami, (int)ms);
		if (ms > KK_TXB_UZUN_MS)
			atomic_inc(&kk_txb_uzun);
		kk_txb_bas = 0;
		ms = 0;
	}
	return ms;
}

static u32 kk_dr(struct oal_sdio *s)
{
	return s->func1_stat.func1_data_int_count + s->func1_stat.func1_msg_int_count;
}

/* K3: port'un oal_sdio_do_isr'ı GPIO/sdio irq yerine yoklamayla (A10 ile aynı aralık); 4.9 oal_gpio_rxdata_thread deseni.
 * G76 P: kip 1'de veri isleyen okumadan sonra uyumadan yeniden okur (ayni okuma; kilitler her okumada birakilir). */
/* G124: msleep ile ayni sure, ama TASK_IDLE (yuk ortalamasina sayilmaz). kthread_stop uyandirirsa erken doner (dongu zaten durur). */
static void kk_uyu_bos(unsigned int ms)
{
	long t = msecs_to_jiffies(ms) + 1;

	while (t > 0 && !kthread_should_stop())
		t = schedule_timeout_idle(t);
}

static int kk_yokla(void *v)
{
	struct oal_sdio *s = oal_get_sdio_default_handler();
	struct hcc_handler *hcc = hcc_get_default_handler();
	unsigned long son = jiffies, bekle_ms;
	int ret, karar, adim, bekle = 0, son_tp = atomic_read(&kk_hiz_tx_paket), tp, p3, kes_uyandi = 0;
	unsigned long kes_pencere_j = jiffies;
	unsigned int kes_bos_pencere = 0;
	u32 dr;
	ktime_t dilim;
	struct kk_hiz_ozet oz = { .j = jiffies };

	pr_info("kk: m3b: yoklama basladi (kip %d; %d ms; 1 sn iletisiz -> %d ms); kesme kaydi YOK\n", kk_m3b_yoklama_kip,
		KK_M3B_YOKLAMA_MS, KK_M3B_BOS_MS);
	while (!kthread_should_stop() && !kk_m3b_durdu()) {
		karar = KK_YK_UYU_NORMAL;
		adim = 0;
		dilim = ktime_get();
		while (s && s->func && oal_sdio_get_state(s, OAL_SDIO_RX)) {
			int kip = READ_ONCE(kk_m3b_yoklama_kip), veri;

			dr = kk_dr(s);
			p3 = (READ_ONCE(kk_m3b_pin3) && READ_ONCE(kk_aog_durum) == 1) ? kk_p3_oku() : -1;	/* G81 K0: okumadan once pin 3 (esleme yalniz sysfs okumasinda) */
			oal_sdio_rx_transfer_lock(s);
			sdio_claim_host(s->func);
			ret = oal_sdio_do_isr(s);
			sdio_release_host(s->func);
			oal_sdio_rx_transfer_unlock(s);
			atomic_inc(&kk_m3b_isr_tur);
			if (ret) {
				atomic_inc(&kk_m3b_isr_hata);
				kk_m3b_dur("oal_sdio_do_isr hata (SDIO okuma/RERROR/biçim)");
				goto bitti;
			}
			veri = kk_dr(s) != dr;
			if (p3 >= 0)
				kk_p3_ornek(p3, veri);
			if (kes_uyandi) {	/* G81: kesmeyle uyanmanin ilk okumasi veri getirdi mi */
				kes_uyandi = 0;
				if (veri) {
					atomic_inc(&kk_kes_veri);
				} else {
					atomic_inc(&kk_kes_bos);
					if (time_after(jiffies, kes_pencere_j + HZ)) {
						kes_pencere_j = jiffies;
						kes_bos_pencere = 0;
					}
					if (kk_yk_firtina(++kes_bos_pencere))
						kk_kes_firtina_kapat("veri getirmeyen kesme");
				}
			}
			if (veri) {
				son = jiffies;
				atomic_inc(&kk_yk_veri);
			}
			adim++;
			bekle_ms = kk_txb_guncelle(hcc, &bekle);	/* G80 teshis + P2 */
			if (!veri && kk_yk_veri_p2(veri, READ_ONCE(kk_m3b_p2), bekle, bekle_ms))
				atomic_inc(&kk_txb_p2);
			karar = kk_yk_karar(kip, kk_yk_veri_p2(veri, READ_ONCE(kk_m3b_p2), bekle, bekle_ms), adim,
					    (unsigned long)ktime_us_delta(ktime_get(), dilim), jiffies_to_msecs(jiffies - son));
			if (karar != KK_YK_DEVAM || kthread_should_stop() || kk_m3b_durdu())
				break;
			atomic_inc(&kk_yk_ardisik);
			cond_resched();
		}
		if (karar == KK_YK_DEVAM)
			karar = KK_YK_UYU_NORMAL;
		if (karar == KK_YK_UYU_NORMAL && time_after(jiffies, son + HZ))
			karar = KK_YK_UYU_BOS;	/* RX kapaliyken de eski davranis */
		tp = atomic_read(&kk_hiz_tx_paket);	/* G80 P2 kip 2: gonderim akiyorsa kisa uyku */
		if (kk_yk_p2_tx(karar, READ_ONCE(kk_m3b_p2), tp != son_tp) != karar) {
			karar = KK_YK_UYU_KISA;
			atomic_inc(&kk_txb_p2tx);
		}
		son_tp = tp;
		if (time_after(jiffies, oz.j + KK_LOG_ARALIK_S * HZ))
			kk_hiz_ozet_bas(&oz);
		atomic_inc(&kk_yk_uyku[karar - KK_YK_UYU_KISA]);
		if (bekle)
			atomic_inc(&kk_txb_uyku[karar - KK_YK_UYU_KISA]);	/* G80: TX beklerken secilen uyku */
		if (kk_yk_bekleme(READ_ONCE(kk_m3b_yoklama_kip), kk_kes_hazir(), karar) == KK_YK_BEKLE_KESME) {
			/* G81 kip 2 + G149: wake pini kesmesini bekle; yedek yoklama kk_m3b_kesme_yedek_ms (varsayilan 1000 ms) */
			unsigned int yedek_ms = READ_ONCE(kk_m3b_kesme_yedek_ms);
			long kalan = wait_event_idle_timeout(kk_kes_wq, atomic_xchg(&kk_kes_bekleyen, 0) || kthread_should_stop() ||
							!kk_kes_hazir(), msecs_to_jiffies(yedek_ms));
			if (kalan > 0 && kk_kes_hazir()) {
				atomic_inc(&kk_kes_uyanma);
				kes_uyandi = 1;
			} else {
				atomic_inc(&kk_kes_zaman_asimi);
			}
		} else if (karar == KK_YK_UYU_KISA) {
			usleep_idle_range(KK_YK_KISA_US, 2 * KK_YK_KISA_US);
		} else {
			kk_uyu_bos(karar == KK_YK_UYU_BOS ? KK_M3B_BOS_MS : KK_M3B_YOKLAMA_MS);
		}
	}
bitti:
	pr_info("kk: m3b: yoklama bitti (tur %d, hata %d)\n", atomic_read(&kk_m3b_isr_tur), atomic_read(&kk_m3b_isr_hata));
	return 0;
}

#define KK_ADIM(ad, ifade) do { int _r; kk_asama_ad_adim = ad; _r = (ifade); \
	pr_info("kk: m3b: %s -> %d\n", ad, _r); if (_r) { kk_m3b_dur(ad " basarisiz"); return 0; } } while (0)
static const char *kk_asama_ad_adim = "-";

static int kk_bas(void *v)
{
	struct pm_drv_data *pm;

	kk_asama = 1;
	pr_info("kk: m3b: baslatma: fn%u (%s); K1 tek guc acilisi, K3 tek surucu + yoklama, HCC tx beyaz listesi\n",
		kk_fn->num, sdio_func_id(kk_fn));
	kk_m3b_fn_ver(kk_fn);
	{
		unsigned int hz, bit, tm;

		kk_ios_oku(&hz, &bit, &tm);
		kk_hiz_bas_j = jiffies;
		pr_info("kk: m3b: sdio ios %u %u (saat Hz, veri hatti bit; timing %u; yoklama %d/%d ms degismez)\n", hz, bit, tm,
			KK_M3B_YOKLAMA_MS, KK_M3B_BOS_MS);
	}
	KK_ADIM("ini_cfg_init (gomulu INI)", ini_cfg_init());
	/* gomulu derlemede bellek havuzu plat_sysfs_init'te kurulur (plat_main.c:367); o cagrilmadigi icin burada */
	KK_ADIM("oal_mem_init_pool", (int)oal_mem_init_pool());
	KK_ADIM("oal_main_init (bellek + hcc + sdio devral)", oal_main_init());
	KK_ADIM("oam_main_init", oam_main_init());
	KK_ADIM("frw_main_init", frw_main_init());
	KK_ADIM("low_power_init (pm verisi; uyku yok)", low_power_init());
	pm = pm_get_drvdata();
	if (!pm || !pm->pst_wlan_pm_info) {
		kk_m3b_dur("pm verisi yok");
		return 0;
	}
	/* uyandırma (0xF0 <- 0) motorda bir kez yapıldı (Y7/B3); port'un wakeup_dev'i erken dönsün */
	pm->pst_wlan_pm_info->ul_wlan_dev_state = HOST_DISALLOW_TO_SLEEP;
	hcc_enable(hcc_get_default_handler(), OAL_TRUE);
	pr_info("kk: m3b: hcc_enable (yalniz host durumu); dev_state DISALLOW_TO_SLEEP; g_wlan_pm_switch 0\n");
	kk_baslatildi = true;
	kk_yokla_ts = kthread_run(kk_yokla, NULL, "kk-m3b-yokla");
	if (IS_ERR(kk_yokla_ts)) {
		kk_yokla_ts = NULL;
		kk_m3b_dur("yoklama is parcacigi");
		return 0;
	}
	if (READ_ONCE(kk_m3b_kesme) && kk_kesme_ayarla(1))	/* G81: wake pini kesmesi; olmazsa kip 2 kip 1 gibi */
		WRITE_ONCE(kk_m3b_kesme, 0);
	kk_asama = 2;
	/* G56 M3b-2: 4.9'da firmware_cfg_init (plat_firmware.c:2037) ayırır; M3b o yolu çağırmaz. Yalnız kzalloc (plat_cali.c:176-190). */
	BUILD_BUG_ON(sizeof(oal_cali_param_stru) != 1944);	/* yukleme 1940 = G55 Oops x21 0x794 */
	pr_info("kk: m3b: cali tamponu: oal_cali_param_stru %u B (yukleme %u B, indirme %u B)\n", (unsigned int)sizeof(oal_cali_param_stru),
		(unsigned int)OAL_WIFI_CALI_DATA_UPLOAD_LEN, (unsigned int)OAL_WIFI_CALI_DATA_DOWNLOAD_LEN);
	KK_ADIM("cali_data_buf_malloc (yalniz kzalloc)", (int)cali_data_buf_malloc());
	KK_ADIM("hi1102_host_main_init (hwifi_config + hmac + wal + wlan_pm_open K1)", hi1102_host_main_init());
	if (!kk_m3b_durdu()) {
		kk_asama = 3;
		pr_info("kk: m3b: HAZIR: wiphy + wlan0 kayitli (yalniz STA, pasif tarama); tx izin %d red %d\n",
			atomic_read(&kk_m3b_tx_izin), atomic_read(&kk_m3b_tx_red));
	}
	return 0;
}

#if IS_ENABLED(CONFIG_KK_HI1102_YUKLE_SAHTE)
#include <linux/scatterlist.h>
#include <linux/slab.h>
/* YALNIZ QEMU: gerçek SDIO kartı yok; port'un func->card->host alanları için sahte nesneler, G/Ç kk_hs_* modeline. */
static struct mmc_host kk_q_host = { .max_seg_size = 65536, .max_segs = 64, .max_blk_size = 512, .max_blk_count = 511,
				     .max_req_size = 512 * 511 };
static struct mmc_card kk_q_card = { .host = &kk_q_host, .cccr = { .multi_block = 1 } };
static struct sdio_func kk_q_func = { .card = &kk_q_card, .num = 1, .vendor = 0x0296, .device = 0x5347,
				      .cur_blksize = 512, .max_blksize = 512 };
int kk_q_yok(const char *ad)
{
	pr_err("kk: m3b-q: %s cagrildi (port'ta beklenmiyor)\n", ad);
	kk_m3b_dur(ad);
	return -EPERM;
}
void kk_q_writel(u32 v, unsigned int adr, int *err)
{
	*err = kk_q_yok("sdio_writel");
}
int kk_q_toio(unsigned int adr, const void *src, int n)
{
	return kk_q_yok("sdio_memcpy_toio");
}
void kk_q_mmc_wait_for_req(struct mmc_host *h, struct mmc_request *mrq)
{
	struct mmc_command *c = mrq->cmd;
	struct mmc_data *d = mrq->data;
	u32 arg = c->arg, adr = (arg >> 9) & 0x1FFFF, fn = (arg >> 28) & 7;
	unsigned int top = d ? d->blksz * d->blocks : 0, o = 0, i;
	struct scatterlist *sg;
	u8 *t;
	int e;

	c->error = 0;
	if (d)
		d->error = 0;
	if (c->opcode != 53 || !d || fn != 1 || !top || (arg & BIT(26))) {
		c->error = kk_q_yok("mmc_wait_for_req (CMD53 fn1 sabit adres disi)");
		return;
	}
	t = kzalloc(top, GFP_KERNEL);
	if (!t) {
		c->error = -ENOMEM;
		return;
	}
	if (arg & BIT(31)) {
		for_each_sg(d->sg, sg, d->sg_len, i) {
			unsigned int n = min(sg->length, top - o);
			memcpy(t + o, sg_virt(sg), n);
			o += n;
		}
		e = kk_hs_writesb(adr, t, top);
	} else {
		e = kk_hs_readsb(t, adr, top);
		for_each_sg(d->sg, sg, d->sg_len, i) {
			unsigned int n = min(sg->length, top - o);
			memcpy(sg_virt(sg), t + o, n);
			o += n;
		}
	}
	kfree(t);
	d->error = e;
	if (!e)
		d->bytes_xfered = top;
}
#endif

/* kk-hi1102-yukle'den (M3A TAMAM sonrası) bir kez; erişim yok, iş parçacığına verilir. */
int kk_m3b_baslat(struct sdio_func *f)
{
#if IS_ENABLED(CONFIG_KK_HI1102_YUKLE_SAHTE)
	if (!f) {
		f = &kk_q_func;
		pr_info("kk: m3b-q: QEMU sahte fn1 (kk_hs_* modeli)\n");
	} else
#endif
	if (f)
		get_device(&f->dev);
	if (kk_fn || !f)
		return -EBUSY;
	kk_fn = f;
	kk_bas_ts = kthread_run(kk_bas, NULL, "kk-m3b");
	if (IS_ERR(kk_bas_ts)) {
		kk_bas_ts = NULL;
		kk_m3b_dur("baslatma is parcacigi");
		return -ENOMEM;
	}
	return 0;
}

static ssize_t durum_show(struct kobject *k, struct kobj_attribute *a, char *b)
{
	return sysfs_emit(b, "asama=%s adim='%s' dur=%d neden='%s' tx_izin=%d tx_red=%d tx_engel=%d h2d_msg_red=%d xmit_dusen=%d tarama_istek=%d tarama_ssid_atilan=%d tarama_red=%d isr_tur=%d isr_hata=%d cali_paket=%d cali_bayt=%d cali_tamam=%d cali_dusen=%d koruma=%d\n",
		kk_asama_ad[kk_asama], kk_asama_ad_adim, kk_m3b_durdu(), kk_dur_neden, atomic_read(&kk_m3b_tx_izin),
		atomic_read(&kk_m3b_tx_red), atomic_read(&kk_m3b_tx_engel), atomic_read(&kk_m3b_msg_red_n), atomic_read(&kk_m3b_xmit_dusen),
		atomic_read(&kk_m3b_tarama_istek), atomic_read(&kk_m3b_tarama_ssid_atilan), atomic_read(&kk_m3b_tarama_red),
		atomic_read(&kk_m3b_isr_tur), atomic_read(&kk_m3b_isr_hata), atomic_read(&kk_cali_paket), atomic_read(&kk_cali_bayt),
		atomic_read(&kk_cali_tamam), atomic_read(&kk_cali_dusen), atomic_read(&kk_koruma_n));
}
static ssize_t tx_engel_show(struct kobject *k, struct kobj_attribute *a, char *b)
{
	return sysfs_emit(b, "%d\n", atomic_read(&kk_m3b_tx_engel));
}
static struct kobj_attribute kk_tx_engel_attr = __ATTR_RO(tx_engel);
static ssize_t hiz_show(struct kobject *k, struct kobj_attribute *a, char *b)
{
	unsigned int hz, bit, tm;

	kk_ios_oku(&hz, &bit, &tm);
	return sysfs_emit(b, "rx_bayt=%llu rx_paket=%d rx_aktarim=%d tx_bayt=%llu tx_paket=%d tx_aktarim=%d yoklama_tur=%d yoklama_hata=%d ios_hz=%u ios_bit=%u ios_timing=%u yoklama_ms=%d/%d log_bastirilan=%d up_sn=%u yoklama_kip=%d yoklama_veri=%d yoklama_ardisik=%d uyku_kisa=%d uyku_normal=%d uyku_bos=%d\n",
		(unsigned long long)atomic64_read(&kk_hiz_rx_bayt), atomic_read(&kk_hiz_rx_paket), atomic_read(&kk_hiz_rx_akt),
		(unsigned long long)atomic64_read(&kk_hiz_tx_bayt), atomic_read(&kk_hiz_tx_paket), atomic_read(&kk_hiz_tx_akt),
		atomic_read(&kk_m3b_isr_tur), atomic_read(&kk_m3b_isr_hata), hz, bit, tm, KK_M3B_YOKLAMA_MS, KK_M3B_BOS_MS,
		atomic_read(&kk_log_bast_top), kk_hiz_bas_j ? jiffies_to_msecs(jiffies - kk_hiz_bas_j) / 1000 : 0,
		READ_ONCE(kk_m3b_yoklama_kip), atomic_read(&kk_yk_veri), atomic_read(&kk_yk_ardisik), atomic_read(&kk_yk_uyku[0]),
		atomic_read(&kk_yk_uyku[1]), atomic_read(&kk_yk_uyku[2]));
}
static struct kobj_attribute kk_hiz_attr = __ATTR_RO(hiz);
/* G80: gonderim teshisi */
static ssize_t tx_show(struct kobject *k, struct kobj_attribute *a, char *b)
{
	struct hcc_handler *hcc = hcc_get_default_handler();
	ktime_t bas = READ_ONCE(kk_txb_bas);

	int n;

	if (!hcc)
		return sysfs_emit(b, "hcc=yok\n");
	n = sysfs_emit(b, "p2=%d bekle_bolum=%d bekle_ms_top=%lld bekle_ms_azami=%d bekle_uzun=%d bekle_simdi_ms=%lld kuyruk=%u kredi=%u flowctrl=%s flowctrl_on=%u flowctrl_off=%u flowctrl_reset=%u kredi_guncelleme=%u bekle_uyku_kisa=%d bekle_uyku_normal=%d bekle_uyku_bos=%d p2_okuma=%d p2_tx_kisa=%d\n",
		READ_ONCE(kk_m3b_p2), atomic_read(&kk_txb_bolum), (long long)atomic64_read(&kk_txb_ms_top),
		atomic_read(&kk_txb_ms_azami), atomic_read(&kk_txb_uzun), bas ? (long long)ktime_ms_delta(ktime_get(), bas) : 0LL,
		READ_ONCE(kk_txb_kuyruk), hcc->hcc_transer_info.tx_flow_ctrl.uc_hipriority_cnt,
		hcc->hcc_transer_info.tx_flow_ctrl.flowctrl_flag == D2H_MSG_FLOWCTRL_ON ? "on" : "off",
		hcc->hcc_transer_info.tx_flow_ctrl.flowctrl_on_count, hcc->hcc_transer_info.tx_flow_ctrl.flowctrl_off_count,
		hcc->hcc_transer_info.tx_flow_ctrl.flowctrl_reset_count, hcc->hcc_transer_info.tx_flow_ctrl.flowctrl_hipri_update_count,
		atomic_read(&kk_txb_uyku[0]), atomic_read(&kk_txb_uyku[1]), atomic_read(&kk_txb_uyku[2]), atomic_read(&kk_txb_p2), atomic_read(&kk_txb_p2tx));
	n--;	/* satir sonunu kaldir, kuyruk ozetini ekle */
	b[n++] = ' ';
	n += kk_hcc_kuyruk_yaz(hcc, b + n, PAGE_SIZE - n - 2);
	n += kk_wal_kuyruk_yaz(b + n, PAGE_SIZE - n - 2);
	b[n++] = '\n';
	b[n] = 0;
	return n;
}
static struct kobj_attribute kk_tx_attr = __ATTR_RO(tx);
#ifdef CONFIG_KK_HI1102_M3C
extern atomic_t kk_m3c_baglan_istek, kk_m3c_baglan_red, kk_m3c_ayril_istek;
static ssize_t m3c_durum_show(struct kobject *k, struct kobj_attribute *a, char *b)
{
	int n = scnprintf(b, PAGE_SIZE, "m3c_izin=%d m3c_liste_disi=%d kayit=%d baglan_istek=%d baglan_red=%d ayril_istek=%d ",
		atomic_read(&kk_m3c_izin), atomic_read(&kk_m3c_disi), kk_m3c_kayit, atomic_read(&kk_m3c_baglan_istek),
		atomic_read(&kk_m3c_baglan_red), atomic_read(&kk_m3c_ayril_istek));

	n += kk_m3c_sayac_yaz(b + n, PAGE_SIZE - n - 2);
	b[n++] = '\n';
	b[n] = 0;
	return n;
}
static struct kobj_attribute kk_m3c_durum_attr = __ATTR_RO(m3c_durum);
#endif
extern int kk_frw_timer_durum_yaz(char *b, int boy);
static ssize_t frw_timer_show(struct kobject *k, struct kobj_attribute *a, char *b)
{
	return kk_frw_timer_durum_yaz(b, PAGE_SIZE);
}
static struct kobj_attribute kk_frw_timer_attr = __ATTR_RO(frw_timer);

#ifdef CONFIG_KK_BT_KAPI
/*
 * G153-B (onayli BT-ONAY-TABLOSU M1-M2): YALNIZ H2D_MSG_RESET_BCPU (7) ve
 * H2D_MSG_PM_BCPU_OFF (12) icin kontrollu SDIO H2D kapisi.
 * Port'un oal_sdio_send_msg() yolu (kk_m3b_msg_red) baska her cagri icin kapali kalir.
 * Hata veya zaman asiminda kk_m3b_dur() CAGRILMAZ (Wi-Fi etkilenmez).
 */
extern int kk_bt_kapi_hazir(void);
static DEFINE_MUTEX(kk_bcpu_kilit);
static int kk_bcpu_acik;
static int kk_bcpu_son_rc;
static atomic_t kk_bcpu_ac_n = ATOMIC_INIT(0), kk_bcpu_ac_ack = ATOMIC_INIT(0), kk_bcpu_ac_hata = ATOMIC_INIT(0);
static atomic_t kk_bcpu_kapa_n = ATOMIC_INIT(0), kk_bcpu_kapa_ack = ATOMIC_INIT(0), kk_bcpu_kapa_hata = ATOMIC_INIT(0);

static int kk_m3b_bcpu_komut(int ac)
{
	struct oal_sdio *hi_sdio;
	struct wlan_pm_s *pm;
	unsigned int msg = ac ? H2D_MSG_RESET_BCPU : H2D_MSG_PM_BCPU_OFF;
	struct completion *comp;
	int ret = 0;
	unsigned long kalan;

	if (kk_asama != 3 || kk_m3b_durdu())
		return -EAGAIN;
	if (ac && !kk_bt_kapi_hazir()) {
		pr_warn("kk: m3b: bcpu ac RED: kk-bt-kapi (UART4) hazir degil\n");
		return -ENODEV;
	}
	hi_sdio = oal_get_sdio_default_handler();
	pm = wlan_pm_get_drv();
	if (!hi_sdio || !hi_sdio->func || !pm)
		return -ENODEV;

	comp = ac ? &pm->st_open_bcpu_done : &pm->st_close_bcpu_done;
	reinit_completion(comp);

	if (ac)
		atomic_inc(&kk_bcpu_ac_n);
	else
		atomic_inc(&kk_bcpu_kapa_n);

	sdio_claim_host(hi_sdio->func);
	oal_sdio_writel(hi_sdio->func, 1U << msg, HISDIO_REG_FUNC1_WRITE_MSG, &ret);
	sdio_release_host(hi_sdio->func);
	if (ret) {
		pr_err("kk: m3b: bcpu %s: H2D msg %u yazma hatasi (%d)\n",
		       ac ? "ac" : "kapa", msg, ret);
		if (ac)
			atomic_inc(&kk_bcpu_ac_hata);
		else
			atomic_inc(&kk_bcpu_kapa_hata);
		kk_bcpu_son_rc = ret;
		return ret;
	}

	/* Yoklama is parcacigini uyandir ki D2H ACK gecikmeden okunsun */
	atomic_set(&kk_kes_bekleyen, 1);
	wake_up(&kk_kes_wq);

	kalan = wait_for_completion_timeout(comp, msecs_to_jiffies(1000));
	if (!kalan) {
		pr_warn("kk: m3b: bcpu %s: H2D msg %u -> D2H ACK zaman asimi (1000 ms; Wi-Fi surer)\n",
			ac ? "ac" : "kapa", msg);
		if (ac)
			atomic_inc(&kk_bcpu_ac_hata);
		else
			atomic_inc(&kk_bcpu_kapa_hata);
		kk_bcpu_son_rc = -ETIMEDOUT;
		return -ETIMEDOUT;
	}

	if (ac) {
		atomic_inc(&kk_bcpu_ac_ack);
		kk_bcpu_acik = 1;
	} else {
		atomic_inc(&kk_bcpu_kapa_ack);
		kk_bcpu_acik = 0;
	}
	kk_bcpu_son_rc = 0;
	pr_info("kk: m3b: bcpu %s TAMAM (H2D %u -> D2H ACK %u, %u ms)\n",
		ac ? "ac" : "kapa", msg,
		ac ? D2H_MSG_OPEN_BCPU_ACK : D2H_MSG_CLOSE_BCPU_ACK,
		1000u - jiffies_to_msecs(kalan));
	return 0;
}

static ssize_t bcpu_show(struct kobject *k, struct kobj_attribute *a, char *b)
{
	int acik, rc;

	mutex_lock(&kk_bcpu_kilit);
	acik = kk_bcpu_acik;
	rc = kk_bcpu_son_rc;
	mutex_unlock(&kk_bcpu_kilit);
	return sysfs_emit(b, "acik=%d bt_kapi=%d ac_n=%d ac_ack=%d ac_hata=%d kapa_n=%d kapa_ack=%d kapa_hata=%d son_rc=%d\n",
			  acik, kk_bt_kapi_hazir(),
			  atomic_read(&kk_bcpu_ac_n), atomic_read(&kk_bcpu_ac_ack), atomic_read(&kk_bcpu_ac_hata),
			  atomic_read(&kk_bcpu_kapa_n), atomic_read(&kk_bcpu_kapa_ack), atomic_read(&kk_bcpu_kapa_hata),
			  rc);
}

static ssize_t bcpu_store(struct kobject *k, struct kobj_attribute *a, const char *buf, size_t len)
{
	int r;

	if (sysfs_streq(buf, "ac")) {
		mutex_lock(&kk_bcpu_kilit);
		r = kk_m3b_bcpu_komut(1);
		mutex_unlock(&kk_bcpu_kilit);
		return r ? r : len;
	}
	if (sysfs_streq(buf, "kapa")) {
		mutex_lock(&kk_bcpu_kilit);
		r = kk_m3b_bcpu_komut(0);
		mutex_unlock(&kk_bcpu_kilit);
		return r ? r : len;
	}
	return -EINVAL;
}
static struct kobj_attribute kk_bcpu_attr = __ATTR_RW(bcpu);
#endif
static struct kobj_attribute kk_durum_attr = __ATTR_RO(durum);

static int __init kk_m3b_sysfs(void)
{
	struct kobject *k = kobject_create_and_add("kk_m3b", kernel_kobj);

	if (!k || sysfs_create_file(k, &kk_durum_attr.attr))
		pr_warn("kk: m3b: sysfs yok\n");
	if (k && sysfs_create_file(k, &kk_tx_engel_attr.attr))
		pr_warn("kk: m3b: tx_engel sysfs yok\n");
	if (k && sysfs_create_file(k, &kk_hiz_attr.attr))
		pr_warn("kk: m3b: hiz sysfs yok\n");
	if (k && sysfs_create_file(k, &kk_tx_attr.attr))
		pr_warn("kk: m3b: tx sysfs yok\n");
	if (k && sysfs_create_file(k, &kk_aogpio_attr.attr))
		pr_warn("kk: m3b: aogpio sysfs yok\n");
	if (k && sysfs_create_file(k, &kk_kesme_attr.attr))
		pr_warn("kk: m3b: kesme sysfs yok\n");
	if (k && sysfs_create_file(k, &kk_frw_timer_attr.attr))
		pr_warn("kk: m3b: frw_timer sysfs yok\n");
#ifdef CONFIG_KK_BT_KAPI
	if (k && sysfs_create_file(k, &kk_bcpu_attr.attr))
		pr_warn("kk: m3b: bcpu sysfs yok\n");
#endif
#ifdef CONFIG_KK_HI1102_M3C
	if (k && sysfs_create_file(k, &kk_m3c_durum_attr.attr))
		pr_warn("kk: m3c: sysfs yok\n");
	pr_info("kk: m3c: G57: connect/disconnect/anahtar op'lari kayitli; veri L3 suzgeci; liste disi RED+DUR (kayit kipi %d); durum /sys/kernel/kk_m3b/m3c_durum\n", kk_m3c_kayit);
#endif
	pr_info("kk: m3b: hazir (acilista SDIO erisimi 0; port init'leri acilista CAGRILMAZ); durum /sys/kernel/kk_m3b/durum\n");
	return 0;
}
late_initcall(kk_m3b_sysfs);
