// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu K0: read-only dump of the key and SIM-detect hardware state.
 *
 * Nothing is read at boot. Each read of /sys/kernel/kk_tus/dok reads:
 *   - SCTRL clock gate status/acknowledge words (0x168, 0x16c, 0x1b8, 0x1bc);
 *   - PL061 banks gpio18 (Vol Up, pin 0), gpio28 (Vol Down, pin 7) and
 *     AO gpio3 (SIM detect, pin 6), each ONLY if both its gate status and
 *     clock acknowledge bits are set (a clock-off PL061 read is an SError);
 *   - IOCG pad config words for the two volume pins;
 *   - PMIC (hi6555v200) status and interrupt mask/status bytes through the
 *     existing kk-spmi-syscon regmap.
 * There is no write path: no writel, no regmap_write/update_bits.
 */
#include <linux/io.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/spmi.h>
#include <linux/sysfs.h>
#include "kk-tus-karar.h"

#define KK_TUS_SC_FIZ	0xfff0a000UL
#define KK_TUS_IOCG_FIZ	0xfff11800UL

static const struct kk_tus_banka_tanim kk_tus_bankalar[] = {
	{ "gpio18 VolUp",  0xfff28000UL, 0, KK_TUS_SC_EN1_ST, KK_TUS_SC_PERSTAT1, 9 },
	{ "gpio28 VolDn",  0xfff1d000UL, 7, KK_TUS_SC_EN0_ST, KK_TUS_SC_PERSTAT0, 25 },
	{ "aogpio3 SIM",   0xfff0e000UL, 6, KK_TUS_SC_EN0_ST, KK_TUS_SC_PERSTAT0, 14 },
};

/* PL061 registers read (all plain reads; GPIOIC 0x41c is write-only and NOT read) */
static const struct { const char *ad; unsigned int ofs; } kk_tus_pl061[] = {
	{ "dir", 0x400 }, { "is", 0x404 }, { "ibe", 0x408 }, { "iev", 0x40c },
	{ "ie", 0x410 }, { "ris", 0x414 }, { "mis", 0x418 }, { "pid0", 0xfe0 }, { "cid0", 0xff0 },
};

static const unsigned int kk_tus_pmic[] = {
	0x006, 0x153, 0x155, 0x18c, 0x18d, 0x19b, 0x19c, 0x19d, 0x19e, 0x1a4,
};

static DEFINE_MUTEX(kk_tus_kilit);
static unsigned int kk_tus_sayac;
static struct kobject *kk_tus_kobj;

static unsigned int kk_tus_sc(void __iomem *sc, unsigned int ofs)
{
	return readl(sc + ofs);
}

static ssize_t dok_show(struct kobject *k, struct kobj_attribute *a, char *b)
{
	unsigned int st[4], v, i, j, n = 0;
	void __iomem *sc, *g, *io;
	struct device_node *np;
	struct spmi_device *sd = NULL;
	struct regmap *pm = NULL;
	int r;

	mutex_lock(&kk_tus_kilit);
	kk_tus_sayac++;
	n += scnprintf(b + n, PAGE_SIZE - n, "okuma %u (yazma yok)\n", kk_tus_sayac);

	sc = ioremap(KK_TUS_SC_FIZ, 0x1000);
	if (!sc) {
		n += scnprintf(b + n, PAGE_SIZE - n, "sctrl ioremap HATA\n");
		goto pmic;
	}
	st[0] = kk_tus_sc(sc, KK_TUS_SC_EN0_ST);
	st[1] = kk_tus_sc(sc, KK_TUS_SC_PERSTAT0);
	st[2] = kk_tus_sc(sc, KK_TUS_SC_EN1_ST);
	st[3] = kk_tus_sc(sc, KK_TUS_SC_PERSTAT1);
	iounmap(sc);
	n += scnprintf(b + n, PAGE_SIZE - n, "sctrl 0x168=%08x 0x16c=%08x 0x1b8=%08x 0x1bc=%08x\n",
		       st[0], st[1], st[2], st[3]);

	for (i = 0; i < ARRAY_SIZE(kk_tus_bankalar); i++) {
		const struct kk_tus_banka_tanim *t = &kk_tus_bankalar[i];
		unsigned int gst = t->sc_st == KK_TUS_SC_EN0_ST ? st[0] : st[2];
		unsigned int gack = t->sc_ack == KK_TUS_SC_PERSTAT0 ? st[1] : st[3];

		if (!kk_tus_saat_acik(gst, gack, t->bit)) {
			n += scnprintf(b + n, PAGE_SIZE - n, "%s %lx: saat KAPALI (b%u st=%u ack=%u) -> okunmadi\n",
				       t->ad, t->fiz, t->bit, (gst >> t->bit) & 1, (gack >> t->bit) & 1);
			continue;
		}
		g = ioremap(t->fiz, 0x1000);
		if (!g) {
			n += scnprintf(b + n, PAGE_SIZE - n, "%s ioremap HATA\n", t->ad);
			continue;
		}
		v = readl(g + kk_tus_data_ofs(t->pin));
		n += scnprintf(b + n, PAGE_SIZE - n, "%s %lx: pin%u=%u data_tum=%02x", t->ad, t->fiz, t->pin,
			       (v >> t->pin) & 1, readl(g + 0x3fc) & 0xff);
		for (j = 0; j < ARRAY_SIZE(kk_tus_pl061); j++)
			n += scnprintf(b + n, PAGE_SIZE - n, " %s=%02x", kk_tus_pl061[j].ad,
				       readl(g + kk_tus_pl061[j].ofs) & 0xff);
		n += scnprintf(b + n, PAGE_SIZE - n, "\n");
		iounmap(g);
	}

	io = ioremap(KK_TUS_IOCG_FIZ, 0x1000);
	if (io) {
		n += scnprintf(b + n, PAGE_SIZE - n, "iocg 0x740(gpio231 VolDn)=%08x 0x744(gpio144 VolUp)=%08x\n",
			       readl(io + 0x740), readl(io + 0x744));
		iounmap(io);
	}

pmic:
	np = of_find_compatible_node(NULL, NULL, "karakutu,spmi-syscon");
	if (np) {
		sd = spmi_find_device_by_of_node(np);
		of_node_put(np);
	}
	if (sd)
		pm = dev_get_regmap(&sd->dev, NULL);
	if (!pm) {
		n += scnprintf(b + n, PAGE_SIZE - n, "pmic regmap YOK\n");
	} else {
		n += scnprintf(b + n, PAGE_SIZE - n, "pmic");
		for (i = 0; i < ARRAY_SIZE(kk_tus_pmic); i++) {
			r = regmap_read(pm, kk_tus_pmic[i], &v);	/* yalniz okuma */
			if (r)
				n += scnprintf(b + n, PAGE_SIZE - n, " %03x=E%d", kk_tus_pmic[i], r);
			else
				n += scnprintf(b + n, PAGE_SIZE - n, " %03x=%02x", kk_tus_pmic[i], v & 0xff);
		}
		n += scnprintf(b + n, PAGE_SIZE - n, "\n");
	}
	if (sd)
		put_device(&sd->dev);
	mutex_unlock(&kk_tus_kilit);
	return n;
}

static struct kobj_attribute kk_tus_dok = __ATTR_RO(dok);

static int __init kk_tus_init(void)
{
	int r;

	kk_tus_kobj = kobject_create_and_add("kk_tus", kernel_kobj);
	if (!kk_tus_kobj)
		return -ENOMEM;
	r = sysfs_create_file(kk_tus_kobj, &kk_tus_dok.attr);
	if (r) {
		kobject_put(kk_tus_kobj);
		return r;
	}
	pr_info("kk: tus: K0 salt okuma dokumu hazir (/sys/kernel/kk_tus/dok; acilista donanim okunmaz)\n");
	return 0;
}
late_initcall(kk_tus_init);
