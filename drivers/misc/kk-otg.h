/* SPDX-License-Identifier: GPL-2.0 */
/*
 * kk-otg.h (G150 Part C): Kara Kutu OTG (fusb302 @4-0022 + hi6523 @0-006b + dwc3 dual-role)
 * cekirdek ici en dar arayuz.
 */
#ifndef KK_OTG_H
#define KK_OTG_H

#include <linux/types.h>

struct kk_otg_hi_uc {
	void *ctx;
	int (*oku)(void *ctx, u8 reg, u8 *val);
	int (*yaz)(void *ctx, u8 reg, u8 val);
};

#if IS_ENABLED(CONFIG_KK_OTG)
void kk_otg_hi_kaydet(const struct kk_otg_hi_uc *uc);
void kk_otg_hi_birak(void);
void kk_otg_sigorta_kes(void);
#else
static inline void kk_otg_hi_kaydet(const struct kk_otg_hi_uc *uc) { }
static inline void kk_otg_hi_birak(void) { }
static inline void kk_otg_sigorta_kes(void) { }
#endif

#if IS_ENABLED(CONFIG_KK_SARJ_POLITIKA)
void kk_sarj_otg_ayarla(bool aktif);
int kk_sarj_otg_bilgi(int *vbus, int *yuzde);
#else
static inline void kk_sarj_otg_ayarla(bool aktif) { }
static inline int kk_sarj_otg_bilgi(int *vbus, int *yuzde) { return -ENODEV; }
#endif

#if IS_ENABLED(CONFIG_KK_SENSOR_OKUMA)
int kk_sensor_soc_max(int *soc_mc, bool *gecerli);
#else
static inline int kk_sensor_soc_max(int *soc_mc, bool *gecerli) { return -ENODEV; }
#endif

#endif /* KK_OTG_H */
