/* SPDX-License-Identifier: GPL-2.0 */
/*
 * G105 (M-A2 T1-T4): decisions of the secboot image loader, kept free of kernel calls so that a host unit
 * test can include this file. The values are the 4.9 v5.4 ones:
 *   - addresses: modem/config/product/kirin710/config/product_config_drv.h:856-908 (gcc -E checked):
 *     MCORE 0x20000000 + 0x8300000, TLPHY 0x28300000 + 0x600000, MCORE_DTS 0x28940000 + 0x80000,
 *     secure modem window 0x20000000 + 0x9500000 (= DT modem-s, no-map, "reserved" on the daily image);
 *     MDDR_FAMA(x) = x on this SoC (bsp_ddr.h:81-83);
 *   - chunking and load position: drv/loadm/load_image.c:78 (1 MB), :85 (VRL 4 KB), :554-650;
 *   - image ids: teek_client_id.h SVC_SECBOOT_IMG_TYPE without CONFIG_HISI_SECBOOT_IMG (MODEM 0, DSP 2,
 *     MODEM_DTB 7).
 */
#ifndef KK_TZ_MODEM_H
#define KK_TZ_MODEM_H

#ifdef __KERNEL__
#include <linux/types.h>
#include "teek_client_type.h"
/* teek_client_api.c: the 4.9 loader's single secboot session (load_session/load_context) */
int kk_tz_sb_ac(uint32_t *sonuc, uint32_t *koken, uint32_t *oturum_id);
int kk_tz_sb_cagir(uint32_t cmd, TEEC_Operation *op, uint32_t *sonuc, uint32_t *koken);
int kk_tz_sb_kapat(void);
bool kk_tz_sb_acik(void);
#else
#include <stdint.h>
typedef uint32_t u32;
typedef uint64_t u64;
#endif

#define KK_SB_BUFLEN		0x100000u	/* SECBOOT_BUFLEN */
#define KK_SB_VRL		0x1000u		/* VRL_SIZE */
#define KK_SB_MODEM_S_BAS	0x20000000ull
#define KK_SB_MODEM_S_SON	0x29500000ull	/* DDR_MEM_ADDR + DDR_SECMEM_SIZE */
#define KK_SB_4G		0x100000000ull

/* secboot TA commands (teek_client_id.h SVC_SECBOOT_CMD_ID) */
#define KK_SB_CMD_RESET		4u	/* SECBOOT_CMD_ID_RESET_IMAGE */
#define KK_SB_CMD_VRL		5u	/* SECBOOT_CMD_ID_COPY_VRL_TYPE */
#define KK_SB_CMD_VERI		6u	/* SECBOOT_CMD_ID_COPY_DATA_TYPE */
#define KK_SB_CMD_DOGRULA	7u	/* SECBOOT_CMD_ID_VERIFY_DATA_TYPE */

enum { KK_SB_MODEM = 0, KK_SB_DSP = 2, KK_SB_DTB = 7 };

/*
 * board_id_udp_masked of this board, from the desk only (plan G105: 0x1080E2D4 is not read): the 4.9 live
 * device tree (work/g22/cihaz-fdt.dtb) has /hisi,modem_id = 38 65 74 00, and of the 394 entries in
 * sec_modem_dt.img exactly one (index 359: dtb 0x4800, vrl 0x1000) carries boardid 38 65 74 00.
 */
#define KK_SB_MODEM_ID		0x38657400u
#define KK_SB_DTB_GIRIS		359u
#define KK_SB_DTB_GIRIS_SAYI	394u
#define KK_SB_DTB_GIRIS_BOY	40u		/* struct modem_dt_entry_t (modem_dtb.h:66-75) */
#define KK_SB_DTB_BASLIK_BOY	12u		/* struct modem_dt_table_t */

/* file sizes of the modem_fw RAM copy (work/g104/modem/T1-T4-MASA.md §2; sha256 checked in user space) */
#define KK_SB_BOY_PHY		5662976u
#define KK_SB_BOY_DT		8896512u
#define KK_SB_BOY_MODEM		16519040u

/* 4.9 modem_dt.img selection: sec_id[0..3] = modem_id bits 31..24, 23..16, 15..8, 7..0 (load_image.c:869-872) */
static inline int kk_sb_giris_esit(const unsigned char b[4], u32 modem_id)
{
	return b[0] == ((modem_id >> 24) & 0xff) && b[1] == ((modem_id >> 16) & 0xff) &&
	       b[2] == ((modem_id >> 8) & 0xff) && b[3] == (modem_id & 0xff);
}

/*
 * Load position of the current chunk, literally load_image.c:613-635 without cold patches
 * (patch_status != PUT_PATCH): evaluated on every chunk with the bytes still remaining; once non-zero it stays.
 *   MODEM: ddr_size - remaining (on the first chunk = ddr_size - image size), DSP: 0, MODEM_DTB: ddr_size - remaining.
 */
static inline u32 kk_sb_konum(u32 tip, u32 ddr, u32 kalan, u32 onceki)
{
	u32 k = onceki;

	if (!k) {
		if (tip == KK_SB_MODEM)
			k = kalan > ddr ? 0 : ddr - kalan;	/* get_img_load_position_offset */
		else if (tip == KK_SB_DSP)
			k = 0;
	}
	if (!k && tip == KK_SB_MODEM)
		k = ddr - kalan;
	if (!k && tip == KK_SB_DTB)
		k = ddr - kalan;
	return k;
}

/*
 * Every COPY_DATA is checked before it is sent (plan G105: a physical address above 4 GB or an unexpected one
 * stops the run before the call). Returns 0 when it may go:
 *   1 chunk size 0 or above 1 MB; 2 target beyond the image's DDR area; 3 image area outside modem-s;
 *   4 AP buffer (whole 1 MB) not below 4 GB or zero (all sums in 64 bit: no wrap).
 */
static inline int kk_sb_adres_denetle(u32 run, u32 ddr, u32 ofs, u32 n, u64 tampon)
{
	if (n == 0 || n > KK_SB_BUFLEN)
		return 1;
	if ((u64)ofs + n > ddr)
		return 2;
	if ((u64)run < KK_SB_MODEM_S_BAS || (u64)run + ddr > KK_SB_MODEM_S_SON)
		return 3;
	if (tampon == 0 || tampon + KK_SB_BUFLEN > KK_SB_4G)
		return 4;
	return 0;
}

#endif /* KK_TZ_MODEM_H */
