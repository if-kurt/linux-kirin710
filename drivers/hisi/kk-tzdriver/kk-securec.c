// SPDX-License-Identifier: GPL-2.0
/*
 * Bounded copy helpers with the semantics the vendor TEE client expects:
 * on any failure the destination (when usable) is cleared, so a caller that
 * ignores the return value never keeps half-copied secrets.
 */
#include <linux/string.h>
#include <linux/stdarg.h>
#include <linux/kernel.h>
#include <linux/export.h>
#include "kk-securec.h"

errno_t memset_s(void *dest, size_t dest_max, int c, size_t count)
{
	if (!dest || dest_max == 0)
		return KK_SEC_EINVAL;
	if (count > dest_max) {
		memset(dest, c, dest_max);
		return KK_SEC_ERANGE_RESET;
	}
	memset(dest, c, count);
	return EOK;
}

errno_t memcpy_s(void *dest, size_t dest_max, const void *src, size_t count)
{
	if (count == 0)
		return EOK;
	if (!dest || dest_max == 0)
		return KK_SEC_EINVAL;
	if (count > dest_max) {
		memset(dest, 0, dest_max);
		return KK_SEC_ERANGE_RESET;
	}
	if (!src) {
		memset(dest, 0, dest_max);
		return KK_SEC_EINVAL_RESET;
	}
	if ((const char *)dest < (const char *)src + count &&
	    (const char *)src < (const char *)dest + count) {
		memset(dest, 0, dest_max);
		return KK_SEC_EOVERLAP_RESET;
	}
	memcpy(dest, src, count);
	return EOK;
}

errno_t memmove_s(void *dest, size_t dest_max, const void *src, size_t count)
{
	if (count == 0)
		return EOK;
	if (!dest || dest_max == 0)
		return KK_SEC_EINVAL;
	if (count > dest_max) {
		memset(dest, 0, dest_max);
		return KK_SEC_ERANGE_RESET;
	}
	if (!src) {
		memset(dest, 0, dest_max);
		return KK_SEC_EINVAL_RESET;
	}
	memmove(dest, src, count);
	return EOK;
}

errno_t strncpy_s(char *dest, size_t dest_max, const char *src, size_t count)
{
	size_t n;

	if (!dest || dest_max == 0)
		return KK_SEC_EINVAL;
	if (count == 0) {
		*dest = '\0';
		return EOK;
	}
	if (!src) {
		*dest = '\0';
		return KK_SEC_EINVAL_RESET;
	}
	n = strnlen(src, count);
	if (n >= dest_max) {
		*dest = '\0';
		return KK_SEC_ERANGE_RESET;
	}
	memcpy(dest, src, n);
	dest[n] = '\0';
	return EOK;
}

int snprintf_s(char *dest, size_t dest_max, size_t count, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (!dest || dest_max == 0 || !fmt)
		return -1;
	/* vendor contract: at most @count bytes plus the terminator */
	if (count >= dest_max)
		count = dest_max - 1;
	va_start(ap, fmt);
	n = vsnprintf(dest, count + 1, fmt, ap);
	va_end(ap);
	if (n < 0 || (size_t)n > count)
		return -1;
	return n;
}
