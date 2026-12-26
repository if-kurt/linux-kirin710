// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G98/G99 (Ekran-2 K1-K3): power and volume keys as input events
 * (KEY_POWER, KEY_VOLUMEUP, KEY_VOLUMEDOWN) for the user-space screen policy.
 *
 * Hardware (K0 dump, G94): Vol Up = gpio18 pin 0, Vol Down = gpio28 pin 7
 * (both active low, pull-up pads), power key = PMIC hi6555v200 IRQ0 b7/b6
 * (down/up), PMIC interrupt line = gpio28 pin 1 (active low level).
 *
 * Every hardware write is one the 4.9 kernel makes for the same function:
 *   - SCTRL 0x160 <- BIT(25): pclk_ao_gpio6 gate enable (4.9 clk_prepare_enable
 *     of the gpio28 bank clock), only when the gate is not already acknowledged;
 *   - PL061 gpio18/gpio28: GPIOIC <- 0xff, GPIOIE <- 0 (4.9 pl061 probe), DIR/IS/
 *     IBE/IEV for our pins (4.9 gpio_direction_input + pl061_irq_type), GPIOIE
 *     our bits (pl061_irq_unmask), GPIOIC our edge bit (pl061_irq_ack);
 *   - PMIC 0x18C/0x18D <- 0xff, 0x19B/0x19C <- 0xff (4.9 hisi_pmic_irq_prc),
 *     0x18C b7/b6 cleared (hisi_irq_unmask of the powerkey down/up irqs only),
 *     0x19B/0x19C <- pending (4.9 hisi_irq_handler write-1-to-clear).
 * Nothing else is written. The gpio28 bank is never touched unless its gate
 * status bit (0x168 b25) is set: the same test the 4.9 clock framework uses
 * (0x16C b25 is not a clock acknowledge for this gate: it reads 0 while 4.9
 * uses the bank; G99). A clock-off PL061 access is an SError. Without gpio28 the power key falls
 * back to polling PMIC STATUS0 b7 (K1, read only) and Vol Down is absent.
 * IRQ handlers are registered before any interrupt enable or PMIC unmask.
 * Long presses are not handled; the PMIC hardware reset stays as it is.
 */
#include <linux/delay.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/spinlock.h>
#include <linux/spmi.h>
#include <linux/workqueue.h>
#include "kk-tus-k3-karar.h"

#define KK_K3_DEBOUNCE_MS	15	/* 4.9 hisi_gpio_key TIMER_DEBOUNCE */
#define KK_K3_YOKLAMA_MS	200	/* K1 fallback, 5 Hz */
#define KK_K3_FIRTINA_GPIO	200	/* edges per second per key */
#define KK_K3_FIRTINA_PMIC	50	/* PMIC line interrupts without a key bit per second */
#define KK_K3_KAYIT		40

/* Shared PL061 gpio18 (SPI 102) RMW lock: VolUp (pin 0) and PN553 IRQ (pin 3) */
DEFINE_SPINLOCK(kk_g18_pl_lock);
EXPORT_SYMBOL_GPL(kk_g18_pl_lock);

struct kk_k3_yazma {
	const char *ne;
	unsigned int adres;
	unsigned int deger;
	unsigned int geri;	/* read back (0xffffffff = not readable: write-only/W1C register) */
	unsigned long up_ms;
};

struct kk_k3 {
	struct device *dev;
	struct input_dev *in;
	void __iomem *sc, *g18, *g28, *iocg;
	int irq18, irq28;
	struct regmap *pm;
	struct spmi_device *sd;
	struct mutex kilit;		/* start/stop, sysfs */
	spinlock_t pl_kilit;		/* PL061 read-modify-write */
	bool basladi, g18_ok, g28_ok, voldn_ok, k3_ok, k1_yoklama;
	bool irq18_var, irq28_var;
	int durum_up, durum_dn, durum_pw;
	struct delayed_work dw_up, dw_dn, dw_yok;
	struct kk_k3_firtina f_up, f_dn, f_pm;
	unsigned int n_up, n_dn, n_pw, n_pm_irq, n_pm_bos, n_ic, n_w1c, n_yok;
	unsigned int sc_ilk[4], sc_son[4], pm_ilk[4], saat_bekle_us;
	unsigned int g28_pid[4], g28_cid[4];
	int g28_kimlik;			/* -1 not read, 0 mismatch, 1 PL061 */
	char neden[96];
	struct kk_k3_yazma kayit[KK_K3_KAYIT];
	unsigned int n_kayit;
	/* QEMU only (DT karakutu,sahte): registers are RAM, PMIC is an array; see kk_k3_sahte_* */
	bool sahte;
	int senaryo;
	u8 spm[0x200];
};

static unsigned long kk_k3_ms(void)
{
	return jiffies_to_msecs(jiffies - INITIAL_JIFFIES);
}

static void kk_k3_kaydet(struct kk_k3 *k, const char *ne, unsigned int a, unsigned int d, unsigned int g)
{
	struct kk_k3_yazma *y;

	if (k->n_kayit >= KK_K3_KAYIT) {
		k->n_kayit++;
		return;
	}
	y = &k->kayit[k->n_kayit++];
	y->ne = ne;
	y->adres = a;
	y->deger = d;
	y->geri = g;
	y->up_ms = kk_k3_ms();
}

/* ---- writes (each one recorded at start/stop; runtime ack/clear writes are counted) ---- */
static void kk_k3_pl_yaz(struct kk_k3 *k, void __iomem *b, const char *ne, unsigned int fiz, unsigned int ofs,
			 unsigned int v)
{
	writel(v & 0xff, b + ofs);
	kk_k3_kaydet(k, ne, fiz + ofs, v & 0xff, ofs == KK_K3_GPIOIC ? 0xffffffff : readl(b + ofs) & 0xff);
}

static int kk_k3_pm_yaz(struct kk_k3 *k, const char *ne, unsigned int r, unsigned int v)
{
	unsigned int g = 0xffffffff;
	int e;

	e = regmap_write(k->pm, r, v & 0xff);
	if (!e && (r == KK_K3_PMIC_MASK0 || r == KK_K3_PMIC_MASK1) && regmap_read(k->pm, r, &g))
		g = 0xfffffffe;
	kk_k3_kaydet(k, ne, r, e ? 0x100 | (v & 0xff) : v & 0xff, g);	/* 0x1xx = regmap rejected */
	return e;
}

static unsigned int kk_k3_pm_oku(struct kk_k3 *k, unsigned int r)
{
	unsigned int v;

	if (regmap_read(k->pm, r, &v))
		return 0xffffffff;
	return v & 0xff;
}

/* ---- key reporting ---- */
static void kk_k3_bildir(struct kk_k3 *k, unsigned int kod, int bas)
{
	input_report_key(k->in, kod, bas);
	input_sync(k->in);
}

static void kk_k3_up_dw(struct work_struct *w)
{
	struct kk_k3 *k = container_of(to_delayed_work(w), struct kk_k3, dw_up);
	int bas = !(readl(k->g18 + kk_k3_data_ofs(KK_K3_PIN_VOLUP)) & BIT(KK_K3_PIN_VOLUP));

	if (bas != k->durum_up) {
		k->durum_up = bas;
		k->n_up += bas;
		kk_k3_bildir(k, KEY_VOLUMEUP, bas);
	}
}

static void kk_k3_dn_dw(struct work_struct *w)
{
	struct kk_k3 *k = container_of(to_delayed_work(w), struct kk_k3, dw_dn);
	int bas = !(readl(k->g28 + kk_k3_data_ofs(KK_K3_PIN_VOLDN)) & BIT(KK_K3_PIN_VOLDN));

	if (bas != k->durum_dn) {
		k->durum_dn = bas;
		k->n_dn += bas;
		kk_k3_bildir(k, KEY_VOLUMEDOWN, bas);
	}
}

/* K1: power key by polling PMIC STATUS0 b7 (read only) */
static void kk_k3_yok_dw(struct work_struct *w)
{
	struct kk_k3 *k = container_of(to_delayed_work(w), struct kk_k3, dw_yok);
	unsigned int v = kk_k3_pm_oku(k, KK_K3_PMIC_STATUS0);

	k->n_yok++;
	if (v != 0xffffffff && kk_k3_yoklama(v, &k->durum_pw)) {
		k->n_pw += k->durum_pw;
		kk_k3_bildir(k, KEY_POWER, k->durum_pw);
	}
	if (k->k1_yoklama)
		schedule_delayed_work(&k->dw_yok, msecs_to_jiffies(KK_K3_YOKLAMA_MS));
}

static void kk_k3_ie_kapat(struct kk_k3 *k, void __iomem *b, unsigned int pin)
{
	spinlock_t *lk = (b == k->g18) ? &kk_g18_pl_lock : &k->pl_kilit;
	unsigned long fl;

	spin_lock_irqsave(lk, fl);
	writel(readl(b + KK_K3_GPIOIE) & ~BIT(pin) & 0xff, b + KK_K3_GPIOIE);
	spin_unlock_irqrestore(lk, fl);
}

static irqreturn_t kk_k3_irq18(int irq, void *d)
{
	struct kk_k3 *k = d;
	unsigned int mis = readl(k->g18 + KK_K3_GPIOMIS) & 0xff;

	if (!(mis & BIT(KK_K3_PIN_VOLUP)))
		return IRQ_NONE;
	writel(BIT(KK_K3_PIN_VOLUP), k->g18 + KK_K3_GPIOIC);
	k->n_ic++;
	if (kk_k3_firtina_say(&k->f_up, kk_k3_ms(), KK_K3_FIRTINA_GPIO)) {
		kk_k3_ie_kapat(k, k->g18, KK_K3_PIN_VOLUP);
		dev_warn(k->dev, "kk: tus: firtina VolUp (>%d/sn) -> kesme kapatildi\n", KK_K3_FIRTINA_GPIO);
		return IRQ_HANDLED;
	}
	mod_delayed_work(system_wq, &k->dw_up, msecs_to_jiffies(KK_K3_DEBOUNCE_MS));
	return IRQ_HANDLED;
}

/* gpio28: Vol Down edge (pin 7) and PMIC INT level (pin 1). Threaded, oneshot: SPMI may sleep. */
static irqreturn_t kk_k3_irq28(int irq, void *d)
{
	struct kk_k3 *k = d;
	unsigned int mis = readl(k->g28 + KK_K3_GPIOMIS) & 0xff, p[2], i;
	irqreturn_t r = IRQ_NONE;
	int ev[2], n;

	if (k->voldn_ok && (mis & BIT(KK_K3_PIN_VOLDN))) {
		writel(BIT(KK_K3_PIN_VOLDN), k->g28 + KK_K3_GPIOIC);
		k->n_ic++;
		r = IRQ_HANDLED;
		if (kk_k3_firtina_say(&k->f_dn, kk_k3_ms(), KK_K3_FIRTINA_GPIO)) {
			kk_k3_ie_kapat(k, k->g28, KK_K3_PIN_VOLDN);
			dev_warn(k->dev, "kk: tus: firtina VolDn (>%d/sn) -> kesme kapatildi\n", KK_K3_FIRTINA_GPIO);
		} else {
			mod_delayed_work(system_wq, &k->dw_dn, msecs_to_jiffies(KK_K3_DEBOUNCE_MS));
		}
	}
	if (k->k3_ok && (mis & BIT(KK_K3_PIN_PMIC))) {
		r = IRQ_HANDLED;
		k->n_pm_irq++;
		/* 4.9 hisi_irq_handler: for each IRQ register read pending, write it back (W1C), then dispatch */
		for (i = 0; i < 2; i++) {
			p[i] = kk_k3_pm_oku(k, KK_K3_PMIC_IRQ0 + i);
			if (p[i] == 0xffffffff)
				p[i] = 0;
			regmap_write(k->pm, KK_K3_PMIC_IRQ0 + i, p[i]);
			k->n_w1c++;
		}
		n = kk_k3_pmic_olay(p[0], ev);
		for (i = 0; i < n; i++) {
			k->n_pw += ev[i];
			k->durum_pw = ev[i];
			kk_k3_bildir(k, KEY_POWER, ev[i]);
		}
		if (!n)
			k->n_pm_bos++;
		if (!n && kk_k3_firtina_say(&k->f_pm, kk_k3_ms(), KK_K3_FIRTINA_PMIC)) {
			/* line held low by something we do not handle: stop K3, re-mask, fall back to K1 polling */
			kk_k3_ie_kapat(k, k->g28, KK_K3_PIN_PMIC);
			kk_k3_pm_yaz(k, "pmic-firtina", KK_K3_PMIC_MASK0, 0xff);
			k->k3_ok = false;
			k->k1_yoklama = true;
			schedule_delayed_work(&k->dw_yok, 0);
			dev_warn(k->dev, "kk: tus: PMIC kesme firtinasi (>%d/sn, IRQ0=%02x IRQ1=%02x) -> K3 kapatildi, K1 yoklama\n",
				 KK_K3_FIRTINA_PMIC, p[0], p[1]);
		}
	}
	return r;
}

/* ---- start ---- */
static void kk_k3_sc_oku(struct kk_k3 *k, unsigned int s[4])
{
	s[0] = readl(k->sc + KK_K3_SC_EN0_ST);
	s[1] = readl(k->sc + KK_K3_SC_PERSTAT0);
	s[2] = readl(k->sc + KK_K3_SC_EN1_ST);
	s[3] = readl(k->sc + KK_K3_SC_PERSTAT1);
}

/* 4.9 pl061 probe for the bank: GPIOIC <- 0xff, GPIOIE <- 0 */
static void kk_k3_banka_sifirla(struct kk_k3 *k, void __iomem *b, const char *ad, unsigned int fiz)
{
	kk_k3_pl_yaz(k, b, ad, fiz, KK_K3_GPIOIC, 0xff);
	kk_k3_pl_yaz(k, b, ad, fiz, KK_K3_GPIOIE, 0);
}

/* 4.9 gpio_direction_input: DIR &= ~bit (written only if set) */
static void kk_k3_giris(struct kk_k3 *k, void __iomem *b, const char *ad, unsigned int fiz, unsigned int pin)
{
	unsigned int d = readl(b + KK_K3_GPIODIR) & 0xff;

	if (d & BIT(pin))
		kk_k3_pl_yaz(k, b, ad, fiz, KK_K3_GPIODIR, d & ~BIT(pin));
}

static void kk_k3_kenar(struct kk_k3 *k, void __iomem *b, const char *ad, unsigned int fiz, unsigned int pin)
{
	unsigned int is = readl(b + KK_K3_GPIOIS) & 0xff, ibe = readl(b + KK_K3_GPIOIBE) & 0xff;
	unsigned int is2 = is, ibe2 = ibe;

	kk_k3_kenar_iki(&is2, &ibe2, pin);
	if (is2 != is)
		kk_k3_pl_yaz(k, b, ad, fiz, KK_K3_GPIOIS, is2);
	if (ibe2 != ibe)
		kk_k3_pl_yaz(k, b, ad, fiz, KK_K3_GPIOIBE, ibe2);
}

static void kk_k3_ie_ac(struct kk_k3 *k, void __iomem *b, const char *ad, unsigned int fiz, unsigned int pin)
{
	spinlock_t *lk = (b == k->g18) ? &kk_g18_pl_lock : &k->pl_kilit;
	unsigned long fl;
	unsigned int v;

	spin_lock_irqsave(lk, fl);
	v = (readl(b + KK_K3_GPIOIE) | BIT(pin)) & 0xff;
	writel(v, b + KK_K3_GPIOIE);
	spin_unlock_irqrestore(lk, fl);
	kk_k3_kaydet(k, ad, fiz + KK_K3_GPIOIE, v, readl(b + KK_K3_GPIOIE) & 0xff);
}

/* physical base of a bank for the write record (the fake mode has no reg: use the device addresses) */
static unsigned int kk_k3_fiz(struct kk_k3 *k, const char *ad, unsigned int v)
{
	struct resource *r = platform_get_resource_byname(to_platform_device(k->dev), IORESOURCE_MEM, ad);

	return r ? (unsigned int)r->start : v;
}

static int kk_k3_baslat(struct kk_k3 *k)
{
	unsigned int f18 = kk_k3_fiz(k, "gpio18", 0xfff28000), f28 = kk_k3_fiz(k, "gpio28", 0xfff1d000), i, v, is, ibe, iev;
	bool pm_red;
	int e;

	if (k->basladi)
		return 0;
	k->basladi = true;
	/* fake mode: scenarios 0 and 3 start with the gpio28 gate off (0: it never turns on) */
	if (k->sahte && (k->senaryo == 0 || k->senaryo == 3))
		writel(readl(k->sc + KK_K3_SC_EN0_ST) & ~BIT(KK_K3_G28_BIT), k->sc + KK_K3_SC_EN0_ST);
	kk_k3_sc_oku(k, k->sc_ilk);
	for (i = 0; i < 4; i++)
		k->pm_ilk[i] = kk_k3_pm_oku(k, (unsigned int[]){ KK_K3_PMIC_MASK0, KK_K3_PMIC_MASK1,
								  KK_K3_PMIC_IRQ0, KK_K3_PMIC_IRQ1 }[i]);
	dev_info(k->dev, "kk: tus: baslat: sctrl 168=%08x 16c=%08x 1b8=%08x 1bc=%08x; pmic 18c=%02x 18d=%02x 19b=%02x 19c=%02x\n",
		 k->sc_ilk[0], k->sc_ilk[1], k->sc_ilk[2], k->sc_ilk[3],
		 k->pm_ilk[0], k->pm_ilk[1], k->pm_ilk[2], k->pm_ilk[3]);

	/* --- gpio18: Vol Up --- */
	if (!kk_k3_saat_acik(k->sc_ilk[2], k->sc_ilk[3], KK_K3_G18_BIT)) {
		scnprintf(k->neden, sizeof(k->neden), "gpio18 saati kapali");
	} else if ((v = readl(k->iocg + 0x800 + KK_K3_IOCG_VOLUP)) != KK_K3_IOCG_BEKLENEN) {
		scnprintf(k->neden, sizeof(k->neden), "iocg 0x744=%08x (beklenen 1)", v);
	} else {
		kk_k3_banka_sifirla(k, k->g18, "g18", f18);
		kk_k3_giris(k, k->g18, "g18", f18, KK_K3_PIN_VOLUP);
		kk_k3_kenar(k, k->g18, "g18", f18, KK_K3_PIN_VOLUP);
		k->durum_up = !(readl(k->g18 + kk_k3_data_ofs(KK_K3_PIN_VOLUP)) & BIT(KK_K3_PIN_VOLUP));
		e = devm_request_threaded_irq(k->dev, k->irq18, NULL, kk_k3_irq18,
					      IRQF_ONESHOT | IRQF_SHARED, "kk-tus-g18", k);
		if (e) {
			dev_err(k->dev, "kk: tus: gpio18 irq %d: %d\n", k->irq18, e);
		} else {
			k->irq18_var = true;
			kk_k3_pl_yaz(k, k->g18, "g18", f18, KK_K3_GPIOIC, BIT(KK_K3_PIN_VOLUP));
			kk_k3_ie_ac(k, k->g18, "g18", f18, KK_K3_PIN_VOLUP);
			k->g18_ok = true;
		}
	}

	/* --- gpio28 clock: 4.9 clk enable of pclk_ao_gpio6 only if its gate is off --- */
	if (!kk_k3_g28_acik(k->sc_ilk[0])) {
		writel(BIT(KK_K3_G28_BIT), k->sc + KK_K3_SC_EN0);
		for (i = 0; i < 100; i++) {
			udelay(10);
			if (k->sahte && k->senaryo == 3 && (readl(k->sc + KK_K3_SC_EN0) & BIT(KK_K3_G28_BIT)))
				writel(readl(k->sc + KK_K3_SC_EN0_ST) | BIT(KK_K3_G28_BIT), k->sc + KK_K3_SC_EN0_ST);
			if (kk_k3_g28_acik(readl(k->sc + KK_K3_SC_EN0_ST)))
				break;
		}
		k->saat_bekle_us = i * 10;
		kk_k3_kaydet(k, "sctrl", 0x160, BIT(KK_K3_G28_BIT), readl(k->sc + KK_K3_SC_EN0_ST));
	}
	kk_k3_sc_oku(k, k->sc_son);
	if (!kk_k3_g28_acik(k->sc_son[0])) {
		dev_warn(k->dev, "kk: tus: gpio28 saati KAPALI (168 b25=%u 16c b25=%u) -> gpio28'e dokunulmadi; guc K1 yoklama, VolDn yok\n",
			 (k->sc_son[0] >> 25) & 1, (k->sc_son[1] >> 25) & 1);
		scnprintf(k->neden, sizeof(k->neden), "gpio28 saati kapali");
		goto yoklama;
	}
	dev_info(k->dev, "kk: tus: gpio28 saati acik (bekleme %u us)\n", k->saat_bekle_us);
	/* G101: first gpio28 access = read-only PrimeCell id; no write before it matches */
	if (k->sahte && k->senaryo == 4)
		writel(0, k->g28 + KK_K3_PID0);
	for (i = 0; i < 4; i++) {
		k->g28_pid[i] = readl(k->g28 + KK_K3_PID0 + 4 * i) & 0xff;
		k->g28_cid[i] = readl(k->g28 + KK_K3_PID0 + 0x10 + 4 * i) & 0xff;
	}
	k->g28_kimlik = kk_k3_pl061_mi(k->g28_pid, k->g28_cid);
	dev_info(k->dev, "kk: tus: gpio28 kimlik pid=%08x cid=%08x -> %s\n", kk_k3_amba_kelime(k->g28_pid),
		 kk_k3_amba_kelime(k->g28_cid), k->g28_kimlik ? "PL061" : "TUTMADI");
	if (!k->g28_kimlik) {
		dev_warn(k->dev, "kk: tus: gpio28 PL061 kimligi tutmadi -> gpio28'e baska erisim yok; guc K1 yoklama, VolDn yok\n");
		scnprintf(k->neden, sizeof(k->neden), "gpio28 kimlik tutmadi");
		goto yoklama;
	}
	k->g28_ok = true;

	/* --- gpio28 bank: 4.9 probe, then our two pins --- */
	kk_k3_banka_sifirla(k, k->g28, "g28", f28);
	v = readl(k->iocg + 0x800 + KK_K3_IOCG_VOLDN);
	if (v == KK_K3_IOCG_BEKLENEN) {
		kk_k3_giris(k, k->g28, "g28", f28, KK_K3_PIN_VOLDN);
		kk_k3_kenar(k, k->g28, "g28", f28, KK_K3_PIN_VOLDN);
		k->durum_dn = !(readl(k->g28 + kk_k3_data_ofs(KK_K3_PIN_VOLDN)) & BIT(KK_K3_PIN_VOLDN));
		k->voldn_ok = true;
	} else {
		scnprintf(k->neden, sizeof(k->neden), "iocg 0x740=%08x (beklenen 1) VolDn yok", v);
	}
	/* PMIC INT pin: 4.9 gpio_request_one(GPIOF_IN) + IRQF_TRIGGER_LOW */
	kk_k3_giris(k, k->g28, "g28", f28, KK_K3_PIN_PMIC);
	is = readl(k->g28 + KK_K3_GPIOIS) & 0xff;
	ibe = readl(k->g28 + KK_K3_GPIOIBE) & 0xff;
	iev = readl(k->g28 + KK_K3_GPIOIEV) & 0xff;
	{
		unsigned int is2 = is, ibe2 = ibe, iev2 = iev;

		kk_k3_seviye_dusuk(&is2, &ibe2, &iev2, KK_K3_PIN_PMIC);
		if (is2 != is)
			kk_k3_pl_yaz(k, k->g28, "g28", f28, KK_K3_GPIOIS, is2);
		if (ibe2 != ibe)
			kk_k3_pl_yaz(k, k->g28, "g28", f28, KK_K3_GPIOIBE, ibe2);
		if (iev2 != iev)
			kk_k3_pl_yaz(k, k->g28, "g28", f28, KK_K3_GPIOIEV, iev2);
	}
	/* PMIC: 4.9 hisi_pmic_irq_prc: mask all, then clear all pending */
	e = kk_k3_pm_yaz(k, "pmic", KK_K3_PMIC_MASK0, 0xff);
	e |= kk_k3_pm_yaz(k, "pmic", KK_K3_PMIC_MASK1, 0xff);
	e |= kk_k3_pm_yaz(k, "pmic", KK_K3_PMIC_IRQ0, 0xff);
	e |= kk_k3_pm_yaz(k, "pmic", KK_K3_PMIC_IRQ1, 0xff);
	pm_red = e != 0;
	if (pm_red)
		scnprintf(k->neden, sizeof(k->neden), "pmic yazma reddi (regmap)");
	e = devm_request_threaded_irq(k->dev, k->irq28, NULL, kk_k3_irq28, IRQF_ONESHOT, "kk-tus-g28", k);
	if (e) {
		dev_err(k->dev, "kk: tus: gpio28 irq %d: %d\n", k->irq28, e);
		k->voldn_ok = false;
		goto yoklama;
	}
	k->irq28_var = true;
	if (k->voldn_ok) {
		kk_k3_pl_yaz(k, k->g28, "g28", f28, KK_K3_GPIOIC, BIT(KK_K3_PIN_VOLDN));
		kk_k3_ie_ac(k, k->g28, "g28", f28, KK_K3_PIN_VOLDN);
	}
	if (!pm_red) {
		k->k3_ok = true;	/* handler registered; now the line, then the PMIC key bits only */
		kk_k3_ie_ac(k, k->g28, "g28", f28, KK_K3_PIN_PMIC);
		v = kk_k3_pm_oku(k, KK_K3_PMIC_MASK0);
		if (v == 0xffffffff || kk_k3_pm_yaz(k, "pmic", KK_K3_PMIC_MASK0, kk_k3_maske_ac(v))) {
			k->k3_ok = false;
			kk_k3_ie_kapat(k, k->g28, KK_K3_PIN_PMIC);
			goto yoklama;
		}
		dev_info(k->dev, "kk: tus: K3 guc tusu PMIC kesmesi acik (18c=%02x 18d=%02x)\n",
			 kk_k3_pm_oku(k, KK_K3_PMIC_MASK0), kk_k3_pm_oku(k, KK_K3_PMIC_MASK1));
	}
	goto son;
yoklama:
	k->k1_yoklama = true;
	schedule_delayed_work(&k->dw_yok, 0);
	dev_info(k->dev, "kk: tus: K1 guc tusu yoklamasi (%d ms, STATUS0 b7, yazmasiz)\n", KK_K3_YOKLAMA_MS);
son:
	dev_info(k->dev, "kk: tus: hazir VolUp=%d VolDn=%d guc=%s yazma=%u%s%s\n", k->g18_ok, k->voldn_ok,
		 k->k3_ok ? "K3-kesme" : "K1-yoklama", k->n_kayit, k->neden[0] ? " not: " : "", k->neden);
	return 0;
}

/* stop: interrupt enables off (pl061_irq_mask), PMIC key bits masked again (hisi_irq_mask) */
static void kk_k3_durdur(struct kk_k3 *k)
{
	unsigned int v;

	if (!k->basladi)
		return;
	k->k1_yoklama = false;
	cancel_delayed_work_sync(&k->dw_yok);
	if (k->g18_ok)
		kk_k3_ie_kapat(k, k->g18, KK_K3_PIN_VOLUP);
	if (k->g28_ok) {
		kk_k3_ie_kapat(k, k->g28, KK_K3_PIN_VOLDN);
		kk_k3_ie_kapat(k, k->g28, KK_K3_PIN_PMIC);
		v = readl(k->g28 + KK_K3_GPIOIE) & 0xff;
		kk_k3_kaydet(k, "g28-ie", kk_k3_fiz(k, "gpio28", 0xfff1d000) + KK_K3_GPIOIE, v, v);
	}
	if (k->k3_ok)
		kk_k3_pm_yaz(k, "pmic", KK_K3_PMIC_MASK0, 0xff);
	if (k->irq18_var)
		devm_free_irq(k->dev, k->irq18, k);
	if (k->irq28_var)
		devm_free_irq(k->dev, k->irq28, k);
	cancel_delayed_work_sync(&k->dw_up);
	cancel_delayed_work_sync(&k->dw_dn);
	k->irq18_var = k->irq28_var = false;
	k->g18_ok = k->voldn_ok = k->k3_ok = false;
	/* g28_ok/basladi stay: no restart in this boot (single start, like the K0 discipline) */
	dev_info(k->dev, "kk: tus: durduruldu\n");
}

/* ---- sysfs ---- */
static ssize_t durum_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_k3 *k = dev_get_drvdata(d);
	unsigned int s[4], n = 0;

	mutex_lock(&k->kilit);
	kk_k3_sc_oku(k, s);
	n += scnprintf(b + n, PAGE_SIZE - n,
		       "basladi=%d volup=%d voldn=%d guc=%s g28_saat=%d basili up=%d dn=%d pw=%d\n",
		       k->basladi, k->g18_ok, k->voldn_ok, k->k3_ok ? "K3" : (k->k1_yoklama ? "K1" : "yok"),
		       kk_k3_g28_acik(s[0]), k->durum_up, k->durum_dn, k->durum_pw);
	n += scnprintf(b + n, PAGE_SIZE - n,
		       "sayac up=%u dn=%u pw=%u pmic_irq=%u pmic_bos=%u ic=%u w1c=%u yoklama=%u yazma_kayit=%u\n",
		       k->n_up, k->n_dn, k->n_pw, k->n_pm_irq, k->n_pm_bos, k->n_ic, k->n_w1c, k->n_yok, k->n_kayit);
	n += scnprintf(b + n, PAGE_SIZE - n, "sctrl ilk 168=%08x 16c=%08x 1b8=%08x 1bc=%08x simdi 168=%08x 16c=%08x saat_bekle_us=%u\n",
		       k->sc_ilk[0], k->sc_ilk[1], k->sc_ilk[2], k->sc_ilk[3], s[0], s[1], k->saat_bekle_us);
	n += scnprintf(b + n, PAGE_SIZE - n, "g28_kimlik=%s pid=%08x cid=%08x\n",
		       k->g28_kimlik < 0 ? "okunmadi" : (k->g28_kimlik ? "PL061" : "TUTMADI"),
		       kk_k3_amba_kelime(k->g28_pid), kk_k3_amba_kelime(k->g28_cid));
	if (k->g18_ok)
		n += scnprintf(b + n, PAGE_SIZE - n, "g18 data=%02x dir=%02x is=%02x ibe=%02x iev=%02x ie=%02x ris=%02x mis=%02x\n",
			       readl(k->g18 + 0x3fc) & 0xff, readl(k->g18 + KK_K3_GPIODIR) & 0xff,
			       readl(k->g18 + KK_K3_GPIOIS) & 0xff, readl(k->g18 + KK_K3_GPIOIBE) & 0xff,
			       readl(k->g18 + KK_K3_GPIOIEV) & 0xff, readl(k->g18 + KK_K3_GPIOIE) & 0xff,
			       readl(k->g18 + KK_K3_GPIORIS) & 0xff, readl(k->g18 + KK_K3_GPIOMIS) & 0xff);
	if (k->g28_ok && kk_k3_g28_acik(s[0]))
		n += scnprintf(b + n, PAGE_SIZE - n, "g28 data=%02x dir=%02x is=%02x ibe=%02x iev=%02x ie=%02x ris=%02x mis=%02x\n",
			       readl(k->g28 + 0x3fc) & 0xff, readl(k->g28 + KK_K3_GPIODIR) & 0xff,
			       readl(k->g28 + KK_K3_GPIOIS) & 0xff, readl(k->g28 + KK_K3_GPIOIBE) & 0xff,
			       readl(k->g28 + KK_K3_GPIOIEV) & 0xff, readl(k->g28 + KK_K3_GPIOIE) & 0xff,
			       readl(k->g28 + KK_K3_GPIORIS) & 0xff, readl(k->g28 + KK_K3_GPIOMIS) & 0xff);
	n += scnprintf(b + n, PAGE_SIZE - n, "pmic ilk 18c=%02x 18d=%02x 19b=%02x 19c=%02x simdi 006=%02x 18c=%02x 18d=%02x 19b=%02x 19c=%02x\n",
		       k->pm_ilk[0], k->pm_ilk[1], k->pm_ilk[2], k->pm_ilk[3],
		       kk_k3_pm_oku(k, KK_K3_PMIC_STATUS0), kk_k3_pm_oku(k, KK_K3_PMIC_MASK0),
		       kk_k3_pm_oku(k, KK_K3_PMIC_MASK1), kk_k3_pm_oku(k, KK_K3_PMIC_IRQ0), kk_k3_pm_oku(k, KK_K3_PMIC_IRQ1));
	if (k->neden[0])
		n += scnprintf(b + n, PAGE_SIZE - n, "not %s\n", k->neden);
	mutex_unlock(&k->kilit);
	return n;
}
static DEVICE_ATTR_RO(durum);

static ssize_t yazmalar_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_k3 *k = dev_get_drvdata(d);
	unsigned int i, n = 0;

	mutex_lock(&k->kilit);
	for (i = 0; i < k->n_kayit && i < KK_K3_KAYIT; i++) {
		struct kk_k3_yazma *y = &k->kayit[i];

		if (y->geri >= 0xfffffffe)
			n += scnprintf(b + n, PAGE_SIZE - n, "%lu ms %s %08x <- %03x geri=-\n", y->up_ms, y->ne,
				       y->adres, y->deger);
		else
			n += scnprintf(b + n, PAGE_SIZE - n, "%lu ms %s %08x <- %03x geri=%02x\n", y->up_ms, y->ne,
				       y->adres, y->deger, y->geri);
	}
	n += scnprintf(b + n, PAGE_SIZE - n, "toplam %u (calisirken: GPIOIC %u, PMIC W1C %u)\n", k->n_kayit, k->n_ic, k->n_w1c);
	mutex_unlock(&k->kilit);
	return n;
}
static DEVICE_ATTR_RO(yazmalar);

static ssize_t ac_store(struct device *d, struct device_attribute *a, const char *b, size_t n)
{
	struct kk_k3 *k = dev_get_drvdata(d);

	mutex_lock(&k->kilit);
	if (sysfs_streq(b, "1"))
		kk_k3_baslat(k);
	else if (sysfs_streq(b, "0"))
		kk_k3_durdur(k);
	else
		n = -EINVAL;
	mutex_unlock(&k->kilit);
	return n;
}
static DEVICE_ATTR_WO(ac);

static struct device_attribute dev_attr_sahte_olay;
static struct attribute *kk_k3_attrs[] = {
	&dev_attr_durum.attr, &dev_attr_yazmalar.attr, &dev_attr_ac.attr, &dev_attr_sahte_olay.attr, NULL,
};
ATTRIBUTE_GROUPS(kk_k3);

static void __iomem *kk_k3_esle(struct platform_device *p, const char *ad)
{
	struct resource *r = platform_get_resource_byname(p, IORESOURCE_MEM, ad);

	if (!r)
		return NULL;
	/* no request_mem_region: SCTRL/IOCG are shared read areas (other kk drivers map them too) */
	return devm_ioremap(&p->dev, r->start, resource_size(r));
}

/* ---- QEMU fake (DT "karakutu,sahte"; never on the device DTB, build.sh checks) ---- */
static void kk_k3_sahte_hat(struct kk_k3 *k)	/* PMIC INT line -> gpio28 RIS/MIS b1 (level, active low) */
{
	bool dusuk = (k->spm[KK_K3_PMIC_IRQ0] & ~k->spm[KK_K3_PMIC_MASK0]) ||
		     (k->spm[KK_K3_PMIC_IRQ1] & ~k->spm[KK_K3_PMIC_MASK1]) || k->senaryo == 2;
	u32 ris = readl(k->g28 + KK_K3_GPIORIS) & ~BIT(KK_K3_PIN_PMIC);

	if (dusuk && (k->spm[KK_K3_PMIC_IRQ0] | k->spm[KK_K3_PMIC_IRQ1]))
		ris |= BIT(KK_K3_PIN_PMIC);
	writel(ris, k->g28 + KK_K3_GPIORIS);
	writel(ris & readl(k->g28 + KK_K3_GPIOIE), k->g28 + KK_K3_GPIOMIS);
}

static int kk_k3_sahte_oku(void *c, unsigned int r, unsigned int *v)
{
	struct kk_k3 *k = c;

	if (r >= sizeof(k->spm))
		return -EIO;
	*v = k->spm[r];
	return 0;
}

static int kk_k3_sahte_yaz(void *c, unsigned int r, unsigned int v)
{
	struct kk_k3 *k = c;

	if (r != KK_K3_PMIC_MASK0 && r != KK_K3_PMIC_MASK1 && r != KK_K3_PMIC_IRQ0 && r != KK_K3_PMIC_IRQ1)
		return -EIO;	/* same whitelist as kk-spmi-syscon (G98) */
	if (r == KK_K3_PMIC_IRQ0 || r == KK_K3_PMIC_IRQ1)
		k->spm[r] &= ~v | (k->senaryo == 2 && r == KK_K3_PMIC_IRQ0 ? 0x01 : 0);	/* W1C; senaryo 2: b0 stuck */
	else
		k->spm[r] = v;
	if (k->g28_ok)
		kk_k3_sahte_hat(k);
	return 0;
}

static const struct regmap_config kk_k3_sahte_rm = {
	.reg_bits = 16, .val_bits = 8, .max_register = 0x1ff,
	.reg_read = kk_k3_sahte_oku, .reg_write = kk_k3_sahte_yaz,
};

static int kk_k3_sahte_kur(struct kk_k3 *k)
{
	void __iomem **b[4] = { &k->sc, &k->g18, &k->g28, &k->iocg };
	int i;

	for (i = 0; i < 4; i++) {
		*b[i] = (void __iomem *)devm_kzalloc(k->dev, 0x1000, GFP_KERNEL);
		if (!*b[i])
			return -ENOMEM;
	}
	/* G94 K0 values */
	writel(0x3ffcffff, k->sc + KK_K3_SC_EN0_ST);
	writel(0x7dfcffff, k->sc + KK_K3_SC_PERSTAT0);
	writel(0x8c3fff4f, k->sc + KK_K3_SC_EN1_ST);
	writel(0x0000734e, k->sc + KK_K3_SC_PERSTAT1);
	writel(0x20, k->g18 + KK_K3_GPIOIS);
	writel(0x01, k->g18 + kk_k3_data_ofs(KK_K3_PIN_VOLUP));
	writel(0xff, k->g18 + 0x3fc);
	writel(0x80, k->g28 + kk_k3_data_ofs(KK_K3_PIN_VOLDN));
	writel(0xff, k->g28 + 0x3fc);
	/* PL061 PrimeCell id (scenario 4 corrupts PeriphID0 before the read) */
	for (i = 0; i < 4; i++) {
		writel((KK_K3_PL061_PID >> (8 * i)) & 0xff, k->g28 + KK_K3_PID0 + 4 * i);
		writel((KK_K3_PRIMECELL_CID >> (8 * i)) & 0xff, k->g28 + KK_K3_PID0 + 0x10 + 4 * i);
	}
	writel(KK_K3_IOCG_BEKLENEN, k->iocg + 0x800 + KK_K3_IOCG_VOLDN);
	writel(KK_K3_IOCG_BEKLENEN, k->iocg + 0x800 + KK_K3_IOCG_VOLUP);
	k->spm[KK_K3_PMIC_STATUS0] = 0x02;
	k->spm[KK_K3_PMIC_MASK0] = 0x00;
	k->spm[KK_K3_PMIC_MASK1] = 0x3c;
	k->spm[KK_K3_PMIC_IRQ0] = 0xc0;	/* stale power key bits (K0 left them): start must clear */
	k->spm[KK_K3_PMIC_IRQ1] = 0x14;
	k->pm = devm_regmap_init(k->dev, NULL, k, &kk_k3_sahte_rm);
	return PTR_ERR_OR_ZERO(k->pm);
}

/* sahte_olay: senaryo=N (before ac) | pw | pwbas | pwbirak | up1 | up0 | dn1 | dn0 | firtina */
static void kk_k3_sahte_kenar(struct kk_k3 *k, void __iomem *b, unsigned int pin, int bas)
{
	writel(bas ? 0 : BIT(pin), b + kk_k3_data_ofs(pin));
	if (readl(b + KK_K3_GPIOIE) & BIT(pin)) {
		writel(BIT(pin), b + KK_K3_GPIOMIS);
		if (b == k->g18)
			kk_k3_irq18(0, k);
		else
			kk_k3_irq28(0, k);
		writel(0, b + KK_K3_GPIOMIS);
	}
}

static ssize_t sahte_olay_store(struct device *d, struct device_attribute *a, const char *b, size_t n)
{
	struct kk_k3 *k = dev_get_drvdata(d);
	int i;

	if (!k->sahte)
		return -EPERM;
	mutex_lock(&k->kilit);
	if (!strncmp(b, "senaryo=", 8) && !k->basladi) {
		k->senaryo = b[8] - '0';
	} else if (sysfs_streq(b, "pw") || sysfs_streq(b, "firtina")) {
		k->spm[KK_K3_PMIC_IRQ0] |= sysfs_streq(b, "pw") ? KK_K3_PMIC_KEY : 0x01;
		for (i = 0; i < (sysfs_streq(b, "pw") ? 1 : 60); i++) {
			if (k->g28_ok)
				kk_k3_sahte_hat(k);
			if (k->g28_ok && (readl(k->g28 + KK_K3_GPIOMIS) & BIT(KK_K3_PIN_PMIC)))
				kk_k3_irq28(0, k);
		}
	} else if (sysfs_streq(b, "pwbas")) {
		k->spm[KK_K3_PMIC_STATUS0] |= 0x80;
	} else if (sysfs_streq(b, "pwbirak")) {
		k->spm[KK_K3_PMIC_STATUS0] &= ~0x80;
	} else if (sysfs_streq(b, "up1") || sysfs_streq(b, "up0")) {
		if (k->g18_ok)
			kk_k3_sahte_kenar(k, k->g18, KK_K3_PIN_VOLUP, b[2] == '1');
	} else if (sysfs_streq(b, "dn1") || sysfs_streq(b, "dn0")) {
		if (k->voldn_ok)
			kk_k3_sahte_kenar(k, k->g28, KK_K3_PIN_VOLDN, b[2] == '1');
	} else {
		n = -EINVAL;
	}
	mutex_unlock(&k->kilit);
	return n;
}
static DEVICE_ATTR_WO(sahte_olay);

static void kk_k3_spmi_birak(void *d)
{
	put_device(&((struct spmi_device *)d)->dev);
}

static int kk_k3_probe(struct platform_device *p)
{
	struct device *dev = &p->dev;
	struct device_node *np;
	struct kk_k3 *k;
	int e;

	k = devm_kzalloc(dev, sizeof(*k), GFP_KERNEL);
	if (!k)
		return -ENOMEM;
	k->dev = dev;
	k->g28_kimlik = -1;
	mutex_init(&k->kilit);
	spin_lock_init(&k->pl_kilit);
	INIT_DELAYED_WORK(&k->dw_up, kk_k3_up_dw);
	INIT_DELAYED_WORK(&k->dw_dn, kk_k3_dn_dw);
	INIT_DELAYED_WORK(&k->dw_yok, kk_k3_yok_dw);
	k->sahte = of_property_read_bool(dev->of_node, "karakutu,sahte");
	k->irq18 = platform_get_irq_byname(p, "gpio18");
	k->irq28 = platform_get_irq_byname(p, "gpio28");
	if (k->irq18 < 0 || k->irq28 < 0)
		return dev_err_probe(dev, -ENODEV, "kk: tus: irq eksik\n");
	if (k->sahte) {
		e = kk_k3_sahte_kur(k);
		if (e)
			return e;
		dev_warn(dev, "kk: tus: SAHTE kip (QEMU): yazmaclar RAM, PMIC dizi\n");
	} else {
		k->sc = kk_k3_esle(p, "sctrl");
		k->g18 = kk_k3_esle(p, "gpio18");
		k->g28 = kk_k3_esle(p, "gpio28");
		k->iocg = kk_k3_esle(p, "iocg");
		if (!k->sc || !k->g18 || !k->g28 || !k->iocg)
			return dev_err_probe(dev, -ENODEV, "kk: tus: reg eksik\n");
		np = of_find_compatible_node(NULL, NULL, "karakutu,spmi-syscon");
		if (np) {
			k->sd = spmi_find_device_by_of_node(np);
			of_node_put(np);
		}
		if (!k->sd)
			return -EPROBE_DEFER;
		e = devm_add_action_or_reset(dev, kk_k3_spmi_birak, k->sd);
		if (e)
			return e;
		k->pm = dev_get_regmap(&k->sd->dev, NULL);
		if (!k->pm)
			return -EPROBE_DEFER;
	}

	k->durum_pw = 0;
	k->in = devm_input_allocate_device(dev);
	if (!k->in)
		return -ENOMEM;
	k->in->name = "kk-tus";
	k->in->phys = "kk-tus/input0";
	k->in->id.bustype = BUS_HOST;
	input_set_capability(k->in, EV_KEY, KEY_POWER);
	input_set_capability(k->in, EV_KEY, KEY_VOLUMEUP);
	input_set_capability(k->in, EV_KEY, KEY_VOLUMEDOWN);
	e = input_register_device(k->in);
	if (e)
		return e;
	platform_set_drvdata(p, k);
	dev_info(dev, "kk: tus: probe (input kk-tus; acilista baslat=%d)\n", IS_ENABLED(CONFIG_KK_TUS_OTO));
	if (IS_ENABLED(CONFIG_KK_TUS_OTO)) {
		mutex_lock(&k->kilit);
		kk_k3_baslat(k);
		mutex_unlock(&k->kilit);
	}
	return 0;
}

static const struct of_device_id kk_k3_of[] = {
	{ .compatible = "karakutu,tus" },
	{ }
};

static struct platform_driver kk_k3_surucu = {
	.probe = kk_k3_probe,
	.driver = {
		.name = "kk-tus",
		.of_match_table = kk_k3_of,
		.dev_groups = kk_k3_groups,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(kk_k3_surucu);
