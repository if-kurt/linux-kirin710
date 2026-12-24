/* SPDX-License-Identifier: GPL-2.0 */
/*
 * kk-i2c4-karar.h (G150 Part C): i2c4 (0xfdf0d000, fusb302 @0x22) kapisi karar & 4-girdilik beyaz liste.
 * Kaynak: 4.9 stok DT (p30.dts:4484-4500, 9661-9668, 705-718, 2017-2041) + DTO (p30-dto-1e78.dts:14690-14693):
 *  - PERI CRG 0xfff35000: PEREN2 +0x20, PERCLKEN2 +0x28, PERSTAT2 +0x2c, PERRSTDIS2 +0x7c, PERRSTSTAT2 +0x80;
 *    bit 27 (0x08000000).
 *  - iomg 0xe896c048/04c (gpio025/026_pmx_func = 1).
 *  - iocg 0xe896c850/854 (gpio025/026_cfg_func: maske 0x73 -> 0x10; ASLA yazilmaz).
 *  - i2c4 0xfdf0d000, IC_ENABLE_STATUS +0x9c, GIC_SPI 82 (0x52).
 * Acilista YAZMA YOK; yazmalar yalniz sysfs 'ac' komutuyla, her yazmada geri okuma.
 */
#ifndef KK_I2C4_KARAR_H
#define KK_I2C4_KARAR_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/kernel.h>
typedef u32 kk_i4_u32;
typedef u64 kk_i4_u64;
#else
#include <stdint.h>
#include <stdio.h>
typedef uint32_t kk_i4_u32;
typedef uint64_t kk_i4_u64;
#endif

#define KK_I4_CRG_TABAN		0xfff35000ULL
#define KK_I4_PMX_TABAN		0xe896c048ULL
#define KK_I4_CFG_TABAN		0xe896c850ULL
#define KK_I4_I2C_TABAN		0xfdf0d000ULL

#define KK_I4_CRG_BOY		0x84u
#define KK_I4_PIN_BOY		0x8u
#define KK_I4_PEREN2		0x020u
#define KK_I4_PERCLKEN2		0x028u
#define KK_I4_PERSTAT2		0x02cu
#define KK_I4_PERRSTDIS2	0x07cu
#define KK_I4_PERRSTSTAT2	0x080u
#define KK_I4_BIT		0x08000000u	/* BIT(27) */
#define KK_I4_PMX_FONK		1u
#define KK_I4_CFG_MASKE		0x73u
#define KK_I4_CFG_49		0x10u
#define KK_I4_IC_ENABLE_STATUS	0x9cu

enum { KK_I4_B_CRG = 0, KK_I4_B_PMX = 1, KK_I4_B_CFG = 2 };

#define KK_I4_P_SAAT	0x1
#define KK_I4_P_RESET	0x2
#define KK_I4_P_PMX0	0x4
#define KK_I4_P_PMX1	0x8
#define KK_I4_DUR_PMX	(-1)
#define KK_I4_DUR_CFG	(-2)

struct kk_i4_oku {
	kk_i4_u32 clken2, stat2, rst2, pmx[2], cfg[2];
};

static inline int kk_i4_taban_ok(kk_i4_u64 crg, kk_i4_u64 crg_boy,
				 kk_i4_u64 pmx, kk_i4_u64 pmx_boy,
				 kk_i4_u64 cfg, kk_i4_u64 cfg_boy,
				 kk_i4_u64 i2c)
{
	if (crg_boy < KK_I4_CRG_BOY || pmx_boy < KK_I4_PIN_BOY || cfg_boy < KK_I4_PIN_BOY)
		return 0;
	return crg == KK_I4_CRG_TABAN && pmx == KK_I4_PMX_TABAN &&
	       cfg == KK_I4_CFG_TABAN && i2c == KK_I4_I2C_TABAN;
}

static inline int kk_i4_plan(const struct kk_i4_oku *o)
{
	int i, p = 0;

	for (i = 0; i < 2; i++) {
		if (o->pmx[i] != 0 && o->pmx[i] != KK_I4_PMX_FONK)
			return KK_I4_DUR_PMX;
		if ((o->cfg[i] & KK_I4_CFG_MASKE) != KK_I4_CFG_49)
			return KK_I4_DUR_CFG;
	}
	if (!(o->stat2 & KK_I4_BIT))
		p |= KK_I4_P_SAAT;
	if (o->rst2 & KK_I4_BIT)
		p |= KK_I4_P_RESET;
	if (o->pmx[0] == 0)
		p |= KK_I4_P_PMX0;
	if (o->pmx[1] == 0)
		p |= KK_I4_P_PMX1;
	return p;
}

/* DERLENMIS 4-GIRDILIK BEYAZ LISTE (Y10): PEREN2/PERRSTDIS2 <- BIT(27), iomg 0x048/0x04c <- 1 */
static inline int kk_i4_yazma_izinli(int blok, kk_i4_u32 off, kk_i4_u32 val)
{
	if (blok == KK_I4_B_CRG)
		return (off == KK_I4_PEREN2 || off == KK_I4_PERRSTDIS2) && val == KK_I4_BIT;
	if (blok == KK_I4_B_PMX)
		return (off == 0u || off == 4u) && val == KK_I4_PMX_FONK;
	return 0;
}

static inline int kk_i4_g5_okunur(kk_i4_u32 stat2, kk_i4_u32 rst2)
{
	return (stat2 & KK_I4_BIT) && !(rst2 & KK_I4_BIT);
}

struct kk_i4_io {
	void *ctx;
	kk_i4_u32 (*rd)(void *ctx, int blok, kk_i4_u32 off);
	void (*wr)(void *ctx, int blok, kk_i4_u32 off, kk_i4_u32 val);
	void (*log)(void *ctx, const char *satir);
};

#define kk_i4_log(io, ...) do { \
	if ((io) && (io)->log) { \
		char _s[224]; \
		snprintf(_s, sizeof(_s), __VA_ARGS__); \
		(io)->log((io)->ctx, _s); \
	} \
} while (0)

static inline int kk_i4_yaz(const struct kk_i4_io *io, int blok, kk_i4_u32 off,
			    kk_i4_u32 val, unsigned int *yazma)
{
	if (!kk_i4_yazma_izinli(blok, off, val))
		return -1;
	io->wr(io->ctx, blok, off, val);
	(*yazma)++;
	return 0;
}

static inline int kk_i4_hazirla(const struct kk_i4_io *io, int plan, unsigned int *yazma)
{
	kk_i4_u32 once, sonra;
	int i;

	if (plan < 0)
		return -1;
	if (plan & KK_I4_P_SAAT) {
		once = io->rd(io->ctx, KK_I4_B_CRG, KK_I4_PERSTAT2);
		if (!(once & KK_I4_BIT)) {
			if (kk_i4_yaz(io, KK_I4_B_CRG, KK_I4_PEREN2, KK_I4_BIT, yazma))
				return -1;
			sonra = io->rd(io->ctx, KK_I4_B_CRG, KK_I4_PERSTAT2);
			kk_i4_log(io, "YAZMA %u: CRG PEREN2 <- 0x%08x; PERSTAT2 0x%08x -> 0x%08x",
				  *yazma, KK_I4_BIT, once, sonra);
			if (!(sonra & KK_I4_BIT))
				return -2;
		}
	}
	if (plan & KK_I4_P_RESET) {
		once = io->rd(io->ctx, KK_I4_B_CRG, KK_I4_PERRSTSTAT2);
		if (once & KK_I4_BIT) {
			if (kk_i4_yaz(io, KK_I4_B_CRG, KK_I4_PERRSTDIS2, KK_I4_BIT, yazma))
				return -1;
			sonra = io->rd(io->ctx, KK_I4_B_CRG, KK_I4_PERRSTSTAT2);
			kk_i4_log(io, "YAZMA %u: CRG PERRSTDIS2 <- 0x%08x; PERRSTSTAT2 0x%08x -> 0x%08x",
				  *yazma, KK_I4_BIT, once, sonra);
			if (sonra & KK_I4_BIT)
				return -3;
		}
	}
	for (i = 0; i < 2; i++) {
		int b = i ? KK_I4_P_PMX1 : KK_I4_P_PMX0;
		kk_i4_u32 off = (kk_i4_u32)(i * 4);

		if (!(plan & b))
			continue;
		once = io->rd(io->ctx, KK_I4_B_PMX, off);
		if (once != KK_I4_PMX_FONK) {
			if (kk_i4_yaz(io, KK_I4_B_PMX, off, KK_I4_PMX_FONK, yazma))
				return -1;
			sonra = io->rd(io->ctx, KK_I4_B_PMX, off);
			kk_i4_log(io, "YAZMA %u: iomg +0x%x <- %u; 0x%x -> 0x%x",
				  *yazma, 0x48u + off, KK_I4_PMX_FONK, once, sonra);
			if (sonra != KK_I4_PMX_FONK)
				return -4;
		}
	}
	return 0;
}

#endif /* KK_I2C4_KARAR_H */
