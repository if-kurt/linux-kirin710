// SPDX-License-Identifier: GPL-2.0
/* Kara Kutu GPU-2: dur modu (bkz. panfrost_kk.h) */

#include <linux/atomic.h>
#include <linux/io.h>
#include <linux/pm_runtime.h>

#include "panfrost_device.h"
#include "panfrost_kk.h"
#include "panfrost_regs.h"

bool panfrost_kk_dur_aktif(struct panfrost_device *pfdev)
{
	return pfdev->comp->kk_dur && atomic_read(&pfdev->kk_dur);
}

/*
 * G72: DUR'da guc yalniz runtime PM / genpd yoluyla kapanir (panfrost_device_runtime_suspend -> genpd power_off).
 * pm_runtime_force_suspend() kullanilmaz: pm_runtime_disable() disable_depth'i artirir, pm_runtime_active() kapali GPU icin
 * de true doner ve panfrost_mmu_flush_range kapali GPU'ya MMIO yapar (G71 G6 SError).
 */
void panfrost_kk_dur_kapandi(struct panfrost_device *pfdev)
{
	if (panfrost_kk_dur_aktif(pfdev) && !atomic_xchg(&pfdev->kk_dur_log, 1))
		dev_err(pfdev->dev, "kk: gpu2: DUR: GPU runtime PM ile kapatildi\n");
}

/*
 * GPU gucluyse (runtime PM ACTIVE) bir pm referansi alir ve true doner; panfrost_kk_gpu_birak() birakir.
 * false: GPU guc alani kapali/kapaniyor (or. guc alani kendi DUR'unda alani kapatti): yazmaca dokunma.
 */
bool panfrost_kk_gpu_tut(struct panfrost_device *pfdev)
{
	return pm_runtime_get_if_active(pfdev->dev) > 0;
}

void panfrost_kk_gpu_birak(struct panfrost_device *pfdev)
{
	pm_runtime_mark_last_busy(pfdev->dev);
	pm_runtime_put_autosuspend(pfdev->dev);
}

bool panfrost_kk_dur(struct panfrost_device *pfdev, const char *neden, bool kapat)
{
	bool tut = false;

	if (!pfdev->comp->kk_dur)
		return false;
	if (atomic_cmpxchg(&pfdev->kk_dur, 0, 1))
		return false;

	/*
	 * ilk olay: GPU gucludur; yalniz kesme maskeleri sifirlanir. kapat=false cagrisi resume icinden gelir (alan
	 * acildi); kapat=true cagrilari (IRQ/zaman asimi) icin GPU'nun gucluyken yazildigi dogrulanir: alan kendi DUR'unda
	 * kapatmis olabilir (hw_submit resume hatasi -> is zaman asimi).
	 */
	if (!kapat || (tut = panfrost_kk_gpu_tut(pfdev))) {
		writel(0, pfdev->iomem + GPU_INT_MASK);
		writel(0, pfdev->iomem + JOB_INT_MASK);
		writel(0, pfdev->iomem + MMU_INT_MASK);
	} else {
		dev_err(pfdev->dev, "kk: gpu2: DUR: GPU kapali; kesme maskesi yazilmadi\n");
	}
	dev_err(pfdev->dev, "kk: gpu2: DUR: %s; tekrar yok\n", neden);
	/* G72: kapatma istegi yalniz runtime PM'e (MMIO yok); kullanim sayaci > 0 ise is bitince put_autosuspend kapatir */
	if (kapat) {
		pm_runtime_mark_last_busy(pfdev->dev);
		pm_request_autosuspend(pfdev->dev);
	}
	if (tut)
		panfrost_kk_gpu_birak(pfdev);
	return true;
}

void panfrost_kk_init(struct panfrost_device *pfdev)
{
	atomic_set(&pfdev->kk_dur, 0);
	atomic_set(&pfdev->kk_dur_log, 0);
}

void panfrost_kk_fini(struct panfrost_device *pfdev)
{
	/* G72: is kuyrugu yok (kapatma runtime PM'de) */
}
