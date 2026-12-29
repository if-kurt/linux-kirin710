/* SPDX-License-Identifier: GPL-2.0 */
/* Kara Kutu G182: Huawei FCP 9 V hizli sarj (hi6523 I2C6 0x6B) cekirdek arayuzu. */
#ifndef KK_FCP_H
#define KK_FCP_H

#include <linux/types.h>
#include "kk-hi6523.h"

struct device;

#if IS_ENABLED(CONFIG_KK_FCP_9V)
int kk_fcp_bagla(struct device *dev, void *ctx,
		 int (*oku)(void *ctx, u8 reg, u8 *val),
		 int (*yaz)(void *ctx, u8 reg, u8 val));
void kk_fcp_ayir(void);
void kk_fcp_mux_kaydet(int (*fn)(void *ctx, bool ac), bool (*gadget_fn)(void *ctx), void *ctx);
void kk_fcp_mux_birak(void);
bool kk_fcp_aktif(void);
int kk_fcp_ichg_tavan_ma(void);
void kk_fcp_sigorta(void);
#else
static inline int kk_fcp_bagla(struct device *dev, void *ctx,
			       int (*oku)(void *ctx, u8 reg, u8 *val),
			       int (*yaz)(void *ctx, u8 reg, u8 val)) { return 0; }
static inline void kk_fcp_ayir(void) { }
static inline void kk_fcp_mux_kaydet(int (*fn)(void *ctx, bool ac),
				     bool (*gadget_fn)(void *ctx), void *ctx) { }
static inline void kk_fcp_mux_birak(void) { }
static inline bool kk_fcp_aktif(void) { return false; }
static inline int kk_fcp_ichg_tavan_ma(void) { return KK_HI_ICHG_TAVAN; }
static inline void kk_fcp_sigorta(void) { }
#endif

#endif /* KK_FCP_H */
