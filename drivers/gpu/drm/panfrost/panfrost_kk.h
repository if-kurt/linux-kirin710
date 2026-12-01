/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu GPU-2: "dur, tekrar yok" modu (yalniz karakutu,kirin710-mali compatible'inda).
 * Ilk hata olayinda (reset yok, is zaman asimi, is hatasi, MMU terminal hatasi, GPU hatasi) kesmeler maskelenir,
 * GPU runtime PM ile kapatilir (G72: pm_runtime_force_suspend yok; bosa dusunce autosuspend -> PWROFF + guc alani IPC disable)
 * ve yeniden guc acilmaz.
 */
#ifndef __PANFROST_KK_H__
#define __PANFROST_KK_H__

#include <linux/types.h>

struct panfrost_device;

/* DUR verildi mi (yalniz kk modunda) */
bool panfrost_kk_dur_aktif(struct panfrost_device *pfdev);
/*
 * Ilk olay: true doner, kesmeleri maskeler (GPU o anda gucludur), kapat ise runtime PM'e autosuspend istegi verir (MMIO yok).
 * Sonraki cagrilar false doner ve donanima dokunmaz. kk modu degilse hep false.
 */
bool panfrost_kk_dur(struct panfrost_device *pfdev, const char *neden, bool kapat);
/* GPU gucluyse pm referansi alip true doner (MMIO guvenli); false ise yazmaca dokunma. birak: mark_last_busy + put_autosuspend */
bool panfrost_kk_gpu_tut(struct panfrost_device *pfdev);
void panfrost_kk_gpu_birak(struct panfrost_device *pfdev);
/* runtime suspend sonunda: DUR ise bir kez "GPU runtime PM ile kapatildi" yazar */
void panfrost_kk_dur_kapandi(struct panfrost_device *pfdev);
void panfrost_kk_init(struct panfrost_device *pfdev);
void panfrost_kk_fini(struct panfrost_device *pfdev);

#endif
