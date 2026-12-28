/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal replacement for the five libhwsecurec bounded-copy helpers the
 * TEE client uses. Return codes match the vendor values the callers test
 * against (EOK == 0, anything else is a failure).
 */
#ifndef KK_SECUREC_H
#define KK_SECUREC_H

#include <linux/types.h>
#include <linux/compiler.h>

#ifndef errno_t
typedef int errno_t;
#endif

#ifndef EOK
#define EOK 0
#endif

/* Vendor upper bound for a single bounded copy (2 GiB - 1). */
#define SECUREC_MEM_MAX_LEN	0x7fffffffUL

/* Vendor error values (kept distinct from the kernel errno macros). */
#define KK_SEC_EINVAL		22
#define KK_SEC_EINVAL_RESET	(22 | 0x80)
#define KK_SEC_ERANGE		34
#define KK_SEC_ERANGE_RESET	(34 | 0x80)
#define KK_SEC_EOVERLAP_RESET	(54 | 0x80)

errno_t memcpy_s(void *dest, size_t dest_max, const void *src, size_t count);
errno_t memmove_s(void *dest, size_t dest_max, const void *src, size_t count);
errno_t memset_s(void *dest, size_t dest_max, int c, size_t count);
errno_t strncpy_s(char *dest, size_t dest_max, const char *src, size_t count);
int snprintf_s(char *dest, size_t dest_max, size_t count, const char *fmt, ...)
	__printf(4, 5);

#endif /* KK_SECUREC_H */
