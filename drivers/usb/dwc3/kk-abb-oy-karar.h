/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G179: SCTRL 0x43C (clk_abb_192 oylama) saf karar yardimcisi.
 * Kural: SCTRL[0x43C]'ye ASLA 0 yazilmaz (saat eMMC ve I2C ile ortak).
 * Yalniz AP bit0 (AP_ABB_EN = 0x1) acilip kapanir; kapanista baslangic
 * degerine (0x2, LPM3 oyu korunarak) donulur. Sonuc 0 cikarsa RED (-EPERM).
 */
#ifndef KK_ABB_OY_KARAR_H
#define KK_ABB_OY_KARAR_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/errno.h>
#else
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
typedef uint32_t u32;
#endif

#define KK_ABB_AP_BIT		0x00000001u
#define KK_ABB_LPM3_BIT		0x00000002u

static inline int kk_abb_oy_hesapla(u32 mevcut, bool ac, u32 *yeni)
{
	u32 hedef;

	if (!yeni)
		return -EINVAL;
	hedef = ac ? (mevcut | KK_ABB_AP_BIT) : (mevcut & ~KK_ABB_AP_BIT);
	/* SCTRL[0x43C] ASLA 0 yapilmaz (clk_abb_192 kesilir -> eMMC/I2C/CPU0 kilitlenir) */
	if (hedef == 0u)
		return -EPERM;
	*yeni = hedef;
	return 0;
}

#endif /* KK_ABB_OY_KARAR_H */
