// SPDX-License-Identifier: GPL-2.0
/*
 * Staged start of the TEE client and the single SMC entry point.
 *
 * Probe (stage 0) only allocates memory and creates nodes. Every later stage
 * is started by writing its number to /sys/kernel/kk_tz/asama, strictly in
 * order. A failed stage latches the driver (no retry, no later stage) until
 * the next boot, because a half-initialised secure world must not be poked
 * again blindly. The SMC gate stays closed until stage 1 is requested.
 */
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/smp.h>
#include <linux/moduleparam.h>
#include <linux/arm-smccc.h>
#include <linux/ktime.h>
#include <linux/string.h>
#include <linux/kthread.h>
#include <linux/completion.h>
#include "kk-tz-baslat.h"
#include "tc_ns_log.h"
#include "agent.h"

extern phys_addr_t cmd_phys;

unsigned int kk_tz_raw_timeout_ms = 3000;
unsigned int kk_tz_poll_ms = 1000;
unsigned int kk_tz_cmd_timeout_s = 120;
static unsigned int kk_tz_izle = 1;
static unsigned int kk_tz_agent_serbest;

module_param_named(raw_timeout_ms, kk_tz_raw_timeout_ms, uint, 0644);
module_param_named(poll_ms, kk_tz_poll_ms, uint, 0644);
module_param_named(cmd_timeout_s, kk_tz_cmd_timeout_s, uint, 0644);
module_param_named(izle, kk_tz_izle, uint, 0644);
module_param_named(agent_serbest, kk_tz_agent_serbest, uint, 0644);

#define SMC_EXIT_MAX_VAL	0x3
#define LOG_N			256

struct smc_kayit {
	u64 t_us;
	u64 x[5];
	u64 r[4];
	int cpu;
};

static struct smc_kayit g_log[LOG_N];
static unsigned int g_log_say;
static DEFINE_SPINLOCK(g_log_lock);

static DEFINE_MUTEX(g_lock);
static int g_asama = -1;		/* -1: probe not done */
static int g_hata;
static bool g_kilit;
static bool g_izin;
static struct device *g_dev;
static struct kobject *g_kobj;

int kk_tz_asama_oku(void)
{
	return READ_ONCE(g_asama);
}

bool kk_tz_hazir(void)
{
	return READ_ONCE(g_asama) >= KK_TZ_ASAMA_BILDIRIM;
}

bool kk_tz_smc_izinli(void)
{
	return READ_ONCE(g_izin);
}

void kk_tz_smc_log(u64 x0, u64 x1, u64 x2, u64 x3, u64 x4,
		   const struct arm_smccc_res *res)
{
	struct smc_kayit *k;
	unsigned long fl;

	spin_lock_irqsave(&g_log_lock, fl);
	k = &g_log[g_log_say % LOG_N];
	g_log_say++;
	k->t_us = ktime_get_boottime_ns() / 1000;
	k->x[0] = x0; k->x[1] = x1; k->x[2] = x2; k->x[3] = x3; k->x[4] = x4;
	k->r[0] = res->a0; k->r[1] = res->a1; k->r[2] = res->a2; k->r[3] = res->a3;
	k->cpu = raw_smp_processor_id();
	spin_unlock_irqrestore(&g_log_lock, fl);

	if (kk_tz_izle)
		pr_info_ratelimited("kk_tz: smc cpu%d x0=%llx x1=%llx x2=%llx x3=%llx x4=%llx -> %llx %llx %llx %llx\n",
				    raw_smp_processor_id(), x0, x1, x2, x3, x4,
				    (u64)res->a0, (u64)res->a1, (u64)res->a2,
				    (u64)res->a3);
}

/*
 * Gated, logged SMC wrapper (the other call site is raw_smc_send in smc_smp.c,
 * which checks the same gate). Same register convention as the vendor inline
 * assembly (x0..x4 in, x0..x3 out) but x5..x7 are zeroed.
 */
void kk_tz_smc(u64 x0, u64 x1, u64 x2, u64 x3, u64 x4,
	       u64 *ret, u64 *exit_reason, u64 *ta, u64 *target)
{
	struct arm_smccc_res res = { 0 };

	if (!kk_tz_smc_izinli()) {
		*ret = (u64)(long)-EPERM;
		*exit_reason = SMC_EXIT_MAX_VAL;
		*ta = 0;
		*target = 0;
		return;
	}

	arm_smccc_smc(x0, x1, x2, x3, x4, 0, 0, 0, &res);
	kk_tz_smc_log(x0, x1, x2, x3, x4, &res);
	*ret = res.a0;
	*exit_reason = res.a1;
	*ta = res.a2;
	*target = res.a3;
}

/*
 * Agents are the secure world's way to ask the normal world for services
 * (secure storage file system, RPMB, sockets, TUI, ...). None is allowed
 * by default; the known storage-class ids can never be enabled.
 */
bool kk_tz_agent_izinli(unsigned int agent_id)
{
	switch (agent_id) {
	case AGENT_FS_ID:
	case TEE_RPMB_AGENT_ID:
	case AGENT_SOCKET_ID:
	case 0x53656345:	/* npu agent */
	case 0x46616365:	/* face agent */
	case 0x46616345:	/* face agent */
		return false;
	default:
		break;
	}
	return kk_tz_agent_serbest != 0;
}

static int asama_calistir(int n)
{
	switch (n) {
	case KK_TZ_ASAMA_KOMUT_TAMPONU:
		WRITE_ONCE(g_izin, true);
		return smc_stage_cmd_buffer();
	case KK_TZ_ASAMA_IKINCIL_CPU:
		return smc_stage_secondary();
	case KK_TZ_ASAMA_IPLIKLER:
		return smc_stage_threads(g_dev);
	case KK_TZ_ASAMA_MAILBOX:
		return tc_stage_mailbox();
	case KK_TZ_ASAMA_BILDIRIM:
		return tc_stage_notify();
	case KK_TZ_ASAMA_HIZMET:
		return init_smc_svc_thread();
	}
	return -EINVAL;
}

static ssize_t asama_show(struct kobject *kobj, struct kobj_attribute *attr,
			  char *buf)
{
	return sysfs_emit(buf, "%d\n", kk_tz_asama_oku());
}

static ssize_t asama_store(struct kobject *kobj, struct kobj_attribute *attr,
			   const char *buf, size_t len)
{
	int n, ret;

	if (kstrtoint(buf, 0, &n))
		return -EINVAL;

	mutex_lock(&g_lock);
	if (g_kilit) {
		ret = -EIO;
	} else if (n != g_asama + 1 || n > KK_TZ_ASAMA_SON) {
		ret = -EINVAL;
	} else {
		pr_info("kk_tz: asama %d basliyor\n", n);
		ret = asama_calistir(n);
		if (ret) {
			g_kilit = true;
			g_hata = ret;
			pr_err("kk_tz: asama %d basarisiz (%d), kilitlendi\n",
			       n, ret);
		} else {
			WRITE_ONCE(g_asama, n);
			pr_info("kk_tz: asama %d tamam\n", n);
		}
	}
	mutex_unlock(&g_lock);

	return ret ? ret : len;
}

static ssize_t durum_show(struct kobject *kobj, struct kobj_attribute *attr,
			  char *buf)
{
	return sysfs_emit(buf,
		"asama=%d hata=%d kilit=%d izin=%d smc_sayi=%u cmd_phys=%pa\n",
		kk_tz_asama_oku(), g_hata, g_kilit, g_izin, g_log_say,
		&cmd_phys);
}

static ssize_t smc_gunluk_show(struct kobject *kobj,
			       struct kobj_attribute *attr, char *buf)
{
	unsigned int n, i, first;
	ssize_t off = 0;
	unsigned long fl;

	spin_lock_irqsave(&g_log_lock, fl);
	n = min_t(unsigned int, g_log_say, LOG_N);
	first = g_log_say - n;
	/* PAGE_SIZE bounded: newest entries that fit */
	for (i = first; i < g_log_say && off < PAGE_SIZE - 160; i++) {
		struct smc_kayit *k = &g_log[i % LOG_N];

		off += scnprintf(buf + off, PAGE_SIZE - off,
			"%u t=%llu cpu%d %llx %llx %llx %llx %llx -> %llx %llx %llx %llx\n",
			i, k->t_us, k->cpu, k->x[0], k->x[1], k->x[2], k->x[3],
			k->x[4], k->r[0], k->r[1], k->r[2], k->r[3]);
	}
	spin_unlock_irqrestore(&g_log_lock, fl);
	return off;
}

static int g_ta_sonuc = -1000;

/* Read-only query: "does the TEE want the image of this TA?" (stage >= 5) */
static ssize_t ta_sorgu_store(struct kobject *kobj, struct kobj_attribute *attr,
			      const char *buf, size_t len)
{
	char uuid[40];
	int ret, sonuc = 0;

	if (len < 36 || len > 37)
		return -EINVAL;
	memcpy(uuid, buf, 36);
	uuid[36] = '\0';
	if (len == 37 && buf[36] != '\n')
		return -EINVAL;

	mutex_lock(&g_lock);
	if (g_kilit) {
		ret = -EIO;
	} else {
		ret = kk_tz_ta_sorgu(uuid, &sonuc);
		if (!ret)
			g_ta_sonuc = sonuc;
	}
	mutex_unlock(&g_lock);
	return ret ? ret : len;
}

static ssize_t ta_sonuc_show(struct kobject *kobj, struct kobj_attribute *attr,
			     char *buf)
{
	return sysfs_emit(buf, "%d\n", g_ta_sonuc);
}

/*
 * G104 (M-A2 T0): secboot session open + close, once per boot, only after stage 5. Runs in its own kernel
 * thread (no mm, uid 0: the 4.9 modem loader's identity) and is waited for here; nothing is retried.
 */
static struct {
	bool kullanildi, bitti;
	int ret, kapandi;
	u32 sonuc, koken, id;
	u64 sure_ms;
} g_ot;
static DECLARE_COMPLETION(g_ot_bitti);

static int oturum_fn(void *d)
{
	u64 t0 = ktime_get_ns();

	g_ot.ret = kk_tz_secboot_oturum(&g_ot.sonuc, &g_ot.koken, &g_ot.id, &g_ot.kapandi);
	g_ot.sure_ms = (ktime_get_ns() - t0) / 1000000;
	g_ot.bitti = true;
	pr_info("kk_tz: oturum (secboot) ret=%d sonuc=0x%x koken=%u id=%u kapandi=%d sure=%llu ms\n",
		g_ot.ret, g_ot.sonuc, g_ot.koken, g_ot.id, g_ot.kapandi, g_ot.sure_ms);
	complete(&g_ot_bitti);
	return 0;
}

static ssize_t oturum_store(struct kobject *kobj, struct kobj_attribute *attr, const char *buf, size_t len)
{
	struct task_struct *t;
	int ret = 0;

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&g_lock);
	if (g_kilit)
		ret = -EIO;
	else if (!kk_tz_hazir())
		ret = -ENODEV;
	else if (g_ot.kullanildi)
		ret = -EBUSY;	/* one shot per boot */
	if (ret) {
		mutex_unlock(&g_lock);
		return ret;
	}
	g_ot.kullanildi = true;
	pr_info("kk_tz: oturum (secboot) basliyor\n");
	t = kthread_run(oturum_fn, NULL, "kk_tz_oturum");
	if (IS_ERR(t)) {
		ret = PTR_ERR(t);
	} else if (!wait_for_completion_timeout(&g_ot_bitti, (2 * kk_tz_cmd_timeout_s + 10) * HZ)) {
		pr_err("kk_tz: oturum bitmedi (%u s)\n", 2 * kk_tz_cmd_timeout_s + 10);
		ret = -ETIMEDOUT;
	}
	mutex_unlock(&g_lock);
	return ret ? ret : len;
}

static ssize_t oturum_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!g_ot.kullanildi)
		return sysfs_emit(buf, "tetiklenmedi (1 yaz; asama >= 5)\n");
	if (!g_ot.bitti)
		return sysfs_emit(buf, "calisiyor/bitmedi\n");
	return sysfs_emit(buf, "ret=%d sonuc=0x%x koken=%u id=%u kapandi=%d sure_ms=%llu\n", g_ot.ret, g_ot.sonuc,
			  g_ot.koken, g_ot.id, g_ot.kapandi, g_ot.sure_ms);
}

static struct kobj_attribute oturum_attr = __ATTR(oturum, 0600, oturum_show, oturum_store);

/* G105 (M-A2 T0-T4): "ac" | "yukle" | "kapat"; stage >= 5 and no stop latch, as oturum */
static ssize_t secboot_store(struct kobject *kobj, struct kobj_attribute *attr, const char *buf, size_t len)
{
	if (READ_ONCE(g_kilit))
		return -EIO;
	if (!kk_tz_hazir())
		return -ENODEV;
	return kk_tz_modem_store(buf, len);
}

static ssize_t secboot_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return kk_tz_modem_show(buf);
}

static struct kobj_attribute secboot_attr = __ATTR(secboot, 0600, secboot_show, secboot_store);
static struct kobj_attribute ta_sorgu_attr = __ATTR(ta_sorgu, 0200, NULL, ta_sorgu_store);
static struct kobj_attribute ta_sonuc_attr = __ATTR(ta_sonuc, 0400, ta_sonuc_show, NULL);
static struct kobj_attribute asama_attr = __ATTR(asama, 0600, asama_show, asama_store);
static struct kobj_attribute durum_attr = __ATTR(durum, 0444, durum_show, NULL);
static struct kobj_attribute smc_gunluk_attr = __ATTR(smc_gunluk, 0400, smc_gunluk_show, NULL);

/* G108 M-A3 A3-0: read-only baseline (kk-tz-a30.c); no write */
static ssize_t a30_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return kk_tz_a30_goster(buf);
}
static struct kobj_attribute a30_attr = __ATTR(a30, 0400, a30_show, NULL);
static ssize_t a30ipc_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return kk_tz_a30_ipc_goster(buf);
}
static struct kobj_attribute a30ipc_attr = __ATTR(a30ipc, 0400, a30ipc_show, NULL);
static ssize_t sim_ref_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return kk_tz_sim_ref_show(buf);
}
static struct kobj_attribute sim_ref_attr = __ATTR(sim_ref, 0400, sim_ref_show, NULL);
/* G162 M-2: IPF/PSAM gated clock-on + single-offset RO + clock-off */
static ssize_t m2_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return kk_tz_m2_show(buf);
}
static ssize_t m2_store(struct kobject *kobj, struct kobj_attribute *attr, const char *buf, size_t len)
{
	return kk_tz_m2_store(buf, len);
}
static struct kobj_attribute m2_attr = __ATTR(m2, 0600, m2_show, m2_store);
#ifdef CONFIG_KK_MODEM_M4
/* G169 M-4: gated AP IPF64/PSAM64 DMA ring setup + rollback */
static ssize_t m4_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return kk_tz_m4_show(buf);
}
static ssize_t m4_store(struct kobject *kobj, struct kobj_attribute *attr, const char *buf, size_t len)
{
	return kk_tz_m4_store(buf, len);
}
static struct kobj_attribute m4_attr = __ATTR(m4, 0600, m4_show, m4_store);
static ssize_t m4_yazmalar_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return kk_tz_m4_yazmalar_show(buf);
}
static struct kobj_attribute m4_yazmalar_attr = __ATTR(m4_yazmalar, 0400, m4_yazmalar_show, NULL);
#endif
/* G111 M-A4a: ICC AP side (kk-tz-icc.c), plan onaylı yazma sınıfı */
static ssize_t icc_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return kk_tz_icc_show(buf);
}
static ssize_t icc_store(struct kobject *kobj, struct kobj_attribute *attr, const char *buf, size_t len)
{
	return kk_tz_icc_store(buf, len);
}
static struct kobj_attribute icc_attr = __ATTR(icc, 0600, icc_show, icc_store);
static ssize_t icc_yazmalar_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return kk_tz_icc_yazmalar(buf);
}
static struct kobj_attribute icc_yazmalar_attr = __ATTR(icc_yazmalar, 0400, icc_yazmalar_show, NULL);

static struct attribute *kk_tz_attrs[] = {
	&asama_attr.attr,
	&durum_attr.attr,
	&smc_gunluk_attr.attr,
	&ta_sorgu_attr.attr,
	&ta_sonuc_attr.attr,
	&oturum_attr.attr,
	&secboot_attr.attr,
	&a30_attr.attr,
	&a30ipc_attr.attr,
	&sim_ref_attr.attr,
	&m2_attr.attr,
#ifdef CONFIG_KK_MODEM_M4
	&m4_attr.attr,
	&m4_yazmalar_attr.attr,
#endif
	&icc_attr.attr,
	&icc_yazmalar_attr.attr,
	NULL,
};

static const struct attribute_group kk_tz_group = {
	.attrs = kk_tz_attrs,
	.bin_attrs = kk_tz_a30_bin,	/* G110 */
};

int kk_tz_baslat_init(struct device *class_dev)
{
	int ret;

	g_dev = class_dev;
	g_kobj = kobject_create_and_add("kk_tz", kernel_kobj);
	if (!g_kobj)
		return -ENOMEM;
	ret = sysfs_create_group(g_kobj, &kk_tz_group);
	if (ret) {
		kobject_put(g_kobj);
		g_kobj = NULL;
		return ret;
	}
	WRITE_ONCE(g_asama, KK_TZ_ASAMA_HAZIRLIK);
	return 0;
}

void kk_tz_baslat_exit(void)
{
	if (g_kobj) {
		sysfs_remove_group(g_kobj, &kk_tz_group);
		kobject_put(g_kobj);
		g_kobj = NULL;
	}
}
