/* SPDX-License-Identifier: GPL-2.0 */
/* Kara Kutu G156-C (Faz 4, 5 V adaptor tanima): cekirdek ici ortak arayuz. */
#ifndef KK_FAZ4_H
#define KK_FAZ4_H

#include <linux/types.h>
#include "kk-hi6523.h"
#include "kk-sarj.h"

struct device;
struct device_node;

#if IS_ENABLED(CONFIG_KK_FAZ4)
#include "kk-faz4-karar.h"

void kk_faz4_dt(const struct device_node *np);
bool kk_faz4_bc_acik(void);
void kk_faz4_bc_sonuc(int tip);
void kk_faz4_bc_kaydet(int (*fn)(void *ctx), void *ctx);
void kk_faz4_bc_birak(void);
void kk_faz4_vbus_kaydet(void (*fn)(void *ctx, int vbus), void *ctx);
void kk_faz4_vbus_birak(void);
int kk_faz4_tavan_ma(void);
bool kk_faz4_dcp_kesin(void);
int kk_faz4_baslat(struct device *dev, const struct kk_sarj_arka *a,
		   int (*bayrak)(void *ctx), void *bayrak_ctx);
void kk_faz4_durdur(void);
int kk_faz4_durum_yaz(char *buf, size_t n);
#else
static inline void kk_faz4_dt(const struct device_node *np) { }
static inline bool kk_faz4_bc_acik(void) { return false; }
static inline void kk_faz4_bc_sonuc(int tip) { }
static inline void kk_faz4_bc_kaydet(int (*fn)(void *ctx), void *ctx) { }
static inline void kk_faz4_bc_birak(void) { }
static inline void kk_faz4_vbus_kaydet(void (*fn)(void *ctx, int vbus), void *ctx) { }
static inline void kk_faz4_vbus_birak(void) { }
static inline int kk_faz4_tavan_ma(void) { return KK_HI_IIN_TAVAN; }
static inline bool kk_faz4_dcp_kesin(void) { return false; }
static inline int kk_faz4_baslat(struct device *dev, const struct kk_sarj_arka *a,
				 int (*bayrak)(void *ctx), void *bayrak_ctx) { return 0; }
static inline void kk_faz4_durdur(void) { }
static inline int kk_faz4_durum_yaz(char *buf, size_t n) { return 0; }
#endif

#endif /* KK_FAZ4_H */
