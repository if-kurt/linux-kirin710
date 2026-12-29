// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G111 M-A4a (plan onaylı, kural 21): AP side of three ICC channels after modem VERIFY, driven step by step
 * from /sys/kernel/kk_tz/icc ("kur", "rfile", "oku"; reading it gives the state).
 *   kur:   4.9 icc_channel_init (icc_core.c:615-617): send FIFO header of DRV, RFILE, GUOM4 <- 0 (5 words), size <- DT
 *          size, magic <- SIGN (W4); then 4.9 handle_channel_recv (:459-461): receive magic SIGN -> UNSIGN (W5).
 *          NV is not touched.
 *   rfile: every queued RFILE request is answered with the 4.9 failure cnf (ret = -1; kk-tz-icc-karar.h), through the
 *          4.9 fifo_put_with_header layout, then the send write index, the receive read index, and one IPC pulse
 *          0xFF011410 <- 1 << 31 (4.9 bsp_ipc_int_send, ipc_balong.c:249), at most once a second. No file is served.
 *   oku:   GUOM4 and DRV: queued packets are copied (binary files icc_guom4 / icc_drv) and the read index advanced.
 *          Nothing is sent on them.
 * Every write goes through kk_icc_yaz(): allow list by class and address (kk_icc_izin), read back (not the IPC RAW
 * register, which 4.9 never reads), logged; a refused write or a read-back mismatch stops every further write.
 * No hwspinlock in 4.9 ICC (only local spinlocks, icc_core.c:350, 402); single producer / single consumer rings with
 * mb() before the index store (icc_core.c:108-109) — same order here.
 */
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include <linux/vmalloc.h>
#ifdef CONFIG_KK_MODEM_M5A2
#include <linux/workqueue.h>
#endif
#include "kk-tz-baslat.h"
#include "kk-tz-icc-karar.h"

#define KK_ICC_KAYIT	128
#define KK_ICC_ISTEK	16
#define KK_ICC_GUOM4_KOPYA	0x10000
#define KK_ICC_DRV_KOPYA	0x1000
#define KK_ICC_FIRTINA	100	/* RFILE requests per minute */
#ifdef CONFIG_KK_MODEM_RFILE_RAM
#define KK_ICC_FIRTINA_RAM	600	/* RAM-RFILE open/read/close ops per minute */
#endif
#define KK_ICC_NOGEC	0xffffffffu

struct kk_icc_yazma { u32 adr, deger, geri; u8 sinif; };

static DEFINE_MUTEX(kk_icc_kilit);
static struct {
	bool kuruldu, dur;
	char neden[96];
	void __iomem *al[KK_ICC_N], *gon[KK_ICC_N], *ipc;
	struct kk_icc_yazma kayit[KK_ICC_KAYIT];
	u32 n_yaz;
	u32 istek, cnf, yanitsiz, op[18], darbe, darbe_ertelendi;
	unsigned long son_darbe, dk_bas;
	u32 dk_say;
	char istekler[KK_ICC_ISTEK][100];
	u32 n_istek;
	u8 *guom4, *drv;
	u32 guom4_n, drv_n, guom4_paket, drv_paket, guom4_atlanan, drv_atlanan, oku_say;
	/* G112 b aşaması */
	u32 onoff_soru, onoff_yanit, surum_gonder, mod_gonder, c_gonder;
#ifdef CONFIG_KK_MODEM_M5A
	u32 m5a_txoff, m5a_mini, m5a_ant, m5a_temp;
#endif
#ifdef CONFIG_KK_MODEM_M5A2
	u32 m5a2_full, m5a2_sysinfo, m5a2_oluadam;
#endif
#ifdef CONFIG_KK_MODEM_RFILE_RAM
	u8 *rfile_al;
	u32 rfile_al_n, rfile_ram_al, rfile_ram_cnf, rfile_ram_darbe;
#endif
#ifdef CONFIG_KK_MODEM_M5B
	u32 m5b_syscfg, m5b_attach, m5b_orig, m5b_end;
#endif
} g;

static void kk_icc_durdur(const char *neden, u32 adr)
{
	if (!g.dur)
		scnprintf(g.neden, sizeof(g.neden), "%s @%08x", neden, adr);
	g.dur = true;
	pr_info("kk: icc: DUR: %s @%08x\n", neden, adr);
}

/* the only write path */
static int kk_icc_yaz(void __iomem *b, u32 adr, u32 deger, int sinif)
{
	u32 geri;
	struct kk_icc_yazma *y;

	if (g.dur)
		return -EPERM;
	if (kk_icc_izin(adr, deger, sinif) != sinif) {
		kk_icc_durdur("izin disi yazma", adr);
		return -EPERM;
	}
	writel(deger, b);
	geri = sinif == KK_ICC_DARBE ? KK_ICC_NOGEC : readl(b);
	y = &g.kayit[g.n_yaz % KK_ICC_KAYIT];
	y->adr = adr;
	y->deger = deger;
	y->geri = geri;
	y->sinif = (u8)sinif;
	g.n_yaz++;
	if (sinif != KK_ICC_DARBE && geri != deger) {
		kk_icc_durdur("geri okuma tutmadi", adr);
		return -EIO;
	}
	return 0;
}

static int kk_icc_esle(void)
{
	unsigned int i;

	for (i = 0; i < KK_ICC_N; i++) {
		if (!g.al[i])
			g.al[i] = ioremap_wc(kk_icc_kanallar[i].al, KK_ICC_BASLIK + kk_icc_kanallar[i].boy);
		if (!g.gon[i])
			g.gon[i] = ioremap_wc(kk_icc_kanallar[i].gon, KK_ICC_BASLIK + kk_icc_kanallar[i].boy);
		if (!g.al[i] || !g.gon[i])
			return -ENOMEM;
	}
	if (!g.ipc)
		g.ipc = ioremap(KK_ICC_IPC_RAW_CCORE & ~0xfffu, 0x1000);
	if (!g.guom4)
		g.guom4 = kzalloc(KK_ICC_GUOM4_KOPYA, GFP_KERNEL);
	if (!g.drv)
		g.drv = kzalloc(KK_ICC_DRV_KOPYA, GFP_KERNEL);
#ifdef CONFIG_KK_MODEM_RFILE_RAM
	if (!g.rfile_al)
		g.rfile_al = kzalloc(0x1000u, GFP_KERNEL);
	return (g.ipc && g.guom4 && g.drv && g.rfile_al) ? 0 : -ENOMEM;
#else
	return (g.ipc && g.guom4 && g.drv) ? 0 : -ENOMEM;
#endif
}

static int kk_icc_kur(void)
{
	const struct kk_icc_kanal *k;
	unsigned int i, w;
	int e;

	if (g.kuruldu)
		return -EALREADY;
	e = kk_icc_esle();
	if (e)
		return e;
	for (i = 0; i < KK_ICC_N; i++) {		/* W4 */
		k = &kk_icc_kanallar[i];
		for (w = 0; w < 5; w++) {
			e = kk_icc_yaz(g.gon[i] + 4 * w, k->gon + 4 * w, 0, KK_ICC_W4);
			if (e)
				return e;
		}
		e = kk_icc_yaz(g.gon[i] + 4, k->gon + 4, k->boy, KK_ICC_W4);
		mb();
		if (!e)
			e = kk_icc_yaz(g.gon[i], k->gon, KK_ICC_SIGN, KK_ICC_W4);
		if (e)
			return e;
	}
	for (i = 0; i < KK_ICC_N; i++) {		/* W5 */
		k = &kk_icc_kanallar[i];
		if (readl(g.al[i]) != KK_ICC_SIGN || readl(g.al[i] + 4) != k->boy)
			continue;			/* CCPU side not set up: left alone (shown in durum) */
		e = kk_icc_yaz(g.al[i], k->al, KK_ICC_UNSIGN, KK_ICC_W5);
		if (e)
			return e;
	}
	g.kuruldu = true;
	g.dk_bas = jiffies;
	return 0;
}

static void kk_icc_darbe(void)
{
	if (g.son_darbe && time_before(jiffies, g.son_darbe + HZ)) {
		g.darbe_ertelendi++;
		return;
	}
	mb();
	if (!kk_icc_yaz(g.ipc + (KK_ICC_IPC_RAW_CCORE & 0xfffu), KK_ICC_IPC_RAW_CCORE, KK_ICC_IPC_DEGER, KK_ICC_DARBE)) {
		g.darbe++;
		g.son_darbe = jiffies;
	}
}

/* request log line: op + path (masked) */
static void kk_icc_istek_yaz(const u8 *p, u32 n, u32 len)
{
	char *s = g.istekler[g.n_istek % KK_ICC_ISTEK], yol[72];
	u32 op = n >= 4 ? p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24 : 0xff;
	u32 bas = op == 0 ? 20 : (op == 8 || op == 14) ? 16 : (op == 7 || op == 9 || op == 10 || op == 13) ? 12 : 0;
	u32 i, j = 0;

	yol[0] = 0;
	if (bas && n > bas) {
		for (i = bas; i < n && p[i] && j < sizeof(yol) - 1; i++)
			yol[j++] = (p[i] >= 0x20 && p[i] < 0x7f) ? p[i] : '?';
		yol[j] = 0;
		kk_icc_maskele(yol);
	}
	scnprintf(s, sizeof(g.istekler[0]), "#%u op=%u len=%u %s", g.istek, op, len, yol);
	g.n_istek++;
}

static int kk_icc_yeniden_kurulum(void);

static int kk_icc_rfile(void)
{
	const struct kk_icc_kanal *k = &kk_icc_kanallar[1];
	u32 size = k->boy, rw, rr, sw, sr, yeni_r, yeni_w, h[8], yn, cl, top = 0, i, op;
	u8 *al_kopya, *gon_kopya, yuk[128], cnf[KK_ICC_RFILE_CNF], ph[KK_ICC_PAKET];
	int e = 0, r;

	if (!g.kuruldu || g.dur)
		return -EPERM;
	if (kk_icc_yeniden_kurulum())
		return -EIO;
	/* send magic: our SIGN, or UNSIGN once the CCPU accepted it (its handle_channel_recv, icc_core.c:459-461) */
	if (readl(g.al[1]) != KK_ICC_UNSIGN || readl(g.al[1] + 4) != size ||
	    (readl(g.gon[1]) != KK_ICC_SIGN && readl(g.gon[1]) != KK_ICC_UNSIGN))
		return -EPROTO;
	al_kopya = kmalloc(size, GFP_KERNEL);
	gon_kopya = kmalloc(size, GFP_KERNEL);
	if (!al_kopya || !gon_kopya) {
		e = -ENOMEM;
		goto son;
	}
	rw = readl(g.al[1] + 8);
	rr = readl(g.al[1] + 12);
	sw = readl(g.gon[1] + 8);
	sr = readl(g.gon[1] + 12);
	if (rw >= size || rr >= size || sw >= size || sr >= size || (sw & 3)) {
		e = -EPROTO;
		goto son;
	}
	rmb();
	memcpy_fromio(al_kopya, g.al[1] + KK_ICC_BASLIK, size);
	memcpy_fromio(gon_kopya, g.gon[1] + KK_ICC_BASLIK, size);
	yeni_r = rr;
	yeni_w = sw;
	if (time_after(jiffies, g.dk_bas + 60 * HZ)) {
		g.dk_bas = jiffies;
		g.dk_say = 0;
	}
	while ((r = kk_icc_paket_al(al_kopya, size, rw, yeni_r, k->id, h, yuk, sizeof(yuk), &yn, &yeni_r)) == 0) {
		g.istek++;
		g.dk_say++;
		op = yn >= 4 ? yuk[0] | yuk[1] << 8 | yuk[2] << 16 | (u32)yuk[3] << 24 : 0xff;
		if (op < 18)
			g.op[op]++;
		kk_icc_istek_yaz(yuk, yn, h[1]);
		if (g.dk_say > KK_ICC_FIRTINA) {
			kk_icc_durdur("RFILE firtinasi (dakikada > 100 istek)", k->al);
			break;
		}
		cl = kk_icc_rfile_cnf(yuk, yn, cnf);
		if (!cl) {
			g.yanitsiz++;
			continue;
		}
		if (KK_ICC_PAKET + cl >= kk_icc_bos(size, yeni_w, sr)) {
			g.yanitsiz++;			/* send FIFO full (4.9 condition, icc_core.c:351) */
			continue;
		}
		kk_icc_gon_baslik(ph, k->id, cl);
		yeni_w = kk_icc_koy(gon_kopya, size, yeni_w, sr, ph, KK_ICC_PAKET, cnf, cl);
		top += KK_ICC_PAKET + cl;
		g.cnf++;
	}
	if (r == -2)
		kk_icc_durdur("RFILE paket basligi bozuk", k->al + 12);
	/* data words from the old write index, then the indices (4.9 order: data, mb, write index) */
	for (i = 0; !g.dur && i < top; i += 4) {
		u32 o = (sw + i) % size, v;

		v = gon_kopya[o] | gon_kopya[o + 1] << 8 | gon_kopya[o + 2] << 16 | (u32)gon_kopya[o + 3] << 24;
		e = kk_icc_yaz(g.gon[1] + KK_ICC_BASLIK + o, k->gon + KK_ICC_BASLIK + o, v, KK_ICC_VERI);
		if (e)
			goto son;
	}
	mb();
	if (top && !g.dur)
		e = kk_icc_yaz(g.gon[1] + 8, k->gon + 8, yeni_w, KK_ICC_YAZMA);
	if (!e && yeni_r != rr && !g.dur)
		e = kk_icc_yaz(g.al[1] + 12, k->al + 12, yeni_r, KK_ICC_OKUMA);
	if (!e && (top || g.darbe_ertelendi) && !g.dur)
		kk_icc_darbe();
son:
	kfree(al_kopya);
	kfree(gon_kopya);
	return g.dur ? -EIO : e;
}

/* copy queued packets of DRV (0) or GUOM4 (2) and advance the read index */
static int kk_icc_oku_kanal(unsigned int i, u8 *kopya, u32 cap, u32 *kopya_n, u32 *paket, u32 *atlanan)
{
	const struct kk_icc_kanal *k = &kk_icc_kanallar[i];
	u32 size = k->boy, w, r, yeni, h[8], yn, n = 0;
	u8 *halka, yuk12[12];
	int rc;

	*kopya_n = 0;
	if (readl(g.al[i]) != KK_ICC_UNSIGN || readl(g.al[i] + 4) != size)
		return 0;
	w = readl(g.al[i] + 8);
	r = readl(g.al[i] + 12);
	if (w >= size || r >= size)
		return -EPROTO;
	if (w == r)
		return 0;
	halka = vmalloc(size);
	if (!halka)
		return -ENOMEM;
	rmb();
	memcpy_fromio(halka, g.al[i] + KK_ICC_BASLIK, size);
	yeni = r;
	while ((rc = kk_icc_paket_al(halka, size, w, yeni, k->id, h, yuk12, sizeof(yuk12), &yn, &yeni)) == 0) {
		(*paket)++;
		if (k->id == 0 && kk_icc_onoff_soru(h[0] & 0xffff, yuk12, h[1]))
			g.onoff_soru++;		/* G112: CCPU asks the start mode */
	}
	if (rc == -2) {
		vfree(halka);
		kk_icc_durdur("paket basligi bozuk", k->al + 12);
		return -EIO;
	}
	n = kk_icc_okunacak(size, yeni, r);	/* bytes of the whole packets from r to yeni */
	if (n > cap) {
		*atlanan += n - cap;
		kk_icc_halka_al(halka, size, r, kopya, cap);
		*kopya_n = cap;
	} else {
		kk_icc_halka_al(halka, size, r, kopya, n);
		*kopya_n = n;
	}
	vfree(halka);
	mb();
	if (yeni != r)
		return kk_icc_yaz(g.al[i] + 12, k->al + 12, yeni, KK_ICC_OKUMA);
	return 0;
}

/* G112: a receive header back at SIGN after kur = the CCPU set its side up again (restart trace) -> stop */
static int kk_icc_yeniden_kurulum(void)
{
	unsigned int i;

	for (i = 0; i < KK_ICC_N; i++)
		if (readl(g.al[i]) == KK_ICC_SIGN) {
			kk_icc_durdur("CCPU alim basligini yeniden kurdu (yeniden baslama izi)", kk_icc_kanallar[i].al);
			return -EIO;
		}
	return 0;
}

/*
 * G112: send one allow-listed payload on DRV (0) or GUOM4 (2): packet header + payload through the 4.9
 * fifo_put_with_header layout, then the write index and one IPC pulse (same rules as the RFILE reply).
 */
static int kk_icc_gonder(unsigned int i, u32 func, const u8 *d, u32 dl)
{
	const struct kk_icc_kanal *k = &kk_icc_kanallar[i];
	u32 size = k->boy, sw, sr, yeni_w, top = KK_ICC_PAKET + dl, j;
	u8 *golge, ph[KK_ICC_PAKET];
	int e = 0;

	if (!g.kuruldu || g.dur)
		return -EPERM;
	if (!kk_icc_gonder_izin(k->id, func, d, dl)) {
		kk_icc_durdur("beyaz liste disi gonderim", k->gon);
		return -EPERM;
	}
	if (readl(g.gon[i] + 4) != size || (readl(g.gon[i]) != KK_ICC_SIGN && readl(g.gon[i]) != KK_ICC_UNSIGN))
		return -EPROTO;
	sw = readl(g.gon[i] + 8);
	sr = readl(g.gon[i] + 12);
	if (sw >= size || sr >= size || (sw & 3) || (top & 3))
		return -EPROTO;
	if (top >= kk_icc_bos(size, sw, sr))
		return -ENOSPC;			/* 4.9 condition, icc_core.c:351 */
	golge = vzalloc(size);
	if (!golge)
		return -ENOMEM;
	kk_icc_gon_baslik_f(ph, k->id, func, dl);
	yeni_w = kk_icc_koy(golge, size, sw, sr, ph, KK_ICC_PAKET, d, dl);
	for (j = 0; j < top; j += 4) {
		u32 o = (sw + j) % size;

		e = kk_icc_yaz(g.gon[i] + KK_ICC_BASLIK + o, k->gon + KK_ICC_BASLIK + o, kk_icc_oku32(golge + o), KK_ICC_VERI);
		if (e)
			break;
	}
	vfree(golge);
	mb();
	if (!e)
		e = kk_icc_yaz(g.gon[i] + 8, k->gon + 8, yeni_w, KK_ICC_YAZMA);
	if (!e)
		kk_icc_darbe();
	return e ? e : (g.dur ? -EIO : 0);
}

static int kk_icc_onoff(void)
{
	u8 d[4];

	if (!g.onoff_soru || g.onoff_yanit >= g.onoff_soru)
		return -EAGAIN;			/* only an answer to a question that came */
	if (kk_icc_gonder(0, KK_ICC_ONOFF_FUNC, d, kk_icc_onoff_yanit(d)))
		return -EIO;
	g.onoff_yanit++;
	return 0;
}

static int kk_icc_vos(bool mod)
{
	u8 m[KK_ICC_VOS_BOY];
	int e;

	if (mod && !g.surum_gonder)
		return -EAGAIN;
	e = kk_icc_gonder(2, 0, m, mod ? kk_icc_vos_mod(m) : kk_icc_vos_surum(m));
	if (!e) {
		if (mod)
			g.mod_gonder++;
		else
			g.surum_gonder++;
	}
	return e;
}

/* G113 c aşaması: one allow-listed read-only query, only after the version query was sent */
static int kk_icc_c(const char *buf)
{
	u8 m[KK_ICC_VOS_MAX];
	u32 n;
	int e;

	if (!g.surum_gonder)
		return -EAGAIN;
	if (sysfs_streq(buf, "sinyal"))
		n = kk_icc_vos_sinyal(m);
	else if (sysfs_streq(buf, "kayit"))
		n = kk_icc_vos_kayit(m);
	else
		n = kk_icc_vos_pin(m);
	e = kk_icc_gonder(2, 0, m, n);
	if (!e)
		g.c_gonder++;
	return e;
}

#ifdef CONFIG_KK_MODEM_M5A2
#ifdef CONFIG_KK_MODEM_M5B
#define KK_M5A2_OLUADAM_MS	600000u	/* 10 min deadman -> automatic MINI(0) */
#else
#define KK_M5A2_OLUADAM_MS	120000u	/* 120s deadman -> automatic MINI(0) */
#endif

static void kk_icc_m5a2_oluadam_fn(struct work_struct *w)
{
	u8 m[KK_ICC_VOS_MAX];
	int e;

	mutex_lock(&kk_icc_kilit);
	if (g.kuruldu && !g.dur && g.surum_gonder) {
		e = kk_icc_gonder(2, 0, m, kk_icc_vos_mini(m));
		if (!e)
			g.m5a_mini++;
		g.m5a2_oluadam++;
		pr_warn("kk: icc: m5a2 120s olu-adam doldu -> MINI (e=%d)\n", e);
	}
	mutex_unlock(&kk_icc_kilit);
}

static DECLARE_DELAYED_WORK(kk_icc_m5a2_dw, kk_icc_m5a2_oluadam_fn);
#endif

#ifdef CONFIG_KK_MODEM_M5A
/* G172 M-5a: zero-TX mode (TXOFF=2 / MINI=0) + ANTSTATE (0x1006) + CHIPTEMP (0x0098) */
static int kk_icc_m5a(const char *buf)
{
	u8 m[KK_ICC_VOS_MAX];
	u32 n;
	int e;

	if (!g.surum_gonder)
		return -EAGAIN;
	if (sysfs_streq(buf, "txoff")) {
		n = kk_icc_vos_txoff(m);
		e = kk_icc_gonder(2, 0, m, n);
		if (!e)
			g.m5a_txoff++;
	} else if (sysfs_streq(buf, "mini")) {
		n = kk_icc_vos_mini(m);
		e = kk_icc_gonder(2, 0, m, n);
		if (!e) {
			g.m5a_mini++;
#ifdef CONFIG_KK_MODEM_M5A2
			cancel_delayed_work(&kk_icc_m5a2_dw);
#endif
		}
	} else if (sysfs_streq(buf, "antstate")) {
		n = kk_icc_vos_antstate(m);
		e = kk_icc_gonder(2, 0, m, n);
		if (!e)
			g.m5a_ant++;
	} else if (sysfs_streq(buf, "chiptemp")) {
		n = kk_icc_vos_chiptemp(m);
		e = kk_icc_gonder(2, 0, m, n);
		if (!e)
			g.m5a_temp++;
#ifdef CONFIG_KK_MODEM_M5A2
	} else if (sysfs_streq(buf, "full")) {
		n = kk_icc_vos_full(m);
		e = kk_icc_gonder(2, 0, m, n);
		if (!e) {
			g.m5a2_full++;
			mod_delayed_work(system_wq, &kk_icc_m5a2_dw,
					 msecs_to_jiffies(KK_M5A2_OLUADAM_MS));
		}
	} else if (sysfs_streq(buf, "sysinfoex")) {
		n = kk_icc_vos_sysinfoex(m);
		e = kk_icc_gonder(2, 0, m, n);
		if (!e)
			g.m5a2_sysinfo++;
#endif
#ifdef CONFIG_KK_MODEM_M5B
	} else if (sysfs_streq(buf, "syscfg_lte")) {
		n = kk_icc_vos_syscfg_lte(m);
		e = kk_icc_gonder(2, 0, m, n);
		if (!e)
			g.m5b_syscfg++;
	} else if (sysfs_streq(buf, "attach")) {
		n = kk_icc_vos_attach(m);
		e = kk_icc_gonder(2, 0, m, n);
		if (!e)
			g.m5b_attach++;
	} else if (sysfs_streq(buf, "call_end")) {
		n = kk_icc_vos_call_end(m);
		e = kk_icc_gonder(2, 0, m, n);
		if (!e)
			g.m5b_end++;
	} else if (!strncmp(buf, "call_orig", 9)) {
		char apn[KK_ICC_APN_MAX + 1];
		const char *p = buf + 9;
		u8 pdp_type = 1u;
		u32 j = 0;

		if (*p == '6') {
			pdp_type = 3u;
			p++;
		}
		if (*p == ' ')
			p++;
		else if (*p != '\0' && *p != '\n')
			return -EINVAL;
		while (*p && *p != '\n' && *p != '\r') {
			if (j >= KK_ICC_APN_MAX)
				return -EINVAL;
			apn[j++] = *p++;
		}
		apn[j] = 0;
		n = kk_icc_vos_call_orig(m, apn, pdp_type);
		if (!n)
			return -EINVAL;
		e = kk_icc_gonder(2, 0, m, n);
		if (!e)
			g.m5b_orig++;
#endif
	} else {
		e = -EINVAL;
	}
	return e;
}
#endif

static int kk_icc_oku(void)
{
	int e;

	if (!g.kuruldu || g.dur)
		return -EPERM;
	if (kk_icc_yeniden_kurulum())
		return -EIO;
	g.oku_say++;
	e = kk_icc_oku_kanal(0, g.drv, KK_ICC_DRV_KOPYA, &g.drv_n, &g.drv_paket, &g.drv_atlanan);
	if (!e)
		e = kk_icc_oku_kanal(2, g.guom4, KK_ICC_GUOM4_KOPYA, &g.guom4_n, &g.guom4_paket, &g.guom4_atlanan);
	return e;
}

ssize_t kk_tz_icc_store(const char *buf, size_t len)
{
	int e;

	mutex_lock(&kk_icc_kilit);
	if (sysfs_streq(buf, "kur"))
		e = kk_icc_kur();
	else if (sysfs_streq(buf, "rfile"))
		e = kk_icc_rfile();
	else if (sysfs_streq(buf, "oku"))
		e = kk_icc_oku();
	else if (sysfs_streq(buf, "onoff"))
		e = kk_icc_onoff();
	else if (sysfs_streq(buf, "surum"))
		e = kk_icc_vos(false);
	else if (sysfs_streq(buf, "mod"))
		e = kk_icc_vos(true);
	else if (sysfs_streq(buf, "sinyal") || sysfs_streq(buf, "kayit") || sysfs_streq(buf, "pin")) {
		e = kk_icc_c(buf);
#if defined(CONFIG_KK_MODEM_M5A2) && defined(CONFIG_KK_MODEM_M5B)
		if (!e && sysfs_streq(buf, "sinyal") && delayed_work_pending(&kk_icc_m5a2_dw))
			mod_delayed_work(system_wq, &kk_icc_m5a2_dw,
					 msecs_to_jiffies(KK_M5A2_OLUADAM_MS));
#endif
	}
#ifdef CONFIG_KK_MODEM_M5A
	else if (sysfs_streq(buf, "txoff") || sysfs_streq(buf, "mini") ||
		 sysfs_streq(buf, "antstate") || sysfs_streq(buf, "chiptemp")
#ifdef CONFIG_KK_MODEM_M5A2
		 || sysfs_streq(buf, "full") || sysfs_streq(buf, "sysinfoex")
#endif
#ifdef CONFIG_KK_MODEM_M5B
		 || sysfs_streq(buf, "syscfg_lte") || sysfs_streq(buf, "attach") ||
		 sysfs_streq(buf, "call_end") || !strncmp(buf, "call_orig", 9)
#endif
		)
		e = kk_icc_m5a(buf);
#endif
	else
		e = -EINVAL;
	mutex_unlock(&kk_icc_kilit);
	return e ? e : (ssize_t)len;
}

ssize_t kk_tz_icc_show(char *buf)
{
	unsigned int i;
	int n = 0;

	mutex_lock(&kk_icc_kilit);
	n += scnprintf(buf + n, PAGE_SIZE - n, "kuruldu=%u dur=%u%s%s yazma=%u darbe=%u ertelenen=%u oku=%u\n", g.kuruldu,
		       g.dur, g.dur ? " neden=" : "", g.dur ? g.neden : "", g.n_yaz, g.darbe, g.darbe_ertelendi, g.oku_say);
	for (i = 0; g.kuruldu && i < KK_ICC_N; i++)
		n += scnprintf(buf + n, PAGE_SIZE - n, "%s al %08x/%x w=%x r=%x | gon %08x/%x w=%x r=%x\n",
			       kk_icc_kanallar[i].ad, readl(g.al[i]), readl(g.al[i] + 4), readl(g.al[i] + 8),
			       readl(g.al[i] + 12), readl(g.gon[i]), readl(g.gon[i] + 4), readl(g.gon[i] + 8),
			       readl(g.gon[i] + 12));
	n += scnprintf(buf + n, PAGE_SIZE - n, "rfile istek=%u cnf=%u yanitsiz=%u dk=%u | op", g.istek, g.cnf, g.yanitsiz,
		       g.dk_say);
	for (i = 0; i < 18; i++)
		if (g.op[i])
			n += scnprintf(buf + n, PAGE_SIZE - n, " %u:%u", i, g.op[i]);
	n += scnprintf(buf + n, PAGE_SIZE - n, "\nonoff soru=%u yanit=%u | surum=%u mod=%u c=%u", g.onoff_soru, g.onoff_yanit,
		       g.surum_gonder, g.mod_gonder, g.c_gonder);
#ifdef CONFIG_KK_MODEM_M5A
	n += scnprintf(buf + n, PAGE_SIZE - n, " | m5a txoff=%u mini=%u ant=%u temp=%u",
		       g.m5a_txoff, g.m5a_mini, g.m5a_ant, g.m5a_temp);
#endif
#ifdef CONFIG_KK_MODEM_M5A2
	n += scnprintf(buf + n, PAGE_SIZE - n, " | m5a2 full=%u sysinfo=%u oluadam=%u",
		       g.m5a2_full, g.m5a2_sysinfo, g.m5a2_oluadam);
#endif
#ifdef CONFIG_KK_MODEM_RFILE_RAM
	n += scnprintf(buf + n, PAGE_SIZE - n, " | rfile_ram al=%u cnf=%u darbe=%u",
		       g.rfile_ram_al, g.rfile_ram_cnf, g.rfile_ram_darbe);
#endif
#ifdef CONFIG_KK_MODEM_M5B
	n += scnprintf(buf + n, PAGE_SIZE - n, " | m5b syscfg=%u attach=%u orig=%u end=%u",
		       g.m5b_syscfg, g.m5b_attach, g.m5b_orig, g.m5b_end);
#endif
	n += scnprintf(buf + n, PAGE_SIZE - n, "\nguom4 paket=%u son_kopya=%u atlanan=%u | drv paket=%u son_kopya=%u atlanan=%u\n",
		       g.guom4_paket, g.guom4_n, g.guom4_atlanan, g.drv_paket, g.drv_n, g.drv_atlanan);
	for (i = g.n_istek > KK_ICC_ISTEK ? g.n_istek - KK_ICC_ISTEK : 0; i < g.n_istek; i++)
		n += scnprintf(buf + n, PAGE_SIZE - n, "  %s\n", g.istekler[i % KK_ICC_ISTEK]);
	mutex_unlock(&kk_icc_kilit);
	return n;
}

/* last writes (newest last) */
ssize_t kk_tz_icc_yazmalar(char *buf)
{
	u32 i, bas;
	int n = 0;

	mutex_lock(&kk_icc_kilit);
	bas = g.n_yaz > 64 ? g.n_yaz - 64 : 0;
	for (i = bas; i < g.n_yaz && n < PAGE_SIZE - 64; i++) {
		struct kk_icc_yazma *y = &g.kayit[i % KK_ICC_KAYIT];

		if (y->geri == KK_ICC_NOGEC)
			n += scnprintf(buf + n, PAGE_SIZE - n, "%u s%u %08x <- %08x geri=-\n", i, y->sinif, y->adr, y->deger);
		else
			n += scnprintf(buf + n, PAGE_SIZE - n, "%u s%u %08x <- %08x geri=%08x\n", i, y->sinif, y->adr, y->deger,
				       y->geri);
	}
	mutex_unlock(&kk_icc_kilit);
	return n;
}

static ssize_t kk_icc_kopya(const u8 *b, u32 n, char *out, loff_t off, size_t count)
{
	ssize_t r;

	mutex_lock(&kk_icc_kilit);
	if (!b || off < 0 || off >= n) {
		mutex_unlock(&kk_icc_kilit);
		return 0;
	}
	r = min_t(size_t, count, n - off);
	memcpy(out, b + off, r);
	mutex_unlock(&kk_icc_kilit);
	return r;
}

static ssize_t icc_guom4_read(struct file *f, struct kobject *k, struct bin_attribute *a, char *buf, loff_t off, size_t c)
{
	return kk_icc_kopya(g.guom4, g.guom4_n, buf, off, c);
}
static ssize_t icc_drv_read(struct file *f, struct kobject *k, struct bin_attribute *a, char *buf, loff_t off, size_t c)
{
	return kk_icc_kopya(g.drv, g.drv_n, buf, off, c);
}
struct bin_attribute kk_tz_icc_guom4_attr = __BIN_ATTR(icc_guom4, 0400, icc_guom4_read, NULL, KK_ICC_GUOM4_KOPYA);
struct bin_attribute kk_tz_icc_drv_attr = __BIN_ATTR(icc_drv, 0400, icc_drv_read, NULL, KK_ICC_DRV_KOPYA);

#ifdef CONFIG_KK_MODEM_RFILE_RAM
/*
 * G176 RAM-RFILE bridge (test image only):
 *  - icc_rfile_al  (0400): on off==0 pops ONE queued RFILE request packet from g.al[1], advances read index via
 *                          kk_icc_yaz(KK_ICC_OKUMA), and returns its raw payload (0 bytes when FIFO empty).
 *  - icc_rfile_cnf (0200): validates one RFILE cnf payload via kk_icc_rfile_cnf_gecerli(), writes it into g.gon[1]
 *                          via 4-byte-aligned kk_icc_yaz(KK_ICC_VERI/YAZMA), and sends an IPC pulse (storm-capped).
 */
static void kk_icc_darbe_rfile(void)
{
	mb();
	if (!kk_icc_yaz(g.ipc + (KK_ICC_IPC_RAW_CCORE & 0xfffu), KK_ICC_IPC_RAW_CCORE, KK_ICC_IPC_DEGER, KK_ICC_DARBE)) {
		g.darbe++;
		g.rfile_ram_darbe++;
		g.son_darbe = jiffies;
	}
}

static ssize_t icc_rfile_al_read(struct file *f, struct kobject *ko, struct bin_attribute *a, char *buf,
				 loff_t off, size_t count)
{
	const struct kk_icc_kanal *k = &kk_icc_kanallar[1];
	u32 size = k->boy, rw, rr, yeni_r, h[8], yn, op;
	u8 *al_kopya;
	ssize_t ret = 0;
	int r, e;

	mutex_lock(&kk_icc_kilit);
	if (off < 0) {
		ret = -EINVAL;
		goto cik;
	}
	if (off > 0) {
		if (!g.rfile_al || off >= g.rfile_al_n) {
			ret = 0;
		} else {
			ret = min_t(size_t, count, g.rfile_al_n - off);
			memcpy(buf, g.rfile_al + off, ret);
		}
		goto cik;
	}
	g.rfile_al_n = 0;
	if (!g.kuruldu || g.dur) {
		ret = -EPERM;
		goto cik;
	}
	if (kk_icc_yeniden_kurulum()) {
		ret = -EIO;
		goto cik;
	}
	if (readl(g.al[1]) != KK_ICC_UNSIGN || readl(g.al[1] + 4) != size ||
	    (readl(g.gon[1]) != KK_ICC_SIGN && readl(g.gon[1]) != KK_ICC_UNSIGN)) {
		ret = -EPROTO;
		goto cik;
	}
	rw = readl(g.al[1] + 8);
	rr = readl(g.al[1] + 12);
	if (rw >= size || rr >= size) {
		ret = -EPROTO;
		goto cik;
	}
	if (rw == rr) {
		ret = 0;
		goto cik;
	}
	al_kopya = kmalloc(size, GFP_KERNEL);
	if (!al_kopya) {
		ret = -ENOMEM;
		goto cik;
	}
	rmb();
	memcpy_fromio(al_kopya, g.al[1] + KK_ICC_BASLIK, size);
	r = kk_icc_paket_al(al_kopya, size, rw, rr, k->id, h, g.rfile_al, KK_ICC_RFILE_MAX_PAY, &yn, &yeni_r);
	kfree(al_kopya);
	if (r == -1) {
		ret = 0;
		goto cik;
	}
	if (r == -2) {
		kk_icc_durdur("RFILE paket basligi bozuk", k->al + 12);
		ret = -EIO;
		goto cik;
	}
	if (time_after(jiffies, g.dk_bas + 60 * HZ)) {
		g.dk_bas = jiffies;
		g.dk_say = 0;
	}
	g.istek++;
	g.dk_say++;
	op = yn >= 4 ? kk_icc_oku32(g.rfile_al) : 0xff;
	if (op < 18)
		g.op[op]++;
	kk_icc_istek_yaz(g.rfile_al, yn, h[1]);
	if (g.dk_say > KK_ICC_FIRTINA_RAM) {
		kk_icc_durdur("RFILE-RAM firtinasi (dakikada > 600 istek)", k->al);
		ret = -EIO;
		goto cik;
	}
	mb();
	e = kk_icc_yaz(g.al[1] + 12, k->al + 12, yeni_r, KK_ICC_OKUMA);
	if (e) {
		ret = e;
		goto cik;
	}
	g.rfile_al_n = yn;
	g.rfile_ram_al++;
	ret = min_t(size_t, count, yn);
	memcpy(buf, g.rfile_al, ret);
cik:
	mutex_unlock(&kk_icc_kilit);
	return ret;
}

static ssize_t icc_rfile_cnf_write(struct file *f, struct kobject *ko, struct bin_attribute *a, char *buf,
				   loff_t off, size_t count)
{
	const struct kk_icc_kanal *k = &kk_icc_kanallar[1];
	u32 size = k->boy, sw, sr, yeni_w, top, w_bas, w_len, i;
	u8 *gon_kopya, ph[KK_ICC_PAKET];
	int e = 0;

	if (off != 0 || !kk_icc_rfile_cnf_gecerli((const u8 *)buf, (u32)count))
		return -EINVAL;
	mutex_lock(&kk_icc_kilit);
	if (!g.kuruldu || g.dur) {
		e = -EPERM;
		goto cik;
	}
	if (kk_icc_yeniden_kurulum()) {
		e = -EIO;
		goto cik;
	}
	if (readl(g.gon[1] + 4) != size ||
	    (readl(g.gon[1]) != KK_ICC_SIGN && readl(g.gon[1]) != KK_ICC_UNSIGN)) {
		e = -EPROTO;
		goto cik;
	}
	sw = readl(g.gon[1] + 8);
	sr = readl(g.gon[1] + 12);
	if (sw >= size || sr >= size) {
		e = -EPROTO;
		goto cik;
	}
	top = KK_ICC_PAKET + (u32)count;
	if (top >= kk_icc_bos(size, sw, sr)) {
		e = -EAGAIN;
		goto cik;
	}
	gon_kopya = kmalloc(size, GFP_KERNEL);
	if (!gon_kopya) {
		e = -ENOMEM;
		goto cik;
	}
	rmb();
	memcpy_fromio(gon_kopya, g.gon[1] + KK_ICC_BASLIK, size);
	kk_icc_gon_baslik(ph, k->id, (u32)count);
	yeni_w = kk_icc_koy(gon_kopya, size, sw, sr, ph, KK_ICC_PAKET, (const u8 *)buf, (u32)count);
	kk_icc_hizali_aralik(sw, top, size, &w_bas, &w_len);
	for (i = 0; !g.dur && i < w_len; i += 4) {
		u32 o = (w_bas + i) % size;

		e = kk_icc_yaz(g.gon[1] + KK_ICC_BASLIK + o, k->gon + KK_ICC_BASLIK + o,
			       kk_icc_oku32(gon_kopya + o), KK_ICC_VERI);
		if (e)
			break;
	}
	kfree(gon_kopya);
	if (!e && !g.dur) {
		mb();
		e = kk_icc_yaz(g.gon[1] + 8, k->gon + 8, yeni_w, KK_ICC_YAZMA);
	}
	if (!e && !g.dur) {
		kk_icc_darbe_rfile();
		g.cnf++;
		g.rfile_ram_cnf++;
	}
cik:
	mutex_unlock(&kk_icc_kilit);
	return e ? e : (ssize_t)count;
}

struct bin_attribute kk_tz_icc_rfile_al_attr = __BIN_ATTR(icc_rfile_al, 0400, icc_rfile_al_read, NULL, 0x1000u);
struct bin_attribute kk_tz_icc_rfile_cnf_attr = __BIN_ATTR(icc_rfile_cnf, 0200, NULL, icc_rfile_cnf_write, 0x1000u);
#endif
