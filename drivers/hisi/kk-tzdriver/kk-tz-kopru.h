/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Bridge between the vendor tzdriver sources and the mainline kernel.
 * Force-included into every file of this directory (-include).
 *
 * - Feature macros that the vendor Makefile / Kconfig set. They change the
 *   layout of the shared command structures, so they must stay defined.
 * - No-op stand-ins for vendor services that do not exist here (secure SPI,
 *   crypto-cell power, TEE log, crash monitor). None of them issues an SMC
 *   or touches hardware.
 */
#ifndef KK_TZ_KOPRU_H
#define KK_TZ_KOPRU_H

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/version.h>
#include <linux/ktime.h>
#include "kk-tz-baslat.h"

/* ABI: the TEE side was built with all three. Do not remove. */
#ifndef CONFIG_TEE_SMP
#define CONFIG_TEE_SMP 1
#endif
#ifndef CONFIG_TEE_CFC_ABI
#define CONFIG_TEE_CFC_ABI 1
#endif
#ifndef CONFIG_SECURE_EXTENSION
#define CONFIG_SECURE_EXTENSION 1
#endif
#ifndef SECURITY_AUTH_ENHANCE
#define SECURITY_AUTH_ENHANCE
#endif

/*
 * Crypto-cell power: the vendor call adjusts a clock and issues a separate
 * SMC class (ATFD 0xc500aa01). Not sent here; listed for review in M-A1.md.
 */
static inline int hisi_secs_power_on(void) { return 0; }
static inline int hisi_secs_power_down(void) { return 0; }
#define SECS_SUSPEND_STATUS	(0xA5A5)
#define g_secs_suspend_status	(0UL)

/* Secure SPI bus hand-over around each command: not present. */
static inline int spi_init_secos(unsigned int bus) { return 0; }
static inline int spi_exit_secos(unsigned int bus) { return 0; }

/* Command monitor / crash reporting / TEE log: not built. */
struct tag_TC_NS_SMC_CMD;
#define cmd_monitor_log(cmd)		do { } while (0)
#define cmd_monitor_logend(cmd)		do { } while (0)
#define tz_log_write()			do { } while (0)
#define do_cmd_need_archivelog()	do { } while (0)

/* TUI: not built. */
static inline unsigned int tui_attach_device(void) { return ~0U; }
static inline void do_ns_tui_release(void) { }

#endif /* KK_TZ_KOPRU_H */
