/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Staged start control for the TEE client. Nothing in the driver may send
 * an SMC before kk_tz_baslat has opened the gate for stage 1; each stage is
 * triggered from userspace through /sys/kernel/kk_tz/asama.
 */
#ifndef KK_TZ_BASLAT_H
#define KK_TZ_BASLAT_H

#include <linux/types.h>
#include <linux/arm-smccc.h>
#include <linux/atomic.h>

struct device;

/* Stage numbers (value written to /sys/kernel/kk_tz/asama). */
#define KK_TZ_ASAMA_HAZIRLIK	0	/* probe: memory + nodes, no SMC */
#define KK_TZ_ASAMA_KOMUT_TAMPONU	1	/* SMC type 0xf on CPU0 */
#define KK_TZ_ASAMA_IKINCIL_CPU	2	/* SMC type 1 per CPU + root key */
#define KK_TZ_ASAMA_IPLIKLER	3	/* siq + ipi helper threads, no SMC */
#define KK_TZ_ASAMA_MAILBOX	4	/* REGISTER_MAILBOX */
#define KK_TZ_ASAMA_BILDIRIM	5	/* REGISTER_NOTIFY_MEMORY + IRQ */
#define KK_TZ_ASAMA_HIZMET	6	/* SET_SERVE_CMD thread (optional) */
#define KK_TZ_ASAMA_SON		6

extern unsigned int kk_tz_raw_timeout_ms;
extern unsigned int kk_tz_poll_ms;
extern unsigned int kk_tz_cmd_timeout_s;

/* Called from probe once the class device exists. */
int kk_tz_baslat_init(struct device *class_dev);
void kk_tz_baslat_exit(void);

int kk_tz_asama_oku(void);
bool kk_tz_hazir(void);		/* stage >= BILDIRIM: client ioctls allowed */
bool kk_tz_smc_izinli(void);	/* gate: false until stage 1 starts */

/* Gated SMC wrapper; raw_smc_send (smc_smp.c) is the second gated site. */
void kk_tz_smc(u64 x0, u64 x1, u64 x2, u64 x3, u64 x4,
	       u64 *ret, u64 *exit_reason, u64 *ta, u64 *target);
void kk_tz_smc_log(u64 x0, u64 x1, u64 x2, u64 x3, u64 x4,
		   const struct arm_smccc_res *res);

/* Stage bodies implemented next to the code they start. */
int smc_stage_cmd_buffer(void);
int smc_stage_secondary(void);
int smc_stage_threads(struct device *class_dev);
int tc_stage_mailbox(void);
int tc_stage_notify(void);
int init_smc_svc_thread(void);
bool kk_tz_agent_izinli(unsigned int agent_id);
int kk_tz_ta_sorgu(const char *uuid_str, int *sonuc);
int kk_tz_secboot_oturum(uint32_t *sonuc, uint32_t *koken, uint32_t *oturum_id, int *kapandi);

/* G105: agent requests seen from the TEE (agent.c agent_process_work) */
extern atomic_t kk_tz_agt_istek;
extern unsigned int kk_tz_agt_son;
/* G105: secboot loader (kk-tz-modem.c), driven from /sys/kernel/kk_tz/secboot */
ssize_t kk_tz_modem_store(const char *buf, size_t len);
ssize_t kk_tz_modem_show(char *buf);

/* G108 M-A3 A3-0 read-only baseline (kk-tz-a30.c) */
ssize_t kk_tz_a30_goster(char *buf);
ssize_t kk_tz_a30_ipc_goster(char *buf);
ssize_t kk_tz_sim_ref_show(char *buf);
/* G162 M-2: gated CRG PEREN0 bit 7+8 -> IPF/PSAM single-offset RO -> PERDIS0 restore */
ssize_t kk_tz_m2_show(char *buf);
ssize_t kk_tz_m2_store(const char *buf, size_t len);
#ifdef CONFIG_KK_MODEM_M4
/* G169 M-4: gated AP IPF64/PSAM64 DMA ring setup and clean rollback */
ssize_t kk_tz_m4_show(char *buf);
ssize_t kk_tz_m4_store(const char *buf, size_t len);
ssize_t kk_tz_m4_yazmalar_show(char *buf);
#endif
/* G110: receive FIFO data, binary, read only */
extern struct bin_attribute *kk_tz_a30_bin[];
/* G111 M-A4a: ICC AP side (kk-tz-icc.c) */
ssize_t kk_tz_icc_store(const char *buf, size_t len);
ssize_t kk_tz_icc_show(char *buf);
ssize_t kk_tz_icc_yazmalar(char *buf);
extern struct bin_attribute kk_tz_icc_guom4_attr, kk_tz_icc_drv_attr;
#ifdef CONFIG_KK_MODEM_RFILE_RAM
extern struct bin_attribute kk_tz_icc_rfile_al_attr, kk_tz_icc_rfile_cnf_attr;
#endif

#endif /* KK_TZ_BASLAT_H */
