/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu GPU-2: "dur, tekrar yok" modu (yalniz karakutu,kirin710-mali compatible'inda).
 * Ilk hata olayinda (reset yok, is zaman asimi, is hatasi, MMU terminal hatasi, GPU hatasi) kesmeler maskelenir,
 * GPU runtime suspend ile kapatilir (PWROFF + guc alani IPC disable) ve yeniden guc acilmaz.
 */
#ifndef __PANFROST_KK_H__
#define __PANFROST_KK_H__

#include <linux/types.h>

struct panfrost_device;

/* DUR verildi mi (yalniz kk modunda) */
bool panfrost_kk_dur_aktif(struct panfrost_device *pfdev);
/*
 * Ilk olay: true doner, kesmeleri maskeler (GPU o anda gucludur), kapat ise is kuyruguyla kapatmayi baslatir.
 * Sonraki cagrilar false doner ve donanima dokunmaz. kk modu degilse hep false.
 */
bool panfrost_kk_dur(struct panfrost_device *pfdev, const char *neden, bool kapat);
void panfrost_kk_init(struct panfrost_device *pfdev);
void panfrost_kk_fini(struct panfrost_device *pfdev);

#endif
