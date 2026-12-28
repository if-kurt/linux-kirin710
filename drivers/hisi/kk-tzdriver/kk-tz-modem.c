// SPDX-License-Identifier: GPL-2.0
/*
 * G105 (M-A2 T0-T4): secboot image loading as the 4.9 modem loader does it (drivers/hisi/modem/drv/loadm/
 * load_image.c, v5.4: bsp_load_modem_images :1044-1133), WITHOUT starting the modem CPU: the 4.9 start is a
 * separate IPC to the MCU after loading (loadm_phone.c:149, bsp_load_notify_ccpu_start) and is not here.
 *
 * Driven from /sys/kernel/kk_tz/secboot, every step in its own kernel thread (no mm, the 4.9 caller identity):
 *   "ac"     T0: InitializeContext + one OpenSession (TEEK_init); the session stays open. On failure only
 *            FinalizeContext. Once per boot.
 *   "yukle"  T1-T4, once per boot, only while the T0 session of this boot is open, in the 4.9 order:
 *            RESET_IMAGE(MODEM) -> nvm mreset (no-op in 4.9: FEATURE_NV_SEC_ON off) -> DSP cold patch (file
 *            absent -> not loaded) -> DSP (VRL, 6 x DATA, VERIFY) -> modem DTB (entry VRL, 1 x DATA, VERIFY) ->
 *            MODEM cold patch (absent) -> MODEM (VRL, 16 x DATA, VERIFY) -> CloseSession + FinalizeContext.
 *            Any refused step, any agent request from the TEE, any unexpected file or address stops the run
 *            (no retry, no skip); the session is then closed as 4.9 does on its error path (TEEK_uninit).
 *   "kapat"  CloseSession + FinalizeContext without loading (if "yukle" is not run after T0).
 * Every physical address handed to the TEE is checked before the call and logged (show).
 * The 1 MB AP buffer is allocated as in 4.9: kmalloc(GFP_KERNEL) at core_initcall (load_image.c:1163-1168).
 * Files come from the modem_fw RAM copy (kk-modem-nv-ah, read-only loop), paths as 4.9 modem_dir_init and
 * get_file_name: /vendor/modem/modem_fw/ first, then /modem_fw/, "sec_" image required. They are opened in the
 * context of the process writing "yukle" (after switch_root a kernel thread's root is not the Debian root) and
 * read in the loader thread with kernel_read, as 4.9 read_file does.
 */
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/fs.h>
#include <linux/kthread.h>
#include <linux/completion.h>
#include <linux/mutex.h>
#include <linux/ktime.h>
#include <linux/sched.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/unaligned.h>
#include <linux/io.h>
#include <linux/mm.h>
#include "teek_client_api.h"
#include "teek_client_id.h"
#include "teek_client_constants.h"
#include "kk-tz-baslat.h"
#include "kk-tz-modem.h"

#define KK_SB_SATIR	128
#define KK_SB_SATIR_N	64

static u8 *kk_sb_tampon;			/* SECBOOT_BUFFER */
static DEFINE_MUTEX(kk_sb_kilit);
static char kk_sb_log[KK_SB_SATIR_N][KK_SB_SATIR];
static unsigned int kk_sb_log_n;
static bool kk_sb_ac_kullanildi, kk_sb_yukle_kullanildi, kk_sb_calisiyor;
static int kk_sb_sonuc = 1;			/* 1 not run, 0 all passed, <0 stopped */
static char kk_sb_dur[128];
static unsigned int kk_sb_komut_n;
static int kk_sb_agt0;

struct kk_sb_imaj {
	u32 tip, run, ddr, boy;
	const char *ad;
};

static struct file *kk_sb_f[3];			/* DSP, DTB, MODEM; opened by the "yukle" writer */
static char kk_sb_yol[3][64];

/* modem_images_root (load_image.c:96-107) entries used here; run/ddr from product_config_drv.h */
static const struct kk_sb_imaj kk_sb_dsp = { KK_SB_DSP, 0x28300000u, 0x600000u, KK_SB_BOY_PHY, "phy.bin" };
static const struct kk_sb_imaj kk_sb_dtb = { KK_SB_DTB, 0x28940000u, 0x80000u, KK_SB_BOY_DT, "modem_dt.img" };
static const struct kk_sb_imaj kk_sb_modem = { KK_SB_MODEM, 0x20000000u, 0x8300000u, KK_SB_BOY_MODEM,
					       "balong_modem.bin" };

static int __init kk_sb_tampon_al(void)
{
	kk_sb_tampon = kmalloc(KK_SB_BUFLEN, GFP_KERNEL);
	if (!kk_sb_tampon)
		pr_err("kk_tz: secboot tamponu ayrilamadi\n");
	return 0;
}
core_initcall(kk_sb_tampon_al);

static __printf(1, 2) void kk_sb_yaz(const char *fmt, ...)
{
	va_list ap;
	char *s;

	if (kk_sb_log_n >= KK_SB_SATIR_N)
		return;
	s = kk_sb_log[kk_sb_log_n++];
	va_start(ap, fmt);
	vscnprintf(s, KK_SB_SATIR, fmt, ap);
	va_end(ap);
	pr_info("kk_tz: sb: %s\n", s);
}

static __printf(1, 2) int kk_sb_durdur(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vscnprintf(kk_sb_dur, sizeof(kk_sb_dur), fmt, ap);
	va_end(ap);
	kk_sb_yaz("DUR: %s", kk_sb_dur);
	return -EIO;
}

static u64 kk_sb_tampon_fiz(void)
{
	return kk_sb_tampon ? (u64)virt_to_phys(kk_sb_tampon) : 0;
}

/* read_file (load_image.c:240-276): kernel_read at an offset, short read = error */
static int kk_sb_oku(struct file *fp, u32 ofs, u32 n, void *buf)
{
	loff_t pos = ofs;
	ssize_t r;

	r = kernel_read(fp, buf, n, &pos);
	if (r != (ssize_t)n)
		return r < 0 ? (int)r : -EIO;
	return 0;
}

static long long kk_sb_boy(struct file *fp)
{
	return i_size_read(file_inode(fp));
}

static bool kk_sb_var(const char *yol)
{
	struct file *fp = filp_open(yol, O_RDONLY, 0);

	if (IS_ERR(fp))
		return false;
	filp_close(fp, NULL);
	return true;
}

/* one TEE command: agent counter before/after, timing, log line; non-zero result or an agent request stops */
static int kk_sb_komut(const char *ne, u32 cmd, TEEC_Operation *op)
{
	u32 sonuc = 0, koken = 0;
	u64 t0 = ktime_get_ns();
	int e, agt;

	e = kk_tz_sb_cagir(cmd, op, &sonuc, &koken);
	agt = atomic_read(&kk_tz_agt_istek);
	kk_sb_komut_n++;
	kk_sb_yaz("%s cmd=%u ret=0x%x koken=%u ms=%llu%s", ne, cmd, sonuc, koken,
		  (ktime_get_ns() - t0) / 1000000, agt != kk_sb_agt0 ? " AGT" : "");
	if (e)
		return kk_sb_durdur("%s: oturum yok (%d)", ne, e);
	if (agt != kk_sb_agt0)
		return kk_sb_durdur("%s: TEE agent istedi (0x%x)", ne, READ_ONCE(kk_tz_agt_son));
	if (sonuc != TEEC_SUCCESS)
		return kk_sb_durdur("%s: ret=0x%x koken=%u", ne, sonuc, koken);
	return 0;
}

/* T1 ccpu_reset (load_image.c:656-682) */
static int kk_sb_t1(void)
{
	TEEC_Operation op;

	memset(&op, 0, sizeof(op));
	op.started = 1;
	op.cancel_flag = 0;
	op.paramTypes = TEEC_PARAM_TYPES(TEEC_VALUE_INPUT, TEEC_NONE, TEEC_NONE, TEEC_NONE);
	op.params[0].value.a = KK_SB_MODEM;
	return kk_sb_komut("T1 RESET_IMAGE(MODEM)", KK_SB_CMD_RESET, &op);
}

/* T2 trans_vrl_to_os (load_image.c:369-399): tmpref, the driver copies it into its mailbox pool */
static int kk_sb_t2(const struct kk_sb_imaj *im)
{
	TEEC_Operation op;
	char ne[40];

	memset(&op, 0, sizeof(op));
	op.started = 1;
	op.cancel_flag = 0;
	op.paramTypes = TEEC_PARAM_TYPES(TEEC_VALUE_INPUT, TEEC_MEMREF_TEMP_INPUT, TEEC_NONE, TEEC_NONE);
	op.params[0].value.a = im->tip;
	op.params[1].tmpref.buffer = kk_sb_tampon;
	op.params[1].tmpref.size = KK_SB_VRL;
	snprintf(ne, sizeof(ne), "T2 VRL img=%u", im->tip);
	return kk_sb_komut(ne, KK_SB_CMD_VRL, &op);
}

/* T3 trans_data_to_os (load_image.c:414-451); every address checked before the call */
static int kk_sb_t3(const struct kk_sb_imaj *im, u32 ofs, u32 n, unsigned int no)
{
	TEEC_Operation op;
	u64 fiz = kk_sb_tampon_fiz();
	u64 hedef = (u64)im->run + ofs;	/* MDDR_FAMA(run_addr) = run_addr */
	char ne[80];
	int d;

	d = kk_sb_adres_denetle(im->run, im->ddr, ofs, n, fiz);
	snprintf(ne, sizeof(ne), "T3 img=%u #%u hedef=[0x%llx,0x%llx) tampon=0x%llx", im->tip, no, hedef,
		 hedef + n, fiz);
	if (d)
		return kk_sb_durdur("%s: adres denetimi %d, GONDERILMEDI", ne, d);
	memset(&op, 0, sizeof(op));	/* 4.9 leaves params[3].value.b uninitialised; here 0 */
	op.started = 1;
	op.cancel_flag = 0;
	op.paramTypes = TEEC_PARAM_TYPES(TEEC_VALUE_INPUT, TEEC_VALUE_INPUT, TEEC_VALUE_INPUT, TEEC_VALUE_INPUT);
	op.params[0].value.a = im->tip;
	op.params[0].value.b = (u32)((u64)im->run & 0xffffffffu);
	op.params[1].value.a = (u32)((u64)im->run >> 32);
	op.params[1].value.b = ofs;
	op.params[2].value.a = (u32)fiz;
	op.params[2].value.b = (u32)(fiz >> 32);
	op.params[3].value.a = n;
	return kk_sb_komut(ne, KK_SB_CMD_VERI, &op);
}

/* T4 verify_soc_image (load_image.c:463-499); bsp_efuse_write_prepare/complete are no-ops in this config */
static int kk_sb_t4(const struct kk_sb_imaj *im)
{
	TEEC_Operation op;
	char ne[48];

	if ((u64)im->run < KK_SB_MODEM_S_BAS || (u64)im->run + im->ddr > KK_SB_MODEM_S_SON)
		return kk_sb_durdur("T4 img=%u run=0x%x modem-s disi, GONDERILMEDI", im->tip, im->run);
	memset(&op, 0, sizeof(op));
	op.started = 1;
	op.cancel_flag = 0;
	op.paramTypes = TEEC_PARAM_TYPES(TEEC_VALUE_INPUT, TEEC_VALUE_INPUT, TEEC_NONE, TEEC_NONE);
	op.params[0].value.a = im->tip;
	op.params[0].value.b = 0;
	op.params[1].value.a = im->run;
	op.params[1].value.b = 0;
	snprintf(ne, sizeof(ne), "T4 VERIFY img=%u run=0x%x", im->tip, im->run);
	return kk_sb_komut(ne, KK_SB_CMD_DOGRULA, &op);
}

/* load_data_to_secos (load_image.c:554-650) */
static int kk_sb_veri(struct file *fp, const char *yol, u32 ofs, u32 boy, const struct kk_sb_imaj *im)
{
	u32 kalan, atla, dosya_ofs = 0, konum = 0, n;
	unsigned int no = 0;
	int e;

	if (ofs) {
		atla = ofs;
		kalan = boy;
	} else {
		long long fb = kk_sb_boy(fp);

		if (fb <= KK_SB_VRL)
			return kk_sb_durdur("%s boy %lld", yol, fb);
		kalan = (u32)fb - KK_SB_VRL;	/* is_sec only */
		atla = KK_SB_VRL;
	}
	if (kalan > im->ddr)
		return kk_sb_durdur("%s: 0x%x > ddr 0x%x", yol, kalan, im->ddr);
	while (kalan) {
		n = kalan > KK_SB_BUFLEN ? KK_SB_BUFLEN : kalan;
		e = kk_sb_oku(fp, atla + dosya_ofs, n, kk_sb_tampon);
		if (e)
			return kk_sb_durdur("%s okuma ofs 0x%x n 0x%x: %d", yol, atla + dosya_ofs, n, e);
		konum = kk_sb_konum(im->tip, im->ddr, kalan, konum);
		e = kk_sb_t3(im, konum + dosya_ofs, n, ++no);
		if (e)
			return e;
		kalan -= n;
		dosya_ofs += n;
	}
	kk_sb_yaz("veri img=%u: %u parca, 0x%x bayt", im->tip, no, dosya_ofs);
	return 0;
}

/* load_image (load_image.c:684-758), is_sec */
static int kk_sb_imaj_yukle(unsigned int i, const struct kk_sb_imaj *im)
{
	struct file *fp = kk_sb_f[i];
	const char *yol = kk_sb_yol[i];
	int e;

	e = kk_sb_oku(fp, 0, KK_SB_VRL, kk_sb_tampon);
	if (e)
		return kk_sb_durdur("%s VRL okuma %d", yol, e);
	e = kk_sb_t2(im);
	if (e)
		return e;
	e = kk_sb_veri(fp, yol, 0, 0, im);
	if (e)
		return e;
	return kk_sb_t4(im);
}

/* load_and_verify_dtb_data (load_image.c:900-1035), is_sec */
static int kk_sb_dtb_yukle(void)
{
	const struct kk_sb_imaj *im = &kk_sb_dtb;
	struct file *fp = kk_sb_f[1];
	const char *yol = kk_sb_yol[1];
	u8 bas[KK_SB_DTB_BASLIK_BOY];
	u8 *g = NULL, *s;
	u32 sayi, i, dtb_boy = 0, vrl_boy = 0, dtb_ofs = 0, vrl_ofs = 0, bul = 0, esit = 0;
	int e;

	e = kk_sb_oku(fp, KK_SB_VRL, sizeof(bas), bas);
	if (e)
		return kk_sb_durdur("DTB baslik okuma %d", e);
	sayi = get_unaligned_le32(bas + 8);
	if (sayi != KK_SB_DTB_GIRIS_SAYI)
		return kk_sb_durdur("DTB giris sayisi %u, beklenen %u", sayi, KK_SB_DTB_GIRIS_SAYI);
	g = kzalloc(sayi * KK_SB_DTB_GIRIS_BOY, GFP_KERNEL);
	if (!g)
		return kk_sb_durdur("DTB giris tablosu bellek");
	e = kk_sb_oku(fp, KK_SB_VRL + KK_SB_DTB_BASLIK_BOY, sayi * KK_SB_DTB_GIRIS_BOY, g);
	if (e) {
		e = kk_sb_durdur("DTB giris tablosu okuma %d", e);
		goto out;
	}
	for (i = 0; i < sayi; i++) {
		s = g + i * KK_SB_DTB_GIRIS_BOY;
		if (!kk_sb_giris_esit(s, KK_SB_MODEM_ID))
			continue;
		if (!esit++) {	/* get_dtb_entry takes the first match */
			bul = i;
			dtb_boy = get_unaligned_le32(s + 8);
			vrl_boy = get_unaligned_le32(s + 12);
			dtb_ofs = get_unaligned_le32(s + 16);
			vrl_ofs = get_unaligned_le32(s + 20);
		}
	}
	kk_sb_yaz("DTB modem_id 0x%08x: eslesen %u, ilk giris %u dtb 0x%x@0x%x vrl 0x%x@0x%x", KK_SB_MODEM_ID, esit,
		  bul, dtb_boy, dtb_ofs, vrl_boy, vrl_ofs);
	if (esit != 1 || bul != KK_SB_DTB_GIRIS || dtb_boy != 0x4800u || vrl_boy != KK_SB_VRL) {
		e = kk_sb_durdur("DTB girisi beklenen degil (masa: tek eslesme, giris %u, dtb 0x4800, vrl 0x1000)",
				 KK_SB_DTB_GIRIS);
		goto out;
	}
	/* vrl_size <= SECBOOT_BUFLEN checked by 4.9; read at VRL_SIZE + vrl_offset, send VRL_SIZE */
	e = kk_sb_oku(fp, KK_SB_VRL + vrl_ofs, vrl_boy, kk_sb_tampon);
	if (e) {
		e = kk_sb_durdur("DTB VRL okuma %d", e);
		goto out;
	}
	e = kk_sb_t2(im);
	if (e)
		goto out;
	e = kk_sb_veri(fp, yol, KK_SB_VRL + dtb_ofs, dtb_boy, im);
	if (e)
		goto out;
	e = kk_sb_t4(im);
out:
	kfree(g);
	return e;
}

/* bsp_load_modem_images (load_image.c:1044-1133) after TEEK_init */
static int kk_sb_sira(void)
{
	int e;

	e = kk_sb_t1();
	if (e)
		return e;
	kk_sb_yaz("nvm mreset: FEATURE_NV_SEC_ON yok, 4.9'da da 0 (bellek yazilmaz)");
	kk_sb_yaz("DSP soguk yama: dosya yok -> NOT_LOAD_PATCH (TEE cagrisi yok)");
	e = kk_sb_imaj_yukle(0, &kk_sb_dsp);
	if (e)
		return e;
	e = kk_sb_dtb_yukle();
	if (e)
		return e;
	kk_sb_yaz("MODEM soguk yama: dosya yok -> NOT_LOAD_PATCH (TEE cagrisi yok)");
	return kk_sb_imaj_yukle(2, &kk_sb_modem);
}

static void kk_sb_dosyalari_kapat(void)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(kk_sb_f); i++) {
		if (kk_sb_f[i])
			filp_close(kk_sb_f[i], NULL);
		kk_sb_f[i] = NULL;
	}
}

/*
 * Writer context ("yukle"): modem_dir_init + get_file_name + cold patch presence, files opened and their
 * sizes checked against the desk table. Nothing goes to the TEE here.
 */
static int kk_sb_dosyalari_ac(void)
{
	static const char * const yama[] = { "/patch_hw/modem_fw/sec_phy.bin.p",
					     "/patch_hw/modem_fw/sec_balong_modem.bin.p" };
	const struct kk_sb_imaj *im[3] = { &kk_sb_dsp, &kk_sb_dtb, &kk_sb_modem };
	const char *dizin;
	long long b;
	unsigned int i;

	if (kk_sb_var("/vendor/modem/modem_fw/sec_balong_modem.bin"))
		dizin = "/vendor/modem/modem_fw/";
	else if (kk_sb_var("/modem_fw/sec_balong_modem.bin"))
		dizin = "/modem_fw/";
	else
		return kk_sb_durdur("modem_fw dizini yok (kk-modem-nv-ah kur?)");
	kk_sb_yaz("dizin %s", dizin);
	if (kk_sb_var(yama[0]) || kk_sb_var(yama[1]))
		return kk_sb_durdur("soguk yama dosyasi var; bu calismada beklenmiyor");
	for (i = 0; i < ARRAY_SIZE(kk_sb_f); i++) {
		snprintf(kk_sb_yol[i], sizeof(kk_sb_yol[i]), "%ssec_%s", dizin, im[i]->ad);
		kk_sb_f[i] = filp_open(kk_sb_yol[i], O_RDONLY, 0);
		if (IS_ERR(kk_sb_f[i])) {
			kk_sb_f[i] = NULL;
			kk_sb_dosyalari_kapat();
			return kk_sb_durdur("%s acilamadi (imzasiz imaj yolu bu calismada yok)", kk_sb_yol[i]);
		}
		b = kk_sb_boy(kk_sb_f[i]);
		kk_sb_yaz("dosya %s boy %lld", kk_sb_yol[i], b);
		if (b != im[i]->boy) {
			kk_sb_dosyalari_kapat();
			return kk_sb_durdur("%s boy %lld, beklenen %u", kk_sb_yol[i], b, im[i]->boy);
		}
	}
	return 0;
}

static DECLARE_COMPLETION(kk_sb_bitti);

static int kk_sb_ac_fn(void *d)
{
	u32 sonuc, koken, id;
	u64 t0 = ktime_get_ns();
	int e;

	kk_sb_agt0 = atomic_read(&kk_tz_agt_istek);
	e = kk_tz_sb_ac(&sonuc, &koken, &id);
	kk_sb_yaz("T0 OpenSession e=%d ret=0x%x koken=%u id=%u acik=%d ms=%llu", e, sonuc, koken, id,
		  kk_tz_sb_acik(), (ktime_get_ns() - t0) / 1000000);
	if (atomic_read(&kk_tz_agt_istek) != kk_sb_agt0) {
		kk_sb_durdur("T0: TEE agent istedi (0x%x)", READ_ONCE(kk_tz_agt_son));
		kk_sb_yaz("kapat: %d", kk_tz_sb_kapat());
	}
	if (!kk_tz_sb_acik() && !kk_sb_dur[0])
		kk_sb_durdur("T0 gecmedi (FinalizeContext yapildi)");
	kk_sb_sonuc = kk_sb_dur[0] ? -EIO : 1;
	complete(&kk_sb_bitti);
	return 0;
}

static int kk_sb_yukle_fn(void *d)
{
	u64 t0 = ktime_get_ns();
	int e;

	kk_sb_agt0 = atomic_read(&kk_tz_agt_istek);
	kk_sb_yaz("yukle: tampon 0x%llx (1 MB), agent sayaci %d", kk_sb_tampon_fiz(), kk_sb_agt0);
	e = kk_sb_sira();
	kk_sb_yaz("TEEK_uninit: kapat %d", kk_tz_sb_kapat());
	kk_sb_dosyalari_kapat();
	kk_sb_sonuc = e ? -EIO : 0;
	kk_sb_yaz("yukle bitti: %s, komut %u, ms=%llu", e ? "DUR" : "TAMAM", kk_sb_komut_n,
		  (ktime_get_ns() - t0) / 1000000);
	complete(&kk_sb_bitti);
	return 0;
}

static int kk_sb_kapat_fn(void *d)
{
	kk_sb_yaz("kapat (yuklemesiz): %d", kk_tz_sb_kapat());
	complete(&kk_sb_bitti);
	return 0;
}

/* called with the stage checks done by kk-tz-baslat.c */
ssize_t kk_tz_modem_store(const char *buf, size_t len)
{
	int (*fn)(void *) = NULL;
	struct task_struct *t;
	int ret = 0;

	mutex_lock(&kk_sb_kilit);
	if (kk_sb_calisiyor) {
		ret = -EBUSY;
	} else if (sysfs_streq(buf, "ac")) {
		if (kk_sb_ac_kullanildi)
			ret = -EBUSY;
		else if (!kk_sb_tampon || kk_sb_adres_denetle(0x20000000u, 0x100000u, 0, 1, kk_sb_tampon_fiz()))
			ret = -ENOMEM;	/* buffer missing or above 4 GB: nothing is sent */
		else {
			kk_sb_ac_kullanildi = true;
			fn = kk_sb_ac_fn;
		}
	} else if (sysfs_streq(buf, "yukle")) {
		if (kk_sb_yukle_kullanildi || !kk_sb_ac_kullanildi || !kk_tz_sb_acik()) {
			ret = -EPERM;	/* only once, only on this boot's open T0 session */
		} else {
			kk_sb_yukle_kullanildi = true;
			if (kk_sb_dosyalari_ac()) {
				kk_sb_sonuc = -EIO;	/* no TEE command sent; the session stays open for "kapat" */
				ret = -ENOENT;
			} else {
				fn = kk_sb_yukle_fn;
			}
		}
	} else if (sysfs_streq(buf, "kapat")) {
		if (!kk_tz_sb_acik())
			ret = -ENOTCONN;
		else
			fn = kk_sb_kapat_fn;
	} else {
		ret = -EINVAL;
	}
	if (fn) {
		kk_sb_calisiyor = true;
		reinit_completion(&kk_sb_bitti);
		t = kthread_run(fn, NULL, "kk_tz_sb");
		if (IS_ERR(t))
			ret = PTR_ERR(t);
		else
			wait_for_completion(&kk_sb_bitti);	/* each TEE call is bounded by cmd_timeout_s */
		kk_sb_calisiyor = false;
	}
	mutex_unlock(&kk_sb_kilit);
	return ret ? ret : len;
}

ssize_t kk_tz_modem_show(char *buf)
{
	unsigned int i;
	int n;

	n = sysfs_emit(buf, "tampon=0x%llx ac=%d yukle=%d acik=%d sonuc=%d agt=%d son_agt=0x%x dur=%s\n",
		       kk_sb_tampon_fiz(), kk_sb_ac_kullanildi, kk_sb_yukle_kullanildi, kk_tz_sb_acik(), kk_sb_sonuc,
		       atomic_read(&kk_tz_agt_istek), READ_ONCE(kk_tz_agt_son), kk_sb_dur[0] ? kk_sb_dur : "-");
	for (i = 0; i < kk_sb_log_n; i++)
		n += sysfs_emit_at(buf, n, "%s\n", kk_sb_log[i]);
	return n;
}

/* G181: CCPU bu acilista bir kez yuklendiyse dwc3 abb_oy AP bit0 kilidi etkinlesir */
bool kk_tz_ccpu_yuklendi(void)
{
	return READ_ONCE(kk_sb_yukle_kullanildi);
}
EXPORT_SYMBOL_GPL(kk_tz_ccpu_yuklendi);
