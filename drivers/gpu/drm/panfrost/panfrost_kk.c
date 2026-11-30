// SPDX-License-Identifier: GPL-2.0
/* Kara Kutu GPU-2: dur modu (bkz. panfrost_kk.h) */

#include <linux/atomic.h>
#include <linux/io.h>
#include <linux/pm_runtime.h>
#include <linux/workqueue.h>

#include "panfrost_device.h"
#include "panfrost_kk.h"
#include "panfrost_regs.h"

bool panfrost_kk_dur_aktif(struct panfrost_device *pfdev)
{
	return pfdev->comp->kk_dur && atomic_read(&pfdev->kk_dur);
}

static void panfrost_kk_dur_is(struct work_struct *w)
{
	struct panfrost_device *pfdev = container_of(w, struct panfrost_device, kk_dur_work);

	/* runtime suspend (dur modunda bosta denetimi atlanir): PWROFF + guc alani IPC disable */
	pm_runtime_force_suspend(pfdev->dev);
	dev_err(pfdev->dev, "kk: gpu2: DUR: GPU kapatildi; yeniden guc acilmayacak\n");
}

bool panfrost_kk_dur(struct panfrost_device *pfdev, const char *neden, bool kapat)
{
	if (!pfdev->comp->kk_dur)
		return false;
	if (atomic_cmpxchg(&pfdev->kk_dur, 0, 1))
		return false;

	/* ilk olay: GPU gucludur; yalniz kesme maskeleri sifirlanir */
	writel(0, pfdev->iomem + GPU_INT_MASK);
	writel(0, pfdev->iomem + JOB_INT_MASK);
	writel(0, pfdev->iomem + MMU_INT_MASK);
	dev_err(pfdev->dev, "kk: gpu2: DUR: %s; tekrar yok\n", neden);
	if (kapat)
		schedule_work(&pfdev->kk_dur_work);
	return true;
}

void panfrost_kk_init(struct panfrost_device *pfdev)
{
	atomic_set(&pfdev->kk_dur, 0);
	INIT_WORK(&pfdev->kk_dur_work, panfrost_kk_dur_is);
}

void panfrost_kk_fini(struct panfrost_device *pfdev)
{
	cancel_work_sync(&pfdev->kk_dur_work);
}
