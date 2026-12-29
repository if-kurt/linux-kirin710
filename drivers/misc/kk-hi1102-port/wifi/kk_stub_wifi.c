// SPDX-License-Identifier: GPL-2.0
/*
 * kk_stub_wifi.c - Kara Kutu G43: hi1102_wifi modul aciklamasi.
 * Lisans: wifi/main/main.c:805 oal_module_license("GPL").
 */
#include <linux/module.h>
#ifdef CONFIG_KK_HI1102_M3C_AP
#include "oal_ext_if.h"
#include "hmac_user.h"

oal_void hmac_uapsd_update_user_para(oal_uint8 *puc_mac_hdr, oal_uint8 uc_sub_type,
				     oal_uint32 ul_msg_len, hmac_user_stru *pst_hmac_user)
{
	/* G183-A: AP U-APSD kapali (ek HCC TX yok) */
}
#endif

MODULE_DESCRIPTION("Hi1102 Wi-Fi (Kara Kutu ana hat portu, deneme)");
