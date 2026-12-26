// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G168: NXP PN553 NFC driver on Kirin 710 (I2C4 @ 0x28).
 *
 * Safety invariants:
 *  - Probe performs ZERO hardware writes and leaves NFC powered OFF (VEN=0).
 *  - DLOAD (gpio28.4) is strictly read-only and verified == 0 before power-on;
 *    firmware download mode is never entered (ioctl arg 2 -> -EPERM).
 *  - HISEE / eSE (NCI GID 0x02, NFCEE connections, non-DH listen routing,
 *    proprietary eSE/SWP commands) are blocked in kernel write() with -EPERM.
 *  - Shares gpio18 PL061 bank (SPI 102) cleanly with kk-tus-k3 via IRQF_SHARED
 *    and kk_g18_pl_lock; touches ONLY bit 3 (IRQ).
 *  - Reboot notifier drives VEN=0 on shutdown/restart.
 */
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/poll.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include "kk-pn553-karar.h"

extern spinlock_t kk_g18_pl_lock;

#define KK_NFC_KAYIT_MAX	32
#define KK_NFC_I2C_DENEME	3

struct kk_nfc_yazma {
	const char *ne;
	unsigned int adres;
	unsigned int deger;
	unsigned int geri;
	unsigned long up_ms;
};

struct kk_nfc_dev {
	struct i2c_client *client;
	struct device *dev;
	struct miscdevice mdev;
	void __iomem *crg, *sc, *iomg_ven, *g6, *g18, *g28;
	struct mutex kilit;		/* power/state transitions */
	struct mutex io_kilit;		/* serialized NCI read/write */
	wait_queue_head_t read_wq;
	struct notifier_block nb_reboot;
	bool acik;
	bool irq_kayitli;
	bool clk_out0_iste;		/* optional SCTRL clk_out0 (0 = PMU auto) */
	bool clk_out0_actik;		/* we enabled clk_out0 and must disable it */
	bool link_var;
	unsigned int tx_say, rx_say, irq_say, red_say, hata_say;
	struct kk_nfc_yazma kayit[KK_NFC_KAYIT_MAX];
	unsigned int n_kayit;
};

static struct kk_nfc_dev *kk_nfc_tek;

static unsigned long kk_nfc_ms(void)
{
	return jiffies_to_msecs(jiffies - INITIAL_JIFFIES);
}

static void kk_nfc_kaydet(struct kk_nfc_dev *d, const char *ne,
			  unsigned int adres, unsigned int deger, unsigned int geri)
{
	struct kk_nfc_yazma *y;

	if (d->n_kayit >= KK_NFC_KAYIT_MAX) {
		d->n_kayit++;
		return;
	}
	y = &d->kayit[d->n_kayit++];
	y->ne = ne;
	y->adres = adres;
	y->deger = deger;
	y->geri = geri;
	y->up_ms = kk_nfc_ms();
}

static noinline int kk_nfc_mmio_yaz(struct kk_nfc_dev *d, int blok,
				    void __iomem *base, unsigned int fiz,
				    u32 ofs, u32 val, const char *ne,
				    bool geri_oku)
{
	u32 g = 0xffffffffU;

	if (WARN_ON(!kk_nfc_mmio_izinli(blok, ofs, val)))
		return -EPERM;
	writel(val, base + ofs);
	if (geri_oku)
		g = readl(base + ofs);
	kk_nfc_kaydet(d, ne, fiz + ofs, val, g);
	return 0;
}

static bool kk_nfc_irq_yuksek(struct kk_nfc_dev *d)
{
	if (!d->g18)
		return false;
	return !!(readl(d->g18 + KK_NFC_PL_DATA(KK_NFC_IRQ_PIN)) & BIT(KK_NFC_IRQ_PIN));
}

static void kk_nfc_irq_maskele(struct kk_nfc_dev *d)
{
	unsigned long fl;
	u32 v;

	if (!d->g18)
		return;
	spin_lock_irqsave(&kk_g18_pl_lock, fl);
	v = readl(d->g18 + KK_NFC_PL_IE) & ~BIT(KK_NFC_IRQ_PIN) & 0xffU;
	if (kk_nfc_mmio_izinli(KK_NFC_B_G18, KK_NFC_PL_IE, v))
		writel(v, d->g18 + KK_NFC_PL_IE);
	spin_unlock_irqrestore(&kk_g18_pl_lock, fl);
}

static void kk_nfc_irq_ac(struct kk_nfc_dev *d)
{
	unsigned long fl;
	u32 v;

	if (!d->g18 || !d->acik)
		return;
	spin_lock_irqsave(&kk_g18_pl_lock, fl);
	v = (readl(d->g18 + KK_NFC_PL_IE) | BIT(KK_NFC_IRQ_PIN)) & 0xffU;
	if (kk_nfc_mmio_izinli(KK_NFC_B_G18, KK_NFC_PL_IE, v))
		writel(v, d->g18 + KK_NFC_PL_IE);
	spin_unlock_irqrestore(&kk_g18_pl_lock, fl);
}

static irqreturn_t kk_nfc_irq_handler(int irq, void *dev_id)
{
	struct kk_nfc_dev *d = dev_id;
	u32 mis;

	if (!d->g18 || !d->acik)
		return IRQ_NONE;
	mis = readl(d->g18 + KK_NFC_PL_MIS) & 0xffU;
	if (!(mis & BIT(KK_NFC_IRQ_PIN)))
		return IRQ_NONE;

	/* Level-high IRQ: mask bit 3 until user space reads the NCI frame */
	kk_nfc_irq_maskele(d);
	d->irq_say++;
	wake_up_interruptible(&d->read_wq);
	return IRQ_HANDLED;
}

static int kk_nfc_ven_yaz(struct kk_nfc_dev *d, int val)
{
	u32 v = val ? BIT(KK_NFC_VEN_PIN) : 0U;
	int r;

	r = kk_nfc_mmio_yaz(d, KK_NFC_B_G6, d->g6, (unsigned int)KK_NFC_G6_FIZ,
			    KK_NFC_PL_DATA(KK_NFC_VEN_PIN), v,
			    val ? "ven-1" : "ven-0", true);
	if (r)
		return r;
	if ((readl(d->g6 + KK_NFC_PL_DATA(KK_NFC_VEN_PIN)) & BIT(KK_NFC_VEN_PIN)) != v) {
		dev_err(d->dev, "kk: nfc: VEN=%d geri okuma tutmadi\n", val);
		return -EIO;
	}
	return 0;
}

static int kk_nfc_kapat_kilitli(struct kk_nfc_dev *d)
{
	int r = 0;

	kk_nfc_irq_maskele(d);
	d->acik = false;
	wake_up_interruptible(&d->read_wq);

	if (d->irq_kayitli && d->client->irq > 0) {
		free_irq(d->client->irq, d);
		d->irq_kayitli = false;
	}

	/* Cut chip power via VEN=0 if gpio6 clock is open */
	if (d->crg && d->g6 && (readl(d->crg + KK_NFC_CRG_PERSTAT1) & KK_NFC_CRG_G6_BIT)) {
		r = kk_nfc_ven_yaz(d, 0);
		msleep(20);
	}

	/* Restore clk_out0 if we enabled it */
	if (d->clk_out0_actik && d->sc) {
		kk_nfc_mmio_yaz(d, KK_NFC_B_SCTRL, d->sc, (unsigned int)KK_NFC_SCTRL_FIZ,
				KK_NFC_SC_DIS0, KK_NFC_SC_CLKOUT0_BIT, "clk_out0-off", false);
		d->clk_out0_actik = false;
	}

	dev_info(d->dev, "kk: nfc: kapatildi (VEN=0, besleme kesik)\n");
	return r;
}

static int kk_nfc_ac_kilitli(struct kk_nfc_dev *d)
{
	u32 v, st1, st_g18, ack_g18, st_g28, pmx, dload;
	unsigned long fl;
	int i, r;

	if (d->acik)
		return 0;

	/* 1. Verify gpio051 (VEN) pinmux is GPIO (0) — never modify pinmux */
	pmx = readl(d->iomg_ven + KK_NFC_IOMG_VEN_OFS);
	if (pmx != 0U) {
		dev_err(d->dev, "kk: nfc: DUR: gpio051 pinmux=0x%x (beklenen 0)\n", pmx);
		return -EIO;
	}

	/* 2. Verify DLOAD (gpio28.4) == 0 (strictly read-only!) */
	st_g28 = readl(d->sc + KK_NFC_SC_EN0_ST);
	if (st_g28 & KK_NFC_SC_G28_BIT) {
		dload = readl(d->g28 + KK_NFC_PL_DATA(KK_NFC_DLOAD_PIN)) & BIT(KK_NFC_DLOAD_PIN);
		if (dload) {
			dev_err(d->dev, "kk: nfc: DUR: DLOAD(gpio28.4)=1! Acilmadi\n");
			return -EPERM;
		}
	}

	/* 3. Verify gpio18 clock is active (opened by bootloader / kk-tus-k3) */
	st_g18 = readl(d->sc + KK_NFC_SC_EN1_ST);
	ack_g18 = readl(d->sc + KK_NFC_SC_PERSTAT1);
	if (!(st_g18 & KK_NFC_SC_G18_BIT) || !(ack_g18 & KK_NFC_SC_G18_BIT)) {
		dev_err(d->dev, "kk: nfc: DUR: gpio18 saati kapali (1b8=%08x 1bc=%08x)\n",
			st_g18, ack_g18);
		return -EIO;
	}

	/* 4. Enable pclk_gpio6 (CRG +0x10 BIT(6)) if not already open */
	st1 = readl(d->crg + KK_NFC_CRG_PERSTAT1);
	if (!(st1 & KK_NFC_CRG_G6_BIT)) {
		r = kk_nfc_mmio_yaz(d, KK_NFC_B_CRG, d->crg, (unsigned int)KK_NFC_CRG_FIZ,
				    KK_NFC_CRG_PEREN1, KK_NFC_CRG_G6_BIT, "pclk_gpio6-on", false);
		if (r)
			return r;
		for (i = 0; i < 100; i++) {
			udelay(10);
			if (readl(d->crg + KK_NFC_CRG_PERSTAT1) & KK_NFC_CRG_G6_BIT)
				break;
		}
		if (!(readl(d->crg + KK_NFC_CRG_PERSTAT1) & KK_NFC_CRG_G6_BIT)) {
			dev_err(d->dev, "kk: nfc: DUR: pclk_gpio6 acilmadi\n");
			return -EIO;
		}
	}

	/* 5. Configure gpio18.3 as input, level-triggered active-HIGH, masked */
	spin_lock_irqsave(&kk_g18_pl_lock, fl);
	v = readl(d->g18 + KK_NFC_PL_IE) & ~BIT(KK_NFC_IRQ_PIN) & 0xffU;
	writel(v, d->g18 + KK_NFC_PL_IE);
	v = readl(d->g18 + KK_NFC_PL_DIR) & ~BIT(KK_NFC_IRQ_PIN) & 0xffU;
	writel(v, d->g18 + KK_NFC_PL_DIR);
	v = (readl(d->g18 + KK_NFC_PL_IS) | BIT(KK_NFC_IRQ_PIN)) & 0xffU;
	writel(v, d->g18 + KK_NFC_PL_IS);
	v = readl(d->g18 + KK_NFC_PL_IBE) & ~BIT(KK_NFC_IRQ_PIN) & 0xffU;
	writel(v, d->g18 + KK_NFC_PL_IBE);
	v = (readl(d->g18 + KK_NFC_PL_IEV) | BIT(KK_NFC_IRQ_PIN)) & 0xffU;
	writel(v, d->g18 + KK_NFC_PL_IEV);
	spin_unlock_irqrestore(&kk_g18_pl_lock, fl);
	kk_nfc_kaydet(d, "g18-cfg", (unsigned int)(KK_NFC_G18_FIZ + KK_NFC_PL_IEV),
		      v, readl(d->g18 + KK_NFC_PL_IEV) & 0xffU);

	if (d->client->irq > 0 && !d->irq_kayitli) {
		r = request_threaded_irq(d->client->irq, NULL, kk_nfc_irq_handler,
					 IRQF_SHARED | IRQF_ONESHOT, "kk-pn553", d);
		if (r) {
			dev_err(d->dev, "kk: nfc: irq %d kayit hatasi (%d)\n",
				d->client->irq, r);
			return r;
		}
		d->irq_kayitli = true;
	}

	/* 6. Optional clk_out0 (SCTRL +0x160 BIT(16)); default off (PMU hi6555v200 auto) */
	if (d->clk_out0_iste && !(readl(d->sc + KK_NFC_SC_EN0_ST) & KK_NFC_SC_CLKOUT0_BIT)) {
		r = kk_nfc_mmio_yaz(d, KK_NFC_B_SCTRL, d->sc, (unsigned int)KK_NFC_SCTRL_FIZ,
				    KK_NFC_SC_EN0, KK_NFC_SC_CLKOUT0_BIT, "clk_out0-on", false);
		if (!r) {
			udelay(50);
			if (readl(d->sc + KK_NFC_SC_EN0_ST) & KK_NFC_SC_CLKOUT0_BIT)
				d->clk_out0_actik = true;
		}
	}

	/* 7. Configure gpio6.3 (VEN) as output and run 4.9 power-on reset pulse */
	v = (readl(d->g6 + KK_NFC_PL_DIR) | BIT(KK_NFC_VEN_PIN)) & 0xffU;
	r = kk_nfc_mmio_yaz(d, KK_NFC_B_G6, d->g6, (unsigned int)KK_NFC_G6_FIZ,
			    KK_NFC_PL_DIR, v, "g6-dir", true);
	if (r)
		goto err_off;

	r = kk_nfc_ven_yaz(d, 1);
	if (r)
		goto err_off;
	msleep(10);
	r = kk_nfc_ven_yaz(d, 0);
	if (r)
		goto err_off;
	msleep(10);
	r = kk_nfc_ven_yaz(d, 1);
	if (r)
		goto err_off;
	msleep(20);

	d->acik = true;
	dev_info(d->dev, "kk: nfc: acildi (VEN=1 DLOAD=0 irq=%d clk_out0=%d)\n",
		 kk_nfc_irq_yuksek(d), d->clk_out0_actik);
	return 0;

err_off:
	kk_nfc_kapat_kilitli(d);
	return r;
}

/* ---- /dev/kk-nfc file operations (atomic NCI frame I/O) ---- */
static int kk_nfc_open(struct inode *ino, struct file *filp)
{
	struct kk_nfc_dev *d = container_of(filp->private_data,
					    struct kk_nfc_dev, mdev);
	filp->private_data = d;
	return 0;
}

static __poll_t kk_nfc_poll(struct file *filp, poll_table *wait)
{
	struct kk_nfc_dev *d = filp->private_data;

	if (!d->acik)
		return EPOLLHUP;
	poll_wait(filp, &d->read_wq, wait);
	if (kk_nfc_irq_yuksek(d))
		return EPOLLIN | EPOLLRDNORM;
	kk_nfc_irq_ac(d);
	if (kk_nfc_irq_yuksek(d)) {
		kk_nfc_irq_maskele(d);
		return EPOLLIN | EPOLLRDNORM;
	}
	return 0;
}

static int kk_nfc_i2c_recv_retry(struct kk_nfc_dev *d, u8 *buf, int len)
{
	int i, r = -EIO;

	for (i = 0; i < KK_NFC_I2C_DENEME; i++) {
		r = i2c_master_recv(d->client, buf, len);
		if (r == len)
			return r;
		msleep(1);
	}
	d->hata_say++;
	return r < 0 ? r : -EIO;
}

static ssize_t kk_nfc_read(struct file *filp, char __user *ubuf,
			   size_t count, loff_t *ppos)
{
	struct kk_nfc_dev *d = filp->private_data;
	u8 tmp[KK_NFC_MAX_FRAME];
	int r, plen, total;

	if (count < 3)
		return -EINVAL;
	if (!d->acik)
		return -ENODEV;

	if (mutex_lock_interruptible(&d->io_kilit))
		return -ERESTARTSYS;

	if (!kk_nfc_irq_yuksek(d)) {
		if (filp->f_flags & O_NONBLOCK) {
			r = -EAGAIN;
			goto out;
		}
		kk_nfc_irq_ac(d);
		r = wait_event_interruptible(d->read_wq,
					     !d->acik || kk_nfc_irq_yuksek(d));
		kk_nfc_irq_maskele(d);
		if (r)
			goto out;
		if (!d->acik) {
			r = -ESHUTDOWN;
			goto out;
		}
	}

	/* Read 3-byte NCI header, then exact payload length */
	r = kk_nfc_i2c_recv_retry(d, tmp, 3);
	if (r < 0)
		goto out;
	plen = tmp[2];
	total = 3 + plen;
	if ((size_t)total > count) {
		/* Still drain payload to keep PN553 I2C framing aligned */
		if (plen > 0)
			kk_nfc_i2c_recv_retry(d, tmp + 3, plen);
		r = -EMSGSIZE;
		goto out;
	}
	if (plen > 0) {
		r = kk_nfc_i2c_recv_retry(d, tmp + 3, plen);
		if (r < 0)
			goto out;
	}
	d->rx_say++;
	mutex_unlock(&d->io_kilit);

	if (copy_to_user(ubuf, tmp, total))
		return -EFAULT;
	return total;

out:
	mutex_unlock(&d->io_kilit);
	return r;
}

static ssize_t kk_nfc_write(struct file *filp, const char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	struct kk_nfc_dev *d = filp->private_data;
	u8 tmp[KK_NFC_MAX_FRAME];
	int i, r = -EIO;

	if (count < 3 || count > KK_NFC_MAX_FRAME)
		return -EINVAL;
	if (!d->acik)
		return -ENODEV;
	if (copy_from_user(tmp, ubuf, count))
		return -EFAULT;

	/* Kernel NCI firewall: blocks HISEE/eSE, DLOAD, and non-whitelisted prop */
	r = kk_nfc_nci_tx_izinli(tmp, (u32)count);
	if (r) {
		d->red_say++;
		dev_warn_ratelimited(d->dev, "kk: nfc: NCI TX red (%d): %02x %02x %02x\n",
				     r, tmp[0], tmp[1], tmp[2]);
		return r;
	}

	if (mutex_lock_interruptible(&d->io_kilit))
		return -ERESTARTSYS;
	if (!d->acik) {
		mutex_unlock(&d->io_kilit);
		return -ENODEV;
	}
	for (i = 0; i < KK_NFC_I2C_DENEME; i++) {
		r = i2c_master_send(d->client, tmp, (int)count);
		if (r == (int)count) {
			d->tx_say++;
			mutex_unlock(&d->io_kilit);
			return count;
		}
		msleep(1);
	}
	d->hata_say++;
	mutex_unlock(&d->io_kilit);
	return r < 0 ? r : -EIO;
}

static long kk_nfc_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct kk_nfc_dev *d = filp->private_data;
	int r;

	if (cmd != KK_NFC_SET_PWR)
		return -EINVAL;
	r = kk_nfc_pwr_arg_ok(arg);
	if (r) {
		d->red_say++;
		dev_warn(d->dev, "kk: nfc: ioctl SET_PWR arg=%lu RED (DLOAD yasak)\n", arg);
		return r;
	}
	mutex_lock(&d->kilit);
	r = arg ? kk_nfc_ac_kilitli(d) : kk_nfc_kapat_kilitli(d);
	mutex_unlock(&d->kilit);
	return r;
}

static const struct file_operations kk_nfc_fops = {
	.owner = THIS_MODULE,
	.open = kk_nfc_open,
	.read = kk_nfc_read,
	.write = kk_nfc_write,
	.poll = kk_nfc_poll,
	.unlocked_ioctl = kk_nfc_ioctl,
};

/* ---- sysfs ---- */
static ssize_t guc_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_nfc_dev *d = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%d\n", d->acik ? 1 : 0);
}

static ssize_t guc_store(struct device *dev, struct device_attribute *a,
			 const char *buf, size_t len)
{
	struct kk_nfc_dev *d = dev_get_drvdata(dev);
	int r;

	mutex_lock(&d->kilit);
	if (sysfs_streq(buf, "1"))
		r = kk_nfc_ac_kilitli(d);
	else if (sysfs_streq(buf, "0"))
		r = kk_nfc_kapat_kilitli(d);
	else
		r = -EINVAL;
	mutex_unlock(&d->kilit);
	return r ? r : len;
}
static DEVICE_ATTR_RW(guc);

static ssize_t clk_out0_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_nfc_dev *d = dev_get_drvdata(dev);
	return sysfs_emit(buf, "iste=%d acik=%d\n", d->clk_out0_iste ? 1 : 0,
			  d->clk_out0_actik ? 1 : 0);
}

static ssize_t clk_out0_store(struct device *dev, struct device_attribute *a,
			      const char *buf, size_t len)
{
	struct kk_nfc_dev *d = dev_get_drvdata(dev);

	mutex_lock(&d->kilit);
	if (sysfs_streq(buf, "1"))
		d->clk_out0_iste = true;
	else if (sysfs_streq(buf, "0"))
		d->clk_out0_iste = false;
	else {
		mutex_unlock(&d->kilit);
		return -EINVAL;
	}
	mutex_unlock(&d->kilit);
	return len;
}
static DEVICE_ATTR_RW(clk_out0);

static ssize_t durum_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_nfc_dev *d = dev_get_drvdata(dev);
	int g6_saat, ven = -1, dload = -1, irq_st = -1;
	u32 pmx;

	mutex_lock(&d->kilit);
	g6_saat = !!(readl(d->crg + KK_NFC_CRG_PERSTAT1) & KK_NFC_CRG_G6_BIT);
	if (g6_saat)
		ven = !!(readl(d->g6 + KK_NFC_PL_DATA(KK_NFC_VEN_PIN)) & BIT(KK_NFC_VEN_PIN));
	if (readl(d->sc + KK_NFC_SC_EN0_ST) & KK_NFC_SC_G28_BIT)
		dload = !!(readl(d->g28 + KK_NFC_PL_DATA(KK_NFC_DLOAD_PIN)) & BIT(KK_NFC_DLOAD_PIN));
	if ((readl(d->sc + KK_NFC_SC_EN1_ST) & KK_NFC_SC_G18_BIT) &&
	    (readl(d->sc + KK_NFC_SC_PERSTAT1) & KK_NFC_SC_G18_BIT))
		irq_st = !!(readl(d->g18 + KK_NFC_PL_DATA(KK_NFC_IRQ_PIN)) & BIT(KK_NFC_IRQ_PIN));
	pmx = readl(d->iomg_ven + KK_NFC_IOMG_VEN_OFS);
	mutex_unlock(&d->kilit);

	return sysfs_emit(buf,
			  "acik=%d ven=%d irq=%d dload=%d g6_saat=%d pmx=0x%x clk_out0=%d tx=%u rx=%u irq_say=%u red=%u hata=%u i2c=0x%02x\n",
			  d->acik ? 1 : 0, ven, irq_st, dload, g6_saat, pmx,
			  d->clk_out0_actik ? 1 : 0, d->tx_say, d->rx_say,
			  d->irq_say, d->red_say, d->hata_say, d->client->addr);
}
static DEVICE_ATTR_RO(durum);

static ssize_t yazmalar_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct kk_nfc_dev *d = dev_get_drvdata(dev);
	unsigned int i, n = 0;

	mutex_lock(&d->kilit);
	for (i = 0; i < d->n_kayit && i < KK_NFC_KAYIT_MAX; i++) {
		struct kk_nfc_yazma *y = &d->kayit[i];

		if (y->geri == 0xffffffffU)
			n += scnprintf(buf + n, PAGE_SIZE - n, "%lu ms %s %08x <- %08x geri=-\n",
				       y->up_ms, y->ne, y->adres, y->deger);
		else
			n += scnprintf(buf + n, PAGE_SIZE - n, "%lu ms %s %08x <- %08x geri=%08x\n",
				       y->up_ms, y->ne, y->adres, y->deger, y->geri);
	}
	n += scnprintf(buf + n, PAGE_SIZE - n, "toplam=%u\n", d->n_kayit);
	mutex_unlock(&d->kilit);
	return n;
}
static DEVICE_ATTR_RO(yazmalar);

static struct attribute *kk_nfc_attrs[] = {
	&dev_attr_guc.attr,
	&dev_attr_clk_out0.attr,
	&dev_attr_durum.attr,
	&dev_attr_yazmalar.attr,
	NULL,
};
ATTRIBUTE_GROUPS(kk_nfc);

static int kk_nfc_reboot_nb(struct notifier_block *nb, unsigned long code, void *unused)
{
	struct kk_nfc_dev *d = container_of(nb, struct kk_nfc_dev, nb_reboot);

	if (d && d->acik) {
		kk_nfc_irq_maskele(d);
		d->acik = false;
		if (d->crg && d->g6 && (readl(d->crg + KK_NFC_CRG_PERSTAT1) & KK_NFC_CRG_G6_BIT))
			writel(0U, d->g6 + KK_NFC_PL_DATA(KK_NFC_VEN_PIN));
		if (d->clk_out0_actik && d->sc) {
			writel(KK_NFC_SC_CLKOUT0_BIT, d->sc + KK_NFC_SC_DIS0);
			d->clk_out0_actik = false;
		}
	}
	return NOTIFY_DONE;
}

static int kk_nfc_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct kk_nfc_dev *d;
	int r;

	if (client->addr != KK_NFC_I2C_ADDR) {
		dev_err(dev, "kk: nfc: beklenmeyen i2c adresi 0x%02x (beklenen 0x28)\n",
			client->addr);
		return -EINVAL;
	}

	d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;

	d->client = client;
	d->dev = dev;
	mutex_init(&d->kilit);
	mutex_init(&d->io_kilit);
	init_waitqueue_head(&d->read_wq);

	/* Map fixed Kirin 710 hardware blocks — ZERO hardware reads or writes at probe */
	d->crg = devm_ioremap(dev, KK_NFC_CRG_FIZ, 0x100);
	d->sc = devm_ioremap(dev, KK_NFC_SCTRL_FIZ, 0x200);
	d->iomg_ven = devm_ioremap(dev, KK_NFC_IOMG_VEN_FIZ, 0x100);
	d->g6 = devm_ioremap(dev, KK_NFC_G6_FIZ, 0x1000);
	d->g18 = devm_ioremap(dev, KK_NFC_G18_FIZ, 0x1000);
	d->g28 = devm_ioremap(dev, KK_NFC_G28_FIZ, 0x1000);
	if (!d->crg || !d->sc || !d->iomg_ven || !d->g6 || !d->g18 || !d->g28)
		return -ENOMEM;

	i2c_set_clientdata(client, d);

	d->mdev.minor = MISC_DYNAMIC_MINOR;
	d->mdev.name = "kk-nfc";
	d->mdev.fops = &kk_nfc_fops;
	r = misc_register(&d->mdev);
	if (r)
		return r;

	if (sysfs_create_link(kernel_kobj, &dev->kobj, "kk_nfc") == 0)
		d->link_var = true;

	d->nb_reboot.notifier_call = kk_nfc_reboot_nb;
	register_reboot_notifier(&d->nb_reboot);
	kk_nfc_tek = d;

	dev_info(dev, "kk: nfc: PN553 hazir (/dev/kk-nfc, i2c4@0x28, irq=%d; acilista KAPALI, 0 yazma, DLOAD=0, HISEE kapali)\n",
		 client->irq);
	return 0;
}

static void kk_nfc_remove(struct i2c_client *client)
{
	struct kk_nfc_dev *d = i2c_get_clientdata(client);

	if (!d)
		return;
	unregister_reboot_notifier(&d->nb_reboot);
	mutex_lock(&d->kilit);
	if (d->acik)
		kk_nfc_kapat_kilitli(d);
	mutex_unlock(&d->kilit);
	if (d->link_var)
		sysfs_remove_link(kernel_kobj, "kk_nfc");
	misc_deregister(&d->mdev);
	kk_nfc_tek = NULL;
}

static const struct of_device_id kk_nfc_of[] = {
	{ .compatible = "karakutu,pn553-nfc" },
	{ }
};
MODULE_DEVICE_TABLE(of, kk_nfc_of);

static const struct i2c_device_id kk_nfc_id[] = {
	{ "kk-pn553", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, kk_nfc_id);

static struct i2c_driver kk_nfc_driver = {
	.driver = {
		.name = "kk-pn553",
		.of_match_table = kk_nfc_of,
		.dev_groups = kk_nfc_groups,
	},
	.probe = kk_nfc_probe,
	.remove = kk_nfc_remove,
	.id_table = kk_nfc_id,
};
module_i2c_driver(kk_nfc_driver);

MODULE_DESCRIPTION("Kara Kutu NXP PN553 NFC driver (Kirin 710)");
MODULE_LICENSE("GPL");
