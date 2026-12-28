/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G178-C: Titresim motoru (PMIC Hi6555v200 BOOST_LDO31) karar mantigi.
 * Saf C baslik — cekirdek surucusu (kk-titresim.c) ve masa birim testi paylasir.
 *
 * Kurallar (work/g177/TITRESIM-PLAN.md + G178-C onayi):
 *  - Tek darbe: 30..500 ms (1..29 ms -> 30 ms taban; >500 ms -> -EINVAL; 0 -> durdur).
 *  - Kayan 10 sn pencere kotasi: toplam <= 3000 ms acik.
 *  - Soguma: son kapanistan sonra >= 20 ms (off-on-delay).
 *  - VSET 0x66 (mask 0x07): zaten 0x05 (3,0 V) ise ASLA yazilmaz.
 */
#ifndef _KK_TITRESIM_KARAR_H
#define _KK_TITRESIM_KARAR_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdint.h>
#include <stdbool.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#endif

#define KK_TIT_REG_CTRL		0x2Eu	/* LDO31_ONOFF_CTRL, bit 0 */
#define KK_TIT_REG_VSET		0x66u	/* LDO31_VSET, bit [2:0] */
#define KK_TIT_CTRL_MASK	0x01u
#define KK_TIT_VSET_MASK	0x07u
#define KK_TIT_VSET_3V0		0x05u	/* 3000 mV (DT min=max) */

#define KK_TIT_MIN_MS		10u
#define KK_TIT_MAX_MS		500u
#define KK_TIT_SOGUMA_MS	20u
#define KK_TIT_PENCERE_MS	10000u
#define KK_TIT_KOTA_MS		3000u
#define KK_TIT_KOTA_SLOT	64u

enum kk_tit_sonuc {
	KK_TIT_OK = 0,
	KK_TIT_DURDUR = 1,
	KK_TIT_RED_SINIR = -22,		/* -EINVAL */
	KK_TIT_RED_KOTA = -16,		/* -EBUSY */
	KK_TIT_RED_SOGUMA = -11,	/* -EAGAIN */
	KK_TIT_RED_KILIT = -5,		/* -EIO */
};

struct kk_tit_kayit {
	u64 bas_ms;
	u32 sure_ms;
};

struct kk_tit_kota {
	struct kk_tit_kayit slot[KK_TIT_KOTA_SLOT];
	u32 bas;
	u32 say;
	u64 son_kapanis_ms;
	u8 kilitli;
};

static inline bool kk_tit_vset_uygun(u8 reg66)
{
	return (reg66 & KK_TIT_VSET_MASK) == KK_TIT_VSET_3V0;
}

static inline bool kk_tit_reg_izinli(u32 reg, bool vset_gerekli)
{
	if (reg == KK_TIT_REG_CTRL)
		return true;
	if (vset_gerekli && reg == KK_TIT_REG_VSET)
		return true;
	return false;
}

static inline u8 kk_tit_ctrl_yeni(u8 eski_2e, bool ac)
{
	if (ac)
		return (u8)((eski_2e & ~KK_TIT_CTRL_MASK) | KK_TIT_CTRL_MASK);
	return (u8)(eski_2e & ~KK_TIT_CTRL_MASK);
}

static inline bool kk_tit_geri_ok_ctrl(u8 okunan_2e, bool beklenen_ac)
{
	return ((okunan_2e & KK_TIT_CTRL_MASK) != 0) == beklenen_ac;
}

/* [simdi - 10000, simdi] penceresindeki toplam acik sureyi hesaplar */
static inline u32 kk_tit_pencere_ms(const struct kk_tit_kota *k, u64 simdi_ms)
{
	u32 i, top = 0;
	u64 esik = (simdi_ms > KK_TIT_PENCERE_MS) ? (simdi_ms - KK_TIT_PENCERE_MS) : 0;

	for (i = 0; i < k->say; i++) {
		const struct kk_tit_kayit *e = &k->slot[(k->bas + i) % KK_TIT_KOTA_SLOT];
		u64 bit = e->bas_ms + e->sure_ms;

		if (bit <= esik)
			continue;
		if (e->bas_ms >= esik)
			top += e->sure_ms;
		else
			top += (u32)(bit - esik);
	}
	return top;
}

static inline void kk_tit_pencere_budama(struct kk_tit_kota *k, u64 simdi_ms)
{
	u64 esik = (simdi_ms > KK_TIT_PENCERE_MS) ? (simdi_ms - KK_TIT_PENCERE_MS) : 0;

	while (k->say > 0) {
		const struct kk_tit_kayit *e = &k->slot[k->bas];

		if (e->bas_ms + e->sure_ms > esik)
			break;
		k->bas = (k->bas + 1) % KK_TIT_KOTA_SLOT;
		k->say--;
	}
}

static inline int kk_tit_istek_denetle(struct kk_tit_kota *k, u32 istek_ms, u64 simdi_ms,
				       bool su_an_acik, u32 *etkin_ms_out)
{
	u32 etkin, top;

	if (k->kilitli)
		return KK_TIT_RED_KILIT;
	if (istek_ms == 0) {
		if (etkin_ms_out)
			*etkin_ms_out = 0;
		return KK_TIT_DURDUR;
	}
	if (istek_ms > KK_TIT_MAX_MS)
		return KK_TIT_RED_SINIR;
	etkin = (istek_ms < KK_TIT_MIN_MS) ? KK_TIT_MIN_MS : istek_ms;

	if (!su_an_acik && k->son_kapanis_ms > 0 && simdi_ms >= k->son_kapanis_ms &&
	    (simdi_ms - k->son_kapanis_ms) < KK_TIT_SOGUMA_MS)
		return KK_TIT_RED_SOGUMA;

	kk_tit_pencere_budama(k, simdi_ms);
	top = kk_tit_pencere_ms(k, simdi_ms);
	if (top + etkin > KK_TIT_KOTA_MS)
		return KK_TIT_RED_KOTA;

	if (etkin_ms_out)
		*etkin_ms_out = etkin;
	return KK_TIT_OK;
}

static inline void kk_tit_kota_ekle(struct kk_tit_kota *k, u64 bas_ms, u32 sure_ms)
{
	u32 idx;

	if (sure_ms == 0)
		return;
	if (k->say == KK_TIT_KOTA_SLOT) {
		k->bas = (k->bas + 1) % KK_TIT_KOTA_SLOT;
		k->say--;
	}
	idx = (k->bas + k->say) % KK_TIT_KOTA_SLOT;
	k->slot[idx].bas_ms = bas_ms;
	k->slot[idx].sure_ms = sure_ms;
	k->say++;
}

#endif /* _KK_TITRESIM_KARAR_H */
