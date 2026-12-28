/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G179/G181: SCTRL 0x43C (clk_abb_192 oylama) saf karar yardimcisi.
 * Kurallar:
 *   1. SCTRL[0x43C]'ye ASLA 0 yazilmaz (clk_abb_192 kesilir -> USB/eMMC/I2C etkilenir).
 *   2. CCPU bu acilista bir kez yuklendikten sonra AP bit0 (0x1) birakilmaz:
 *      bit0'i temizleyen her yazma -EPERM doner (CCPU derin uykuda bit1'i silince
 *      PMIC 0x37 b0 kapanmasin diye).
 *   3. bit0 zaten istenen durumdaysa yaz_gerek=false doner (acilis basina tek yazma).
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

static inline int kk_abb_oy_hesapla(u32 mevcut, bool ac, bool ccpu_yuklendi,
				    u32 *yeni, bool *yaz_gerek)
{
	u32 hedef;

	if (!yeni || !yaz_gerek)
		return -EINVAL;
	if (!ac && ccpu_yuklendi)
		return -EPERM;
	hedef = ac ? (mevcut | KK_ABB_AP_BIT) : (mevcut & ~KK_ABB_AP_BIT);
	/* SCTRL[0x43C] ASLA 0 yapilmaz (clk_abb_192 kesilir) */
	if (hedef == 0u)
		return -EPERM;
	*yeni = hedef;
	*yaz_gerek = (hedef != mevcut);
	return 0;
}

#endif /* KK_ABB_OY_KARAR_H */
