// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G99/G101 (Ekran-3a): Novatek NT36xxx touch IC identity reader (one shot, no firmware).
 *
 * Scope: read the touch controller identity over SPI1 (PL022 @ fdf08000), exactly the SPI traffic the 4.9
 * vendor driver (drivers/devkit/tpkit/panel/novatek/nt36xxx_ops.c, nvt_ts_check_chip_ver_trim) produces for it:
 *   set page 0x03F0FE, write 0x69 to 0x03F0FE (bootloader reset), 5 ms + 10 ms, set page 0x1F600, read 7 from 0x4E.
 * Expected id on this panel (BOE NT36682A, MARI71130): 0A 00 00 82 66 03.
 *
 * Why the PL022 block is driven directly and not through the Linux spi-pl022 driver: the mainline CRG node
 * here is a plain syscon (no clock provider), so amba_pl022 would need a clock tree, DMA channels and a gpio
 * chip-select binding that do not exist; a single polled 8-bit transfer needs none of them, and driving the
 * registers directly gives byte-exact control of every frame and of the chip-select, and lets every
 * hardware write be recorded with a read-back. The block is only touched after the clock gate status AND the
 * clock acknowledge bit are both read as set (a gated block read is an SError).
 *
 * Hardware writes (all recorded in "yazmalar", each with read-back, none on the reset line):
 *   - PERI CRG +0x20 <- 0x200 (clk_spi1 / pclk_spi1 gate, the 4.9 hi3xxx-clkgate write), only when closed;
 *     closed again with +0x24 <- 0x200 afterwards when this driver opened it;
 *   - pad mux 0x708/0x70c/0x710 <- 1 (SPI1) only when still 0 (GPIO); pad config masked to the 4.9 value;
 *   - gpio1.2 (chip select) data/direction (4.9 gpio_direction_output order: data first);
 *   - PL022 CR0/CR1/CPSR/ICR;
 *   - SPI frames to the touch IC (listed separately).
 *   - G101 (plan): reset gpio5.0 data <- 1 (4.9 nvt_kit_hw_reset SPI branch: output 1 + 5 ms), only when the
 *     bootloader left it as an output driven low; after the identity read it is driven low again, and chip
 *     select and the SPI1 gate are returned to their initial state, each with a read-back.
 * Order as in 4.9: chip select inactive (high) -> SPI1 clock -> reset high + 40 ms (G105; 4.9 probed the
 * Synaptics IC first, so the NVT chip was out of reset >= 35 ms before its first frame) -> identity frames.
 * A reset line configured as input is never touched (stop).
 * One trigger per boot; any mismatch stops, nothing is retried.
 *
 * G104 (plan): the 4.9 PL022 polling path, byte for byte in time as well:
 *   - first READ and record PL022 DMACR, IMSC, TXFIFOCR (0x28), RXFIFOCR (0x2c) and the TP interrupt line
 *     (AO gpio26.2 @ fff0f000: clock, PrimeCell identity, direction, value, interrupt bits, AO pad mux/config);
 *   - controller state as 4.9 restore_state: CR0, DMACR <- 0, CPSR, IMSC <- 0, ICR <- 3, TXFIFOCR <- 0x0d,
 *     RXFIFOCR <- 0x1b (each read back except ICR);
 *   - the interrupt line, if the bootloader left it an output, becomes an input (GPIODIR bit 2 only, read back);
 *     a bank whose clock is off or that does not answer as a PL061 is not touched;
 *   - every message as 4.9 pl022_transfer_one_message + do_polling_transfer + giveback: flush, CS low, per
 *     transfer flush + SSE on + readwriter (TX FIFO kept filled, the clock never stops between the bytes of a
 *     transfer), message-end flush (waits for BSY), CS high, SSE off. The read message keeps the 4.9 split
 *     (1 byte 0x4E, then 7 bytes). Interrupts are off from CS low to CS high (no gap from an interrupt).
 *   - afterwards the four registers and the line direction go back to what was read, each read back.
 *
 * G108 B4 (plan): timing / reset matrix replaces the one-shot identity flow.
 *   - probe only reads the starting state (reset, CS, interrupt line, SPI1 pads, SPI1 gate); no write, no traffic;
 *   - "dene" <- "ad=.. rst=yok|darbe bekle_us= hz= cs_us= ara_us= oku=7|8 swrst_us=" runs one trial: optional reset
 *     action (raise a low line, or a 10 ms low pulse), wait, then set_page 0x03F0FE + SWRST, wait, set_page
 *     0x01F600, read 0x4E. The first trial sets the session up (same writes as B3 minus the Synaptics frame);
 *   - every frame records CS low -> first transfer and transfer 0 -> transfer 1 (ktime, the v5.5-dbg points);
 *   - "bitir" <- 1 returns everything to the state found (reset low again if it was low), as before.
 *   No byte other than set_page / SWRST / the read address reaches the chip; no firmware.
 *
 * G110 B7 (plan D1/D2, Ekran-3b step 1):
 *   - D1: the PL022 restore_state writes come before the first reset release by default (B4-B6 order, 16/16
 *     aligned); "ssp=sonra" (test only) moves them right after the reset action (B3 order), "ssp=once" on a later
 *     trial repeats them while the reset line is low. SSPSR/CR1/CS/reset are read right before and after them;
 *   - "bilgi" <- 1, after an aligned identity read: 4.9 reset state poll (0x60) and fw info (0x78) reads, only
 *     set_page and reads (karar.h has the 4.9 lines);
 *   - "irq" <- seconds (1..60): read-only poll of the TP interrupt line level.
 *
 * G111 B8: transfers longer than 8 bytes keep the TX FIFO filled (4.9 HISI depth 256, TNF checked) so SCK does not
 * pause inside a transfer; "uzun" <- N alternating 1 + 17 / 1 + 64 reads; "komut" <- 72/76/7e the three 4.9 host
 * commands of a file-less boot, in order, each with a read-back (0x50 back to 0, 0x5A bit clear).
 *
 * G112 B9: 4.9 SPI timing on the NORMAL_RUN paths (>= 60 us after set_page, >= 15 us between messages, >= 10 us
 * address -> data); "dokun" <- seconds: 20 ms interrupt-line poll, 4.9 point read and decode (read only).
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/irqflags.h>
#include <linux/ktime.h>
#include <linux/kstrtox.h>
#include <linux/kthread.h>
#include <linux/sched.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/string.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>

#include "kk-nvt-k3a-karar.h"

/* G116: diagnostic interfaces only with CONFIG_KK_NVT_TESHIS (test images); the daily image keeps baslat/durdur/b13/durum/dokunma */
#ifdef CONFIG_KK_NVT_TESHIS
#define KK_TES static
#else
#define KK_TES static __maybe_unused
#endif

#define KK_NVT_KAYIT	320	/* G108 B4: up to 16 trials, ~12 records each, plus the session setup */
#define KK_NVT_KAYIT_SAYFA	64	/* records per sysfs page (yazmalar / yazmalar2) */
#define KK_NVT_OKUMA	24
#define KK_NVT_CERC	72	/* G108 B4: 16 trials x 4 frames */
#define KK_NVT_CERC_SAYFA	24	/* frames per sysfs page */
#define NOGEC		0xffffffffu	/* no read-back */

struct kk_nvt_yazma {
	unsigned long up_ms;
	const char *ne;
	unsigned int adres, deger, geri;
};

struct kk_nvt_okuma {
	const char *ne;
	unsigned int adres, deger;
};

struct kk_nvt_cerc {
	const char *ne;
	unsigned char tx[KK_NVT_CERC_LEN], rx[KK_NVT_CERC_LEN], n;
	unsigned char deneme;			/* G106 B3: trim attempt (1..5), 0 = outside the loop */
	unsigned int once_bosalt, sonra_kalan;	/* G102: RX FIFO bytes drained before / left after */
	unsigned char kalan[8];			/* first left-over bytes (logged only) */
	u64 t_cs_ns, t_ara_ns, t_top_ns;	/* G108: CS low -> first transfer, transfer 0 -> 1, CS low -> CS high */
};

struct kk_nvt {
	struct device *dev;
	struct mutex kilit;
	void __iomem *crg, *spi, *g1, *g5, *pmx, *cfg, *sc, *aog, *aoioc;
	unsigned int f_crg, f_spi, f_g1, f_g5, f_pmx, f_cfg, f_sc, f_aog, f_aoioc;	/* physical bases (record) */
	struct kk_nvt_okuma oku[KK_NVT_OKUMA];
	unsigned int n_oku;
	unsigned int ssp_ilk[4];		/* G104: DMACR, IMSC, TXFIFOCR, RXFIFOCR as found */
	bool ssp_ilk_var, ssp_yazildi;
	bool irq_biz;				/* G104: we made the interrupt line an input */
	unsigned int irq_dir_ilk;
	char irq_durum[96];
	unsigned int sspclk_dt, hedef_hz;
	bool kullanildi, spi_biz_acti;
	struct kk_nvt_yazma kayit[KK_NVT_KAYIT];
	unsigned int n_kayit, cs_say;
	struct kk_nvt_cerc cerc[KK_NVT_CERC];
	unsigned int n_cerc;
	unsigned char id[KK_NVT_ID_LEN];
	bool id_var;
	int trim;
	int rst_ilk;			/* reset at trigger: -1 input, 0 low, 1 high */
	bool rst_biz, cs_ilk_var;	/* we raised reset / initial CS state saved */
	ktime_t rst_t;			/* G105: when we raised reset */
	unsigned int syna_cps, syna_scr, syna_hiz;	/* G105 B2: Synaptics rmi_read divisor */
	s64 rst_ilk_us;			/* G105: reset release -> first frame start, -1 not measured */
	unsigned int aopmx_ilk, aocfg_ilk;	/* G106 B3: TP pinctrl as found */
	bool aopin_biz, aopin_yazildi;		/* G106 B3: we wrote the 4.9 "default" TP pinctrl (pending / ever) */
	unsigned int deneme_n, deneme_cur;	/* G106 B3: trim attempts made / attempt in progress */
	int kayik, teshis;			/* G106 B3: +1 shift seen, diagnostic read result (-1 not run) */
	unsigned int cs_ilk_dir, cs_ilk_dat;
	unsigned int cps, scr, hiz;
	char sonuc[192];
	/* G108 B4 */
	bool oturum, bitti, pin_sonra;
	unsigned int n_dene, sspclk, cur_cs_us, cur_ara_us, n_son, cur_olc;
	char ilk[640];
	char sonuclar[4000];
	/* G110 B7 */
	bool kayitsiz;				/* frames not kept in cerc[] (polling) */
	unsigned char rx_son[KK_NVT_CERC_LEN];	/* RX of the last frame */
	int son_kimlik;				/* identity index of the last trial, -1 none */
	unsigned int n_bilgi;
	char bilgi[2000];
	char irq[1400];
	/* G111 B8 */
	bool normal_run;			/* bilgi saw RESET_STATE_NORMAL_RUN */
	unsigned int n_komut, n_uzun;
	char uzun[2400];
	char okumalar[3600];			/* G113 B11 */
	char komut[1600];
	/* G112 B9 */
	bool zaman49;				/* 4.9 SPI timing on (NORMAL_RUN paths) */
	unsigned int z_sayfa, z_ara, z_mesaj, z_cift;	/* G112 B10: timing (us) and read-twice, set via "zaman" */
	struct task_struct *dokun_is;
	unsigned long dokun_son;		/* jiffies deadline */
	unsigned int d_yokla, d_dusuk, d_okuma, d_olay, d_kalkan, d_n, d_hata;
	struct { unsigned int ms; unsigned char n; struct kk_nvt_parmak p[2]; } d_kayit[256];
	/* G114 B12 */
	struct kk_nvt_ham *d_ham;
	unsigned int d_ham_n, d_firtina, d_sure_ms;
	atomic_t d_kesme;
	int d_bekleyen, d_irq, d_kesme_hata;
	struct gpio_desc *d_gpio;
	wait_queue_head_t d_kuyruk;
	char d_aog_once[48], d_aog_sonra[48];
	/* G115 B13 */
	struct input_dev *g_in;
	struct kk_nvt_gdurum g;
	bool d_surekli;				/* baslat: no deadline */
	unsigned int b_baslat, b_durdur, b_hata, b_ardisik, b_yazma_top;
	int b_son;
	unsigned int g_inen, g_kalkan, g_zaman;	/* per session: downs, ups, ups by the 40 ms rule */
	unsigned int g_toplam;			/* G116: downs since boot ("dokunma", watchdog wake counter) */
};

static void kk_nvt_kaydet(struct kk_nvt *k, const char *ne, unsigned int adres, unsigned int deger, unsigned int geri)
{
	struct kk_nvt_yazma *y;

	if (k->n_kayit >= KK_NVT_KAYIT)
		return;
	if (k->kayitsiz && (adres & 0xfff) == KK_NVT_SSP_CR1)	/* G113 B11: per-frame SSE toggles not logged */
		return;
	y = &k->kayit[k->n_kayit++];
	y->up_ms = jiffies_to_msecs(jiffies);
	y->ne = ne;
	y->adres = adres;
	y->deger = deger;
	y->geri = geri;
}

/* write + read-back + record; returns the read-back value */
static unsigned int kk_nvt_yaz(struct kk_nvt *k, void __iomem *b, unsigned int fiz, unsigned int ofs,
			       unsigned int v, const char *ne)
{
	unsigned int g;

	writel(v, b + ofs);
	g = readl(b + ofs);
	kk_nvt_kaydet(k, ne, fiz + ofs, v, g);
	return g;
}

/* G104: read-only record */
static unsigned int kk_nvt_oku(struct kk_nvt *k, void __iomem *b, unsigned int fiz, unsigned int ofs, const char *ne)
{
	unsigned int v = readl(b + ofs);

	if (k->n_oku < KK_NVT_OKUMA) {
		k->oku[k->n_oku].ne = ne;
		k->oku[k->n_oku].adres = fiz + ofs;
		k->oku[k->n_oku].deger = v;
		k->n_oku++;
	}
	return v;
}

static const struct {
	unsigned int ofs, deger;
	const char *ne, *ne_geri;
} kk_nvt_49_ssp[4] = {
	{ KK_NVT_SSP_DMACR, KK_NVT_49_DMACR, "ssp-dmacr", "ssp-dmacr-geri" },
	{ KK_NVT_SSP_IMSC, KK_NVT_49_IMSC, "ssp-imsc", "ssp-imsc-geri" },
	{ KK_NVT_SSP_TXFIFOCR, KK_NVT_49_TXFIFOCR, "ssp-txfifocr", "ssp-txfifocr-geri" },
	{ KK_NVT_SSP_RXFIFOCR, KK_NVT_49_RXFIFOCR, "ssp-rxfifocr", "ssp-rxfifocr-geri" },
};

static void kk_nvt_sonuc(struct kk_nvt *k, const char *fmt, ...) __printf(2, 3);
static void kk_nvt_sonuc(struct kk_nvt *k, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vscnprintf(k->sonuc, sizeof(k->sonuc), fmt, ap);
	va_end(ap);
}

static void kk_nvt_kapi(struct kk_nvt *k, unsigned int st_ofs, unsigned int ack_ofs, unsigned int *st, unsigned int *ack)
{
	*st = readl(k->crg + st_ofs);
	*ack = readl(k->crg + ack_ofs);
}

/* chip select (gpio1.2): data register through the address mask, level 0 = selected */
static void kk_nvt_cs(struct kk_nvt *k, unsigned int seviye)
{
	k->cs_say++;
	writel(seviye << KK_NVT_CS_PIN, k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN));
	readl(k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN));
	ndelay(seviye ? KK_NVT_CS_HOLD_NS : KK_NVT_CS_SETUP_NS);
}

/*
 * G104: 4.9 flush() (spi-pl022.c:591-604): read RX while not empty, again while BSY, bounded. Drained bytes are
 * counted (and the first few kept when "kalan" is given); returns -ETIMEDOUT if BSY never cleared.
 */
static int kk_nvt_flush(struct kk_nvt *k, unsigned int *say, unsigned char *kalan, unsigned int kn)
{
	u64 son = ktime_get_ns() + 1000000;
	unsigned int v;

	do {
		while ((readl(k->spi + KK_NVT_SSP_SR) & KK_NVT_SSP_SR_RNE) && *say < 512) {
			v = readl(k->spi + KK_NVT_SSP_DR) & 0xff;
			if (kalan && *say < kn)
				kalan[*say] = v;
			(*say)++;
		}
	} while ((readl(k->spi + KK_NVT_SSP_SR) & KK_NVT_SSP_SR_BSY) && ktime_get_ns() < son);
	return (readl(k->spi + KK_NVT_SSP_SR) & KK_NVT_SSP_SR_BSY) ? -ETIMEDOUT : 0;
}

/* G104: SSE on/off as 4.9 (read-modify-write of CR1), recorded with read-back */
static int kk_nvt_sse(struct kk_nvt *k, bool ac)
{
	unsigned int v = readl(k->spi + KK_NVT_SSP_CR1);

	v = ac ? (v | KK_NVT_SSP_CR1_SSE) : (v & ~KK_NVT_SSP_CR1_SSE);
	v = kk_nvt_yaz(k, k->spi, k->f_spi, KK_NVT_SSP_CR1, v, ac ? "ssp-sse-ac" : "ssp-sse-kapat");
	return (!!(v & KK_NVT_SSP_CR1_SSE) == ac) ? 0 : -EIO;
}

/*
 * G104: 4.9 readwriter() (spi-pl022.c:728-800) for one transfer: read whatever is in RX, then keep writing while
 * fewer than KK_NVT_FIFO bytes are in flight, reading RX after every write; loop until every byte went out and
 * came back. All bytes of the transfer enter the TX FIFO back to back, so SCK runs without a pause.
 */
static int kk_nvt_rw(struct kk_nvt *k, const unsigned char *tx, unsigned char *rx, unsigned int n)
{
	BUILD_BUG_ON(KK_NVT_CERC_LEN > KK_NVT_FIFO);	/* G111 B8: a frame never exceeds the 4.9 FIFO depth */
	u64 son = ktime_get_ns() + 2000000;
	unsigned int t = 0, r = 0, ucusta = 0, v;

	while (t < n || r < n) {
		while ((readl(k->spi + KK_NVT_SSP_SR) & KK_NVT_SSP_SR_RNE) && r < n) {
			v = readl(k->spi + KK_NVT_SSP_DR) & 0xff;
			if (rx)
				rx[r] = v;
			r++;
			ucusta--;
		}
		while (ucusta < KK_NVT_FIFO && t < n) {
			writel(tx[t++], k->spi + KK_NVT_SSP_DR);
			ucusta++;
			while ((readl(k->spi + KK_NVT_SSP_SR) & KK_NVT_SSP_SR_RNE) && r < n) {
				v = readl(k->spi + KK_NVT_SSP_DR) & 0xff;
				if (rx)
					rx[r] = v;
				r++;
				ucusta--;
			}
		}
		if (ktime_get_ns() > son)
			return -ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

/*
 * G104: one message, 4.9 order (pl022_transfer_one_message -> do_polling_transfer -> giveback):
 *   flush; CS low; for each transfer: flush, SSE on, readwriter; message-end flush (HISI, waits BSY); CS high; SSE off.
 * "bol" > 0 splits the message into two transfers [0, bol) and [bol, n) under one CS (the 4.9 read: 1 + 7).
 */
static int kk_nvt_cerceve(struct kk_nvt *k, const char *ne, const unsigned char *tx, unsigned int n, unsigned int bol)
{
	struct kk_nvt_cerc *c = NULL;
	unsigned char rx[KK_NVT_CERC_LEN];
	unsigned int bas[2] = { 0, bol }, son[2] = { bol ? bol : n, n }, parca = bol ? 2 : 1, i, once = 0, sonra = 0;
	unsigned char kalan[8];
	u64 tc = 0, tu = 0, tx_t[2] = { 0, 0 };
	unsigned long fl;
	int e = 0;

	if (n > KK_NVT_CERC_LEN || bol >= n)
		return -EINVAL;
	memset(rx, 0, sizeof(rx));
	memset(kalan, 0, sizeof(kalan));
	if (!k->kayitsiz && k->n_cerc < KK_NVT_CERC) {
		c = &k->cerc[k->n_cerc++];
		memset(c, 0, sizeof(*c));
		c->ne = ne;
		c->n = n;
		c->deneme = k->deneme_cur;
		memcpy(c->tx, tx, n);
	}
	local_irq_save(fl);
	e = kk_nvt_flush(k, &once, NULL, 0);			/* pl022_transfer_one_message: flush */
	kk_nvt_cs(k, 0);					/* do_polling_transfer: STATE_START -> CS select */
	if (k->cur_olc)						/* G109 B6: olc=0 -> B3 frame code */
		tc = ktime_get_ns();
	if (k->cur_cs_us)					/* G108 B4: extra CS setup */
		udelay(k->cur_cs_us);
	for (i = 0; i < parca && !e; i++) {
		if (i && (k->cur_ara_us || k->zaman49))		/* G108 B4 / G112 B9: gap address -> data */
			udelay(max_t(unsigned int, k->cur_ara_us, k->zaman49 ? k->z_ara : 0));
		e = kk_nvt_flush(k, &once, NULL, 0);		/* "Flush FIFOs and enable SSP" */
		if (!e)
			e = kk_nvt_sse(k, true);
		if (k->cur_olc)
			tx_t[i] = ktime_get_ns();		/* G108: v5.5-dbg point (after SSE on, before readwriter) */
		if (!e)
			e = kk_nvt_rw(k, tx + bas[i], rx + bas[i], son[i] - bas[i]);
	}
	if (!e)
		e = kk_nvt_flush(k, &sonra, kalan, sizeof(kalan));	/* CONFIG_HISI_SPI message-end flush */
	kk_nvt_cs(k, 1);					/* giveback: CS deselect ... */
	if (k->cur_olc)
		tu = ktime_get_ns();
	if (kk_nvt_sse(k, false) && !e)				/* ... then SSE off */
		e = -EIO;
	local_irq_restore(fl);
	if (k->zaman49)						/* G112 B9: 4.9 message spacing */
		udelay(n == 3 && tx[0] == 0xff ? k->z_sayfa : k->z_mesaj);
	memcpy(k->rx_son, rx, n);
	if (c) {
		c->t_cs_ns = tx_t[0] - tc;
		c->t_ara_ns = parca > 1 ? tx_t[1] - tx_t[0] : 0;
		c->t_top_ns = tu - tc;
		memcpy(c->rx, rx, n);
		c->once_bosalt = once;
		c->sonra_kalan = sonra;
		memcpy(c->kalan, kalan, sizeof(kalan));
	}
	if (once || sonra)
		dev_info(k->dev, "kk: nvt: cerceve %s: RX FIFO once %u bayt bosaltildi, sonra %u bayt kaldi\n",
			 ne, once, sonra);
	return e;
}

/* chip select idle high first (4.9 pl061_direction_output order: data, then direction) */
static int kk_nvt_cs_hazirla(struct kk_nvt *k)
{
	unsigned int dir = readl(k->g1 + KK_NVT_GPIODIR) & 0xff;
	unsigned int dat = readl(k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN));
	unsigned int g;

	if (!(dat & BIT(KK_NVT_CS_PIN)) || !(dir & BIT(KK_NVT_CS_PIN))) {
		writel(BIT(KK_NVT_CS_PIN), k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN));
		g = readl(k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN));
		kk_nvt_kaydet(k, "cs-data", k->f_g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN), BIT(KK_NVT_CS_PIN), g);
		if (!(g & BIT(KK_NVT_CS_PIN)))
			return -EIO;
	}
	if (!(dir & BIT(KK_NVT_CS_PIN))) {
		g = kk_nvt_yaz(k, k->g1, k->f_g1, KK_NVT_GPIODIR, dir | BIT(KK_NVT_CS_PIN), "cs-yon");
		if (!(g & BIT(KK_NVT_CS_PIN)))
			return -EIO;
	}
	return 0;
}

/* pad mux / config: decide everything first, write only what differs, read back */
static int kk_nvt_pad(struct kk_nvt *k)
{
	static const unsigned int spi_pad[3] = { KK_NVT_PMX_CLK, KK_NVT_PMX_DI, KK_NVT_PMX_DO };
	int d[3], i;
	unsigned int cs = readl(k->pmx + KK_NVT_PMX_CS);

	if (kk_nvt_pmx_karar(cs, 0) != 0) {
		kk_nvt_sonuc(k, "DUR: pad 0x714 (CS) islevi %u, GPIO (0) bekleniyordu", cs & 7);
		return -EBUSY;
	}
	for (i = 0; i < 3; i++) {
		d[i] = kk_nvt_pmx_karar(readl(k->pmx + spi_pad[i]), 1);
		if (d[i] < 0) {
			kk_nvt_sonuc(k, "DUR: pad 0x%x islevi %u (SPI1=1 ya da GPIO=0 bekleniyordu)", spi_pad[i],
				     readl(k->pmx + spi_pad[i]) & 7);
			return -EBUSY;
		}
	}
	for (i = 0; i < 3; i++) {
		if (d[i] == 1 && (kk_nvt_yaz(k, k->pmx, k->f_pmx, spi_pad[i], 1, "pmx") & 7) != 1) {
			kk_nvt_sonuc(k, "DUR: pad 0x%x geri okuma tutmadi", spi_pad[i]);
			return -EIO;
		}
		if (kk_nvt_cfg_farkli(readl(k->cfg + spi_pad[i])) &&
		    kk_nvt_cfg_farkli(kk_nvt_yaz(k, k->cfg, k->f_cfg, spi_pad[i],
						 kk_nvt_cfg_yeni(readl(k->cfg + spi_pad[i])), "cfg"))) {
			kk_nvt_sonuc(k, "DUR: pad cfg 0x%x geri okuma tutmadi", spi_pad[i]);
			return -EIO;
		}
	}
	return 0;
}

/* SPI1 gate: open with the 4.9 write only when both bits read closed */
static int kk_nvt_spi_kapi_ac(struct kk_nvt *k)
{
	unsigned int st, ack, i;

	kk_nvt_kapi(k, KK_NVT_CRG_SPI1_ST, KK_NVT_CRG_SPI1_ACK, &st, &ack);
	if (kk_nvt_saat_acik(st, ack, KK_NVT_CRG_SPI1_BIT))
		return 0;
	if (((st >> KK_NVT_CRG_SPI1_BIT) & 1) || ((ack >> KK_NVT_CRG_SPI1_BIT) & 1)) {
		kk_nvt_sonuc(k, "DUR: spi1 kapi durumu tutarsiz (st=%08x ack=%08x)", st, ack);
		return -EBUSY;
	}
	kk_nvt_yaz(k, k->crg, k->f_crg, KK_NVT_CRG_SPI1_EN, BIT(KK_NVT_CRG_SPI1_BIT), "crg-spi1-ac");
	for (i = 0; i < 100; i++) {
		udelay(10);
		kk_nvt_kapi(k, KK_NVT_CRG_SPI1_ST, KK_NVT_CRG_SPI1_ACK, &st, &ack);
		if (kk_nvt_saat_acik(st, ack, KK_NVT_CRG_SPI1_BIT))
			break;
	}
	k->spi_biz_acti = true;
	if (!kk_nvt_saat_acik(st, ack, KK_NVT_CRG_SPI1_BIT)) {
		kk_nvt_sonuc(k, "DUR: spi1 saat onayi yok (st=%08x ack=%08x)", st, ack);
		return -EIO;
	}
	return 0;
}

static void kk_nvt_spi_kapi_kapat(struct kk_nvt *k)
{
	unsigned int st, ack;

	if (!k->spi_biz_acti)
		return;
	kk_nvt_yaz(k, k->crg, k->f_crg, KK_NVT_CRG_SPI1_DIS, BIT(KK_NVT_CRG_SPI1_BIT), "crg-spi1-kapat");
	k->spi_biz_acti = false;
	/* G101: gate status read back after closing (initial state was closed) */
	kk_nvt_kapi(k, KK_NVT_CRG_SPI1_ST, KK_NVT_CRG_SPI1_ACK, &st, &ack);
	kk_nvt_kaydet(k, "crg-spi1-durum", k->f_crg + KK_NVT_CRG_SPI1_ST, 0, st);
}

/* G101: back to the state found at the trigger: reset low again (only if we raised it), chip select, SPI1 gate */
static void kk_nvt_geri_al(struct kk_nvt *k)
{
	unsigned int g, dir, i;

	/* G104: the four PL022 registers back to what was read (block still clocked here), each read back */
	if (k->ssp_yazildi && k->ssp_ilk_var) {
		if (readl(k->spi + KK_NVT_SSP_CR1) & KK_NVT_SSP_CR1_SSE) {
			writel(0, k->spi + KK_NVT_SSP_CR1);
			kk_nvt_kaydet(k, "ssp-cr1-kapat", k->f_spi + KK_NVT_SSP_CR1, 0, readl(k->spi + KK_NVT_SSP_CR1));
		}
		for (i = 0; i < ARRAY_SIZE(kk_nvt_49_ssp); i++)
			if ((readl(k->spi + kk_nvt_49_ssp[i].ofs) & 0xffff) != k->ssp_ilk[i])
				kk_nvt_yaz(k, k->spi, k->f_spi, kk_nvt_49_ssp[i].ofs, k->ssp_ilk[i], kk_nvt_49_ssp[i].ne_geri);
		k->ssp_yazildi = false;
	}
	/* G104: interrupt line direction back to what was read */
	if (k->irq_biz) {
		dir = readl(k->aog + KK_NVT_GPIODIR) & 0xff;
		kk_nvt_yaz(k, k->aog, k->f_aog, KK_NVT_GPIODIR, (dir & ~BIT(KK_NVT_IRQ_PIN)) | (k->irq_dir_ilk & BIT(KK_NVT_IRQ_PIN)),
			   "irq-yon-geri");
		k->irq_biz = false;
	}
	/* G106 B3: TP pinctrl back to what was found (only the bits 4.9 changes), read back */
	if (k->aopin_biz) {
		if (readl(k->aoioc + KK_NVT_AOIOC_CFG) != k->aocfg_ilk)
			kk_nvt_yaz(k, k->aoioc, k->f_aoioc, KK_NVT_AOIOC_CFG, k->aocfg_ilk, "aoioc-cfg-708-geri");
		if (readl(k->aoioc + KK_NVT_AOIOC_PMX) != k->aopmx_ilk)
			kk_nvt_yaz(k, k->aoioc, k->f_aoioc, KK_NVT_AOIOC_PMX, k->aopmx_ilk, "aoioc-pmx-708-geri");
		k->aopin_biz = false;
	}

	if (k->rst_biz) {
		writel(0, k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN));
		g = readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN));
		kk_nvt_kaydet(k, "reset-geri", k->f_g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN), 0, g);
		k->rst_biz = false;
	}
	if (k->cs_ilk_var) {
		if ((readl(k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN)) & BIT(KK_NVT_CS_PIN)) != k->cs_ilk_dat) {
			writel(k->cs_ilk_dat, k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN));
			g = readl(k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN));
			kk_nvt_kaydet(k, "cs-data-geri", k->f_g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN), k->cs_ilk_dat, g);
		}
		dir = readl(k->g1 + KK_NVT_GPIODIR) & 0xff;
		if ((dir & BIT(KK_NVT_CS_PIN)) != (k->cs_ilk_dir & BIT(KK_NVT_CS_PIN)))
			kk_nvt_yaz(k, k->g1, k->f_g1, KK_NVT_GPIODIR,
				   (dir & ~BIT(KK_NVT_CS_PIN)) | (k->cs_ilk_dir & BIT(KK_NVT_CS_PIN)), "cs-yon-geri");
		k->cs_ilk_var = false;
	}
	kk_nvt_spi_kapi_kapat(k);
}

/*
 * G104: TP interrupt line (AO gpio26.2). Read: SCTRL clock bits, PrimeCell identity, DIR/DATA/IS/IBE/IEV/IE/RIS/MIS,
 * AO pad mux/config. Write only when the bank is clocked, answers as a PL061 and the pin is an output: GPIODIR bit 2
 * cleared (4.9 gpio_direction_input), read back. Returns 0, or -EIO when that read-back fails (stop).
 */
static int kk_nvt_irq_pini(struct kk_nvt *k)
{
	unsigned int en, st, dir, g;

	en = kk_nvt_oku(k, k->sc, k->f_sc, KK_NVT_SC_CLKEN0, "sc-perclken0");
	st = kk_nvt_oku(k, k->sc, k->f_sc, KK_NVT_SC_STAT0, "sc-perstat0");
	if (!kk_nvt_saat_acik(en, st, KK_NVT_SC_AOGPIO4_BIT)) {
		scnprintf(k->irq_durum, sizeof(k->irq_durum), "ao-gpio4 saati kapali (b21 en=%u st=%u); dokunulmadi",
			  (en >> 21) & 1, (st >> 21) & 1);
		return 0;
	}
	if (!kk_nvt_pl061_mi(kk_nvt_oku(k, k->aog, k->f_aog, 0xfe0, "aog-pid0"), kk_nvt_oku(k, k->aog, k->f_aog, 0xfe4, "aog-pid1"),
			     readl(k->aog + 0xff0), readl(k->aog + 0xff4), readl(k->aog + 0xff8), readl(k->aog + 0xffc))) {
		scnprintf(k->irq_durum, sizeof(k->irq_durum), "ao-gpio4 PL061 olarak yanit vermiyor (guvenli/erisilemez); dokunulmadi");
		return 0;
	}
	dir = kk_nvt_oku(k, k->aog, k->f_aog, KK_NVT_GPIODIR, "aog-dir");
	kk_nvt_oku(k, k->aog, k->f_aog, kk_nvt_data_ofs(KK_NVT_IRQ_PIN), "aog-data-pin2");
	kk_nvt_oku(k, k->aog, k->f_aog, 0x404, "aog-is");
	kk_nvt_oku(k, k->aog, k->f_aog, 0x408, "aog-ibe");
	kk_nvt_oku(k, k->aog, k->f_aog, 0x40c, "aog-iev");
	kk_nvt_oku(k, k->aog, k->f_aog, 0x410, "aog-ie");
	kk_nvt_oku(k, k->aog, k->f_aog, 0x414, "aog-ris");
	kk_nvt_oku(k, k->aog, k->f_aog, 0x418, "aog-mis");
	kk_nvt_oku(k, k->aoioc, k->f_aoioc, KK_NVT_AOIOC_PMX, "aoioc-pmx-708");
	kk_nvt_oku(k, k->aoioc, k->f_aoioc, KK_NVT_AOIOC_CFG, "aoioc-cfg-708");
	if (!(dir & BIT(KK_NVT_IRQ_PIN))) {
		scnprintf(k->irq_durum, sizeof(k->irq_durum), "giris (dir=%02x); yazilmadi", dir & 0xff);
		return 0;
	}
	k->irq_dir_ilk = dir & 0xff;
	g = kk_nvt_yaz(k, k->aog, k->f_aog, KK_NVT_GPIODIR, kk_nvt_irq_giris(dir), "irq-giris");
	k->irq_biz = true;
	if (g & BIT(KK_NVT_IRQ_PIN)) {
		kk_nvt_sonuc(k, "DUR: kesme pini girise alinamadi (dir geri=%02x)", g & 0xff);
		return -EIO;
	}
	scnprintf(k->irq_durum, sizeof(k->irq_durum), "cikisti (dir=%02x), girise alindi (geri=%02x)", dir & 0xff, g & 0xff);
	return 0;
}

/*
 * G106 B3: TP pinctrl "default" as 4.9 novatek_pinctrl_select_normal writes it (pinctrl-single: mux RMW, then the
 * pad config; both written unconditionally as pinctrl-single does; 4.9 reaches the same final config value through
 * one write per property, here one write with the final value). Read back; any mismatch stops.
 */
static int kk_nvt_tp_pinctrl(struct kk_nvt *k)
{
	unsigned int pm, cf, g;

	pm = readl(k->aoioc + KK_NVT_AOIOC_PMX);
	cf = readl(k->aoioc + KK_NVT_AOIOC_CFG);
	k->aopmx_ilk = pm;
	k->aocfg_ilk = cf;
	k->aopin_biz = true;
	k->aopin_yazildi = true;
	g = kk_nvt_yaz(k, k->aoioc, k->f_aoioc, KK_NVT_AOIOC_PMX, kk_nvt_aopmx_49(pm), "tp-pinctrl-pmx-708");
	if (g != kk_nvt_aopmx_49(pm)) {
		kk_nvt_sonuc(k, "DUR: TP pinctrl mux fff11708 geri okuma %08x (beklenen %08x)", g, kk_nvt_aopmx_49(pm));
		return -EIO;
	}
	g = kk_nvt_yaz(k, k->aoioc, k->f_aoioc, KK_NVT_AOIOC_CFG, kk_nvt_aocfg_49(cf), "tp-pinctrl-cfg-708");
	if (g != kk_nvt_aocfg_49(cf)) {
		kk_nvt_sonuc(k, "DUR: TP pinctrl cfg fff11f08 geri okuma %08x (beklenen %08x)", g, kk_nvt_aocfg_49(cf));
		return -EIO;
	}
	return 0;
}

static void kk_nvt_ek(struct kk_nvt *k, const char *fmt, ...) __printf(2, 3);

/*
 * G110 B7: SSPSR (TFE b0, TNF b1, RNE b2, RFF b3, BSY b4), CR1 and CS gpio1.2 (dir, level) plus reset level, read only
 * (PL022 SR/CR1 reads have no side effect; GPIO data read through the address mask).
 */
static void kk_nvt_iz(struct kk_nvt *k, const char *ne)
{
	kk_nvt_ek(k, "  iz %s: sr=%02x cr1=%x cs dir=%u lvl=%u rst=%u\n", ne, readl(k->spi + KK_NVT_SSP_SR) & 0x1f,
		  readl(k->spi + KK_NVT_SSP_CR1) & 0xf, (readl(k->g1 + KK_NVT_GPIODIR) >> KK_NVT_CS_PIN) & 1,
		  (readl(k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN)) >> KK_NVT_CS_PIN) & 1,
		  (readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN)) >> KK_NVT_RST_PIN) & 1);
}

/*
 * G104 / G110 B7: PL022 4.9 restore_state registers (CR0/CPSR are set per trial), same five writes and values as
 * B3-B6, each read back; SR/CR1/CS/reset read right before and right after.
 */
static int kk_nvt_ssp_restore(struct kk_nvt *k, const char *ne)
{
	char a[24];

	scnprintf(a, sizeof(a), "%s-once", ne);
	kk_nvt_iz(k, a);
	k->ssp_yazildi = true;
	if ((kk_nvt_yaz(k, k->spi, k->f_spi, KK_NVT_SSP_DMACR, KK_NVT_49_DMACR, "ssp-dmacr") & 0x3) != KK_NVT_49_DMACR ||
	    (kk_nvt_yaz(k, k->spi, k->f_spi, KK_NVT_SSP_IMSC, KK_NVT_49_IMSC, "ssp-imsc") & 0xf) != KK_NVT_49_IMSC) {
		kk_nvt_sonuc(k, "DUR: PL022 DMACR/IMSC geri okuma tutmadi");
		return -EIO;
	}
	writel(0x3, k->spi + KK_NVT_SSP_ICR);
	kk_nvt_kaydet(k, "ssp-icr", k->f_spi + KK_NVT_SSP_ICR, 0x3, NOGEC);
	if ((kk_nvt_yaz(k, k->spi, k->f_spi, KK_NVT_SSP_TXFIFOCR, KK_NVT_49_TXFIFOCR, "ssp-txfifocr") & 0x1f) != KK_NVT_49_TXFIFOCR ||
	    (kk_nvt_yaz(k, k->spi, k->f_spi, KK_NVT_SSP_RXFIFOCR, KK_NVT_49_RXFIFOCR, "ssp-rxfifocr") & 0x1f) != KK_NVT_49_RXFIFOCR) {
		kk_nvt_sonuc(k, "DUR: PL022 TXFIFOCR/RXFIFOCR geri okuma tutmadi");
		return -EIO;
	}
	scnprintf(a, sizeof(a), "%s-sonra", ne);
	kk_nvt_iz(k, a);
	return 0;
}

/*
 * G108 B4: session setup, once, at the first trial (the chip itself is not addressed here):
 * clock checks, reset/CS/interrupt line state, interrupt line input, pads, CS idle high, SPI1 gate, PL022 identity,
 * PL022 4.9 restore_state registers (CR0/CPSR are set per trial), TP pinctrl "default" (B3).
 */
static int kk_nvt_oturum_ac(struct kk_nvt *k, int pin_sonra, int ssp_sonra)
{
	unsigned int st, ack, g;
	int e;

	kk_nvt_kapi(k, KK_NVT_CRG_G1_ST, KK_NVT_CRG_G1_ACK, &st, &ack);
	if (!kk_nvt_saat_acik(st, ack, KK_NVT_CRG_G1_BIT) || !kk_nvt_saat_acik(st, ack, KK_NVT_CRG_G5_BIT)) {
		kk_nvt_sonuc(k, "DUR: gpio1/gpio5 saati kapali (st=%08x ack=%08x)", st, ack);
		return -EBUSY;
	}
	k->rst_ilk = kk_nvt_reset_durum(readl(k->g5 + KK_NVT_GPIODIR), readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN)));
	e = kk_nvt_irq_pini(k);
	if (e)
		return e;
	e = kk_nvt_pad(k);
	if (e)
		return e;
	k->cs_ilk_dir = readl(k->g1 + KK_NVT_GPIODIR) & 0xff;
	k->cs_ilk_dat = readl(k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN)) & BIT(KK_NVT_CS_PIN);
	k->cs_ilk_var = true;
	e = kk_nvt_cs_hazirla(k);
	if (e) {
		kk_nvt_sonuc(k, "DUR: CS gpio1.2 geri okuma tutmadi");
		return e;
	}
	e = kk_nvt_spi_kapi_ac(k);
	if (e)
		return e;
	if (!kk_nvt_pl022_mi(readl(k->spi + KK_NVT_SSP_PID0), readl(k->spi + KK_NVT_SSP_PID1),
			     readl(k->spi + KK_NVT_SSP_CID0), readl(k->spi + KK_NVT_SSP_CID1),
			     readl(k->spi + KK_NVT_SSP_CID2), readl(k->spi + KK_NVT_SSP_CID3))) {
		kk_nvt_sonuc(k, "DUR: spi1 PrimeCell kimligi PL022 degil");
		return -ENODEV;
	}
	if (readl(k->spi + KK_NVT_SSP_CR1) & KK_NVT_SSP_CR1_SSE) {
		kk_nvt_sonuc(k, "DUR: spi1 zaten etkin (CR1=%08x), baska kullanici", readl(k->spi + KK_NVT_SSP_CR1));
		return -EBUSY;
	}
	kk_nvt_oku(k, k->spi, k->f_spi, KK_NVT_SSP_CR1, "ssp-cr1-ilk");
	for (g = 0; g < ARRAY_SIZE(kk_nvt_49_ssp); g++)
		k->ssp_ilk[g] = kk_nvt_oku(k, k->spi, k->f_spi, kk_nvt_49_ssp[g].ofs, kk_nvt_49_ssp[g].ne) & 0xffff;
	k->ssp_ilk_var = true;
	k->sspclk = kk_nvt_sspclk(readl(k->crg + KK_NVT_CRG_SPIMUX), k->sspclk_dt);
	if (!ssp_sonra) {	/* G110 B7 D1: before the first reset release */
		e = kk_nvt_ssp_restore(k, "oturum");
		if (e)
			return e;
	}
	k->pin_sonra = pin_sonra;
	if (!pin_sonra) {	/* G109: B4 order; with pin=sonra the first trial writes it after the reset action */
		e = kk_nvt_tp_pinctrl(k);
		if (e)
			return e;
	}
	k->oturum = true;
	return 0;
}

/* G108 B4: reset gpio5.0 data write + read-back + record; returns 0 when the read-back matches */
static int kk_nvt_rst_yaz(struct kk_nvt *k, unsigned int seviye, const char *ne)
{
	unsigned int g;

	writel(seviye << KK_NVT_RST_PIN, k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN));
	g = readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN));
	kk_nvt_kaydet(k, ne, k->f_g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN), seviye << KK_NVT_RST_PIN, g);
	if (k->rst_ilk == 0)
		k->rst_biz = true;	/* geri_al drives it low again at the end */
	return (((g >> KK_NVT_RST_PIN) & 1) == seviye) ? 0 : -EIO;
}

static void kk_nvt_ek(struct kk_nvt *k, const char *fmt, ...)
{
	va_list ap;

	if (k->n_son >= sizeof(k->sonuclar) - 1)
		return;
	va_start(ap, fmt);
	k->n_son += vscnprintf(k->sonuclar + k->n_son, sizeof(k->sonuclar) - k->n_son, fmt, ap);
	va_end(ap);
}

/*
 * G108 B4: one trial. Reset action and wait, CR0/CPSR for the requested rate, then
 * set_page 0x03F0FE, SWRST (FE 69), swrst_us, set_page 0x01F600, read 0x4E (1 + 7 / 1 + 8).
 * No other byte is written to the chip.
 */
static int kk_nvt_dene(struct kk_nvt *k, const struct kk_nvt_b4 *p, bool ilk)
{
	unsigned char b3[3], b2[2], tx[KK_NVT_TESHIS_LEN];
	unsigned int cps = 0, scr = 0, hiz, r[7], i, n = 1 + p->oku;
	int rst_once, e = 0, idx, kis;
	struct kk_nvt_cerc *c;
	ktime_t t0, ts;
	s64 bek, sw;

	hiz = kk_nvt_bolen(k->sspclk, p->hz, &cps, &scr);
	if (hiz < 100000) {
		kk_nvt_ek(k, "%s: RED bolen yok (hz=%u sspclk=%u)\n", p->ad, p->hz, k->sspclk);
		return -EINVAL;
	}
	rst_once = kk_nvt_reset_durum(readl(k->g5 + KK_NVT_GPIODIR), readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN)));
	if (p->rst && rst_once < 0) {
		kk_nvt_ek(k, "%s: RED reset hatti giris; darbe verilmez\n", p->ad);
		return -EINVAL;
	}
	k->son_kimlik = -1;
	kk_nvt_ek(k, "%s: basla ssp=%s\n", p->ad, p->ssp == 2 ? "sonra" : (p->ssp == 1 ? "once" : "-"));
	t0 = ktime_get();
	if (p->rst) {
		e = kk_nvt_rst_yaz(k, 0, "reset-darbe-0");
		if (!e && p->ssp == 1 && !ilk)		/* G110 B7: restore while the reset line is low */
			e = kk_nvt_ssp_restore(k, "darbe-alti") ? -EIO : 0;
		if (!e) {
			mdelay(KK_NVT_DARBE_MS);
			e = kk_nvt_rst_yaz(k, 1, "reset-darbe-1");
		}
		t0 = ktime_get();
	} else if (rst_once == 0) {
		if (p->ssp == 1 && !ilk)
			e = kk_nvt_ssp_restore(k, "yukseltme-oncesi") ? -EIO : 0;
		if (!e)
			e = kk_nvt_rst_yaz(k, 1, "reset-yukselt");
		t0 = ktime_get();
	} else if (p->ssp == 1 && !ilk) {
		e = kk_nvt_ssp_restore(k, "reset-yok") ? -EIO : 0;
	}
	if (e) {
		kk_nvt_ek(k, "%s: DUR reset/PL022 geri okuma tutmadi\n", p->ad);
		return -EIO;
	}
	/* G110 B7 D2: ssp=sonra -> restore right after the reset action (B3 order) */
	if (p->ssp == 2 && kk_nvt_ssp_restore(k, "birakma-sonrasi")) {
		kk_nvt_ek(k, "%s: DUR PL022 geri okuma tutmadi\n", p->ad);
		return -EIO;
	}
	/* G109 B5: pin=sonra -> the TP pinctrl is written here, after the first reset action (B3 order) */
	if (!k->aopin_yazildi && kk_nvt_tp_pinctrl(k)) {
		kk_nvt_ek(k, "%s: DUR TP pinctrl geri okuma tutmadi\n", p->ad);
		return -EIO;
	}
	while ((bek = ktime_us_delta(ktime_get(), t0)) < p->bekle_us) {
		if (p->bekle_us - bek > 3000)
			usleep_range(1000, 1200);
		else
			udelay(5);
	}
	if (kk_nvt_yaz(k, k->spi, k->f_spi, KK_NVT_SSP_CR0, kk_nvt_cr0(scr), "ssp-cr0") != kk_nvt_cr0(scr) ||
	    kk_nvt_yaz(k, k->spi, k->f_spi, KK_NVT_SSP_CPSR, cps, "ssp-cpsr") != cps) {
		kk_nvt_ek(k, "%s: DUR PL022 CR0/CPSR geri okuma tutmadi\n", p->ad);
		return -EIO;
	}
	k->deneme_cur = k->n_dene;
	k->cur_cs_us = p->cs_us;
	k->cur_olc = p->olc;
	k->cur_ara_us = 0;
	bek = ktime_us_delta(ktime_get(), t0);
	kk_nvt_cerceve_sayfa(b3, KK_NVT_SWRST_ADDR);
	e = kk_nvt_cerceve(k, "set_page 0x03F0FE", b3, 3, 0);
	kk_nvt_cerceve_yaz(b2, KK_NVT_SWRST_ADDR, KK_NVT_SWRST_VAL);
	if (!e)
		e = kk_nvt_cerceve(k, "SWRST 0x03F0FE<-0x69", b2, 2, 0);
	ts = ktime_get();
	if (!e) {
		usleep_range(p->swrst_us, p->swrst_us + 200);
		sw = ktime_us_delta(ktime_get(), ts);
		kk_nvt_cerceve_sayfa(b3, KK_NVT_ID_ADDR_PAGE);
		e = kk_nvt_cerceve(k, "set_page 0x01F600", b3, 3, 0);
	} else {
		sw = -1;
	}
	if (!e) {
		/* PL022 registers right before the read (SSE is off between messages) */
		r[0] = readl(k->spi + KK_NVT_SSP_CR0) & 0xffff;
		r[1] = readl(k->spi + KK_NVT_SSP_CR1) & 0xffff;
		r[2] = readl(k->spi + KK_NVT_SSP_CPSR) & 0xffff;
		for (i = 0; i < ARRAY_SIZE(kk_nvt_49_ssp); i++)
			r[3 + i] = readl(k->spi + kk_nvt_49_ssp[i].ofs) & 0xffff;
		kk_nvt_teshis_istek(tx, KK_NVT_ID_REG);
		k->cur_ara_us = p->ara_us;
		e = kk_nvt_cerceve(k, p->oku == 7 ? "oku 0x4E (1+7)" : "oku 0x4E (1+8)", tx, n, 1);
		k->cur_ara_us = 0;
	}
	k->cur_cs_us = 0;
	k->deneme_cur = 0;
	if (e) {
		kk_nvt_ek(k, "%s: DUR SPI cercevesi zaman asimi (%d)\n", p->ad, e);
		return -ETIMEDOUT;
	}
	c = &k->cerc[k->n_cerc - 1];
	idx = kk_nvt_kimlik_idx(c->rx, n);
	kis = idx < 0 ? kk_nvt_kimlik_kismi(c->rx, n) : -1;
	k->son_kimlik = idx;
	kk_nvt_ek(k, "%s: pin=%s olc=%d ssp=%s ", p->ad, k->pin_sonra ? "sonra" : "once", p->olc,
		  p->ssp == 2 ? "sonra" : (p->ssp == 1 ? "once" : "-"));
	kk_nvt_ek(k, "rst=%s(%d) bekle=%lldus hz=%u cs=%u ara=%u oku=1+%u swrst=%lldus | rx",
		  p->rst ? "darbe" : "yok", rst_once, bek, hiz, p->cs_us, p->ara_us, p->oku, sw);
	for (i = 0; i < n; i++)
		kk_nvt_ek(k, " %02x", c->rx[i]);
	kk_nvt_ek(k, " | rx0=%02x kimlik=%d kismi=%d | cs-x0=%lluns x0-x1=%lluns | r=%04x,%04x,%04x,%04x,%04x,%04x,%04x\n",
		  c->rx[0], idx, kis, c->t_cs_ns, c->t_ara_ns, r[0], r[1], r[2], r[3], r[4], r[5], r[6]);
	dev_info(k->dev, "kk: nvt: B4 %s kimlik=%d kismi=%d rx0=%02x\n", p->ad, idx, kis, c->rx[0]);
	return 0;
}

/* G108: probe-time state, read only (no write, no chip traffic) */
static void kk_nvt_ilk_oku(struct kk_nvt *k)
{
	unsigned int st, ack, en, sst, n = 0;
	char *b = k->ilk;
	const size_t m = sizeof(k->ilk);

	kk_nvt_kapi(k, KK_NVT_CRG_SPI1_ST, KK_NVT_CRG_SPI1_ACK, &st, &ack);
	n += scnprintf(b + n, m - n, "spi1 kapi st=%u ack=%u\n", (st >> 9) & 1, (ack >> 9) & 1);
	kk_nvt_kapi(k, KK_NVT_CRG_G1_ST, KK_NVT_CRG_G1_ACK, &st, &ack);
	if (kk_nvt_saat_acik(st, ack, KK_NVT_CRG_G1_BIT) && kk_nvt_saat_acik(st, ack, KK_NVT_CRG_G5_BIT))
		n += scnprintf(b + n, m - n, "reset gpio5.0 dir=%u data=%u; cs gpio1.2 dir=%u data=%u\n",
			       (readl(k->g5 + KK_NVT_GPIODIR) >> KK_NVT_RST_PIN) & 1,
			       (readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN)) >> KK_NVT_RST_PIN) & 1,
			       (readl(k->g1 + KK_NVT_GPIODIR) >> KK_NVT_CS_PIN) & 1,
			       (readl(k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN)) >> KK_NVT_CS_PIN) & 1);
	else
		n += scnprintf(b + n, m - n, "gpio1/gpio5 saati kapali; okunmadi (st=%08x ack=%08x)\n", st, ack);
	n += scnprintf(b + n, m - n, "spi1 pmx 708=%u 70c=%u 710=%u 714=%u cfg 708=%02x 70c=%02x 710=%02x 714=%02x\n",
		       readl(k->pmx + 0x708) & 7, readl(k->pmx + 0x70c) & 7, readl(k->pmx + 0x710) & 7,
		       readl(k->pmx + 0x714) & 7, readl(k->cfg + 0x708) & 0xff, readl(k->cfg + 0x70c) & 0xff,
		       readl(k->cfg + 0x710) & 0xff, readl(k->cfg + 0x714) & 0xff);
	n += scnprintf(b + n, m - n, "irq ped aoioc pmx 708=%08x cfg 708=%08x\n", readl(k->aoioc + KK_NVT_AOIOC_PMX),
		       readl(k->aoioc + KK_NVT_AOIOC_CFG));
	en = readl(k->sc + KK_NVT_SC_CLKEN0);
	sst = readl(k->sc + KK_NVT_SC_STAT0);
	if (kk_nvt_saat_acik(en, sst, KK_NVT_SC_AOGPIO4_BIT) &&
	    kk_nvt_pl061_mi(readl(k->aog + 0xfe0), readl(k->aog + 0xfe4), readl(k->aog + 0xff0), readl(k->aog + 0xff4),
			    readl(k->aog + 0xff8), readl(k->aog + 0xffc)))
		n += scnprintf(b + n, m - n, "irq gpio210 (ao gpio26.2) dir=%u data=%u\n",
			       (readl(k->aog + KK_NVT_GPIODIR) >> KK_NVT_IRQ_PIN) & 1,
			       (readl(k->aog + kk_nvt_data_ofs(KK_NVT_IRQ_PIN)) >> KK_NVT_IRQ_PIN) & 1);
	else
		n += scnprintf(b + n, m - n, "irq gpio210 okunmadi (saat/PL061 kimligi yok)\n");
	scnprintf(b + n, m - n, "ekran: bu surucu okumaz (kirin710-drm durum)\n");
}

/* ---- sysfs ---- */
static ssize_t durum_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	unsigned int st, ack, g1, g5, n = 0;

	mutex_lock(&k->kilit);
	kk_nvt_kapi(k, KK_NVT_CRG_SPI1_ST, KK_NVT_CRG_SPI1_ACK, &st, &ack);
	n += scnprintf(b + n, PAGE_SIZE - n, "spi1 kapi st=%u ack=%u (b9) ham %08x %08x\n", (st >> 9) & 1, (ack >> 9) & 1, st, ack);
	kk_nvt_kapi(k, KK_NVT_CRG_G1_ST, KK_NVT_CRG_G1_ACK, &st, &ack);
	g1 = kk_nvt_saat_acik(st, ack, KK_NVT_CRG_G1_BIT);
	g5 = kk_nvt_saat_acik(st, ack, KK_NVT_CRG_G5_BIT);
	n += scnprintf(b + n, PAGE_SIZE - n, "gpio1 saat=%u gpio5 saat=%u (ham %08x %08x)\n", g1, g5, st, ack);
	n += scnprintf(b + n, PAGE_SIZE - n, "clkmux_spi=%08x clkdiv_spi=%08x clkgt_spi=%08x\n", readl(k->crg + KK_NVT_CRG_SPIMUX),
		       readl(k->crg + KK_NVT_CRG_SPIDIV), readl(k->crg + KK_NVT_CRG_SPIGT));
	n += scnprintf(b + n, PAGE_SIZE - n, "pmx 708=%u 70c=%u 710=%u 714=%u cfg 708=%02x 70c=%02x 710=%02x 714=%02x\n",
		       readl(k->pmx + 0x708) & 7, readl(k->pmx + 0x70c) & 7, readl(k->pmx + 0x710) & 7, readl(k->pmx + 0x714) & 7,
		       readl(k->cfg + 0x708) & 0xff, readl(k->cfg + 0x70c) & 0xff, readl(k->cfg + 0x710) & 0xff,
		       readl(k->cfg + 0x714) & 0xff);
	if (g1 && g5) {
		n += scnprintf(b + n, PAGE_SIZE - n, "cs gpio1.2 dir=%u data=%u; reset gpio5.0 dir=%u data=%u\n",
			       (readl(k->g1 + KK_NVT_GPIODIR) >> KK_NVT_CS_PIN) & 1,
			       (readl(k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN)) >> KK_NVT_CS_PIN) & 1,
			       (readl(k->g5 + KK_NVT_GPIODIR) >> KK_NVT_RST_PIN) & 1,
			       (readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN)) >> KK_NVT_RST_PIN) & 1);
	} else {
		n += scnprintf(b + n, PAGE_SIZE - n, "gpio bankalari okunmadi (saat kapali)\n");
	}
	n += scnprintf(b + n, PAGE_SIZE - n, "sspclk=%u oturum=%u bitti=%u deneme=%u yazma=%u cerceve=%u cs_gecis=%u\n",
		       k->sspclk, k->oturum, k->bitti, k->n_dene, k->n_kayit, k->n_cerc, k->cs_say);
	n += scnprintf(b + n, PAGE_SIZE - n, "tp_pinctrl yazildi=%u ilk pmx=%08x cfg=%08x simdi pmx=%08x cfg=%08x\n",
		       k->aopin_yazildi, k->aopmx_ilk, k->aocfg_ilk, readl(k->aoioc + KK_NVT_AOIOC_PMX),
		       readl(k->aoioc + KK_NVT_AOIOC_CFG));
	n += scnprintf(b + n, PAGE_SIZE - n, "sonuc: %s\n", k->sonuc[0] ? k->sonuc : "-");
	mutex_unlock(&k->kilit);
	return n;
}
static DEVICE_ATTR_RO(durum);

static ssize_t kk_nvt_yazmalar_sayfa(struct kk_nvt *k, char *b, unsigned int bas)
{
	unsigned int i, n = 0;

	mutex_lock(&k->kilit);
	for (i = bas; i < k->n_kayit && i < bas + KK_NVT_KAYIT_SAYFA; i++) {
		struct kk_nvt_yazma *y = &k->kayit[i];

		if (y->geri == NOGEC)
			n += scnprintf(b + n, PAGE_SIZE - n, "%lu ms %s %08x <- %x geri=-\n", y->up_ms, y->ne, y->adres, y->deger);
		else
			n += scnprintf(b + n, PAGE_SIZE - n, "%lu ms %s %08x <- %x geri=%x\n", y->up_ms, y->ne, y->adres, y->deger, y->geri);
	}
	if (bas + KK_NVT_KAYIT_SAYFA >= KK_NVT_KAYIT && k->n_kayit >= KK_NVT_KAYIT)
		n += scnprintf(b + n, PAGE_SIZE - n, "UYARI: kayit dolu (%u); sonraki yazmalar kaydedilmedi\n", KK_NVT_KAYIT);
	mutex_unlock(&k->kilit);
	return n;
}

#define KK_NVT_YAZMA_SAYFA(ad, sayfa)								\
static ssize_t ad##_show(struct device *d, struct device_attribute *a, char *b)			\
{												\
	return kk_nvt_yazmalar_sayfa(dev_get_drvdata(d), b, (sayfa) * KK_NVT_KAYIT_SAYFA);	\
}												\
KK_TES DEVICE_ATTR_RO(ad)

KK_NVT_YAZMA_SAYFA(yazmalar, 0);
KK_NVT_YAZMA_SAYFA(yazmalar2, 1);
KK_NVT_YAZMA_SAYFA(yazmalar3, 2);
KK_NVT_YAZMA_SAYFA(yazmalar4, 3);
KK_NVT_YAZMA_SAYFA(yazmalar5, 4);

static ssize_t kk_nvt_cerceve_sayfa_goster(struct kk_nvt *k, char *b, unsigned int bas)
{
	unsigned int i, j, n = 0;

	mutex_lock(&k->kilit);
	for (i = bas; i < k->n_cerc && i < bas + KK_NVT_CERC_SAYFA; i++) {
		struct kk_nvt_cerc *c = &k->cerc[i];

		n += scnprintf(b + n, PAGE_SIZE - n, "d%u %s tx", c->deneme, c->ne);
		for (j = 0; j < c->n; j++)
			n += scnprintf(b + n, PAGE_SIZE - n, " %02x", c->tx[j]);
		n += scnprintf(b + n, PAGE_SIZE - n, " rx");
		for (j = 0; j < c->n; j++)
			n += scnprintf(b + n, PAGE_SIZE - n, " %02x", c->rx[j]);
		n += scnprintf(b + n, PAGE_SIZE - n, " | fifo %u/%u | t %llu/%llu/%llu ns\n", c->once_bosalt, c->sonra_kalan,
			       c->t_cs_ns, c->t_ara_ns, c->t_top_ns);
	}
	if (!bas) {
		for (i = 0; i < k->n_oku; i++)
			n += scnprintf(b + n, PAGE_SIZE - n, "oku %s %08x = %08x\n", k->oku[i].ne, k->oku[i].adres, k->oku[i].deger);
		if (k->irq_durum[0])
			n += scnprintf(b + n, PAGE_SIZE - n, "kesme pini: %s\n", k->irq_durum);
	}
	mutex_unlock(&k->kilit);
	return n;
}

#define KK_NVT_CERC_GOSTER(ad, sayfa)								\
static ssize_t ad##_show(struct device *d, struct device_attribute *a, char *b)			\
{												\
	return kk_nvt_cerceve_sayfa_goster(dev_get_drvdata(d), b, (sayfa) * KK_NVT_CERC_SAYFA);	\
}												\
KK_TES DEVICE_ATTR_RO(ad)

KK_NVT_CERC_GOSTER(cerceveler, 0);
KK_NVT_CERC_GOSTER(cerceveler2, 1);
KK_NVT_CERC_GOSTER(cerceveler3, 2);

static ssize_t ilk_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);

	return scnprintf(b, PAGE_SIZE, "%s", k->ilk);
}
KK_TES DEVICE_ATTR_RO(ilk);

static ssize_t sonuclar_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	ssize_t n;

	mutex_lock(&k->kilit);
	n = scnprintf(b, PAGE_SIZE, "%s", k->n_son ? k->sonuclar : "deneme yok\n");
	mutex_unlock(&k->kilit);
	return n;
}
KK_TES DEVICE_ATTR_RO(sonuclar);

/* G108 B4: one trial per write; the first write also sets up the session; any stop ends the session */
static ssize_t dene_store(struct device *d, struct device_attribute *a, const char *buf, size_t n)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	struct kk_nvt_b4 p;
	char s[160];
	bool ilk = false;
	int e;

	if (n >= sizeof(s))
		return -EINVAL;
	memcpy(s, buf, n);
	s[n] = 0;
	if (kk_nvt_b4_ayristir(s, &p))
		return -EINVAL;
	mutex_lock(&k->kilit);
	if (k->bitti || k->n_dene >= KK_NVT_B4_MAX_DENEME) {
		mutex_unlock(&k->kilit);
		return -EBUSY;
	}
	k->n_dene++;
	e = 0;
	if (!k->oturum) {
		kk_nvt_sonuc(k, "oturum");
		ilk = true;
		e = kk_nvt_oturum_ac(k, p.pin, p.ssp == 2);
		if (e)
			kk_nvt_ek(k, "%s: oturum acilamadi: %s\n", p.ad, k->sonuc);
	}
	if (!e) {
		e = kk_nvt_dene(k, &p, ilk);
		if (e == -EINVAL)
			e = 0;		/* rejected before any write of this trial: the session stays */
	}
	if (e) {
		kk_nvt_geri_al(k);
		k->bitti = true;
		kk_nvt_ek(k, "oturum kapandi (hata %d), geri alindi\n", e);
	}
	mutex_unlock(&k->kilit);
	return n;
}
KK_TES DEVICE_ATTR_WO(dene);

static void kk_nvt_dokun_durdur(struct kk_nvt *k);

static ssize_t bitir_store(struct device *d, struct device_attribute *a, const char *buf, size_t n)
{
	struct kk_nvt *k = dev_get_drvdata(d);

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	kk_nvt_dokun_durdur(k);		/* G112 B9: the touch thread takes the lock itself */
	mutex_lock(&k->kilit);
	if (!k->bitti) {
		kk_nvt_geri_al(k);
		k->bitti = true;
		kk_nvt_ek(k, "bitir: geri alindi (yazma=%u cerceve=%u)\n", k->n_kayit, k->n_cerc);
		dev_info(d, "kk: nvt: B4 bitti (deneme=%u yazma=%u cerceve=%u)\n", k->n_dene, k->n_kayit, k->n_cerc);
	}
	mutex_unlock(&k->kilit);
	return n;
}
KK_TES DEVICE_ATTR_WO(bitir);

/*
 * G110 B7: Ekran-3b step 1 (karar.h: 4.9 lines). Only after a trial whose identity read was aligned (index 2), in the
 * open session, at most 3 times. Chip traffic: set_page EVENT_BUF|0x60, reads 0x60 (1 + 6, <= 50 x 10 ms),
 * set_page EVENT_BUF|0x78, read 0x78 (1 + 17, <= 3 retries). No host command, no reset/PL022 write.
 */
static unsigned int kk_nvt_bilgi_ek(struct kk_nvt *k, unsigned int n, const char *fmt, ...) __printf(3, 4);
static unsigned int kk_nvt_bilgi_ek(struct kk_nvt *k, unsigned int n, const char *fmt, ...)
{
	va_list ap;

	if (n >= sizeof(k->bilgi) - 1)
		return n;
	va_start(ap, fmt);
	n += vscnprintf(k->bilgi + n, sizeof(k->bilgi) - n, fmt, ap);
	va_end(ap);
	return n;
}

static int kk_nvt_bilgi_calis(struct kk_nvt *k)
{
	unsigned char b3[3], tx[1 + KK_NVT_FWINFO_LEN], son[1 + KK_NVT_FWINFO_LEN];
	unsigned int n = strnlen(k->bilgi, sizeof(k->bilgi)), i, j, say = 0, dene;
	u64 t0 = ktime_get_ns();
	int e, tamam = 0;

	n = kk_nvt_bilgi_ek(k, n, "bilgi %u (up %llu ms): reset=%u\n", k->n_bilgi, ktime_get_boottime_ns() / 1000000,
			    (readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN)) >> KK_NVT_RST_PIN) & 1);
	k->kayitsiz = true;
	k->zaman49 = true;	/* G112 B9 */
	/* nvt_kit_check_fw_reset_state(RESET_STATE_NORMAL_RUN), SPI branch */
	kk_nvt_cerceve_sayfa(b3, KK_NVT_EVENT_BUF | KK_NVT_EV_RESET);
	e = kk_nvt_cerceve(k, "set_page EVENT|60", b3, 3, 0);
	n = kk_nvt_bilgi_ek(k, n, "set_page %02x %02x %02x e=%d\n", b3[0], b3[1], b3[2], e);
	memset(son, 0xee, sizeof(son));
	for (i = 0; !e && i <= KK_NVT_RESET_DENEME; i++) {
		kk_nvt_okuma_istek(tx, KK_NVT_EV_RESET, KK_NVT_RESET_LEN);
		e = kk_nvt_cerceve(k, "oku 0x60 (1+6)", tx, 1 + KK_NVT_RESET_LEN, 1);
		if (e)
			break;
		say++;
		if (memcmp(son, k->rx_son, 1 + KK_NVT_RESET_LEN)) {	/* log only changes */
			memcpy(son, k->rx_son, 1 + KK_NVT_RESET_LEN);
			n = kk_nvt_bilgi_ek(k, n, "  0x60 #%u +%llu ms rx", i, (ktime_get_ns() - t0) / 1000000);
			for (j = 0; j < 1 + KK_NVT_RESET_LEN; j++)
				n = kk_nvt_bilgi_ek(k, n, " %02x", k->rx_son[j]);
			n = kk_nvt_bilgi_ek(k, n, " | buf1=%02x\n", kk_nvt_buf(k->rx_son, 1));
		}
		if (kk_nvt_reset_tamam(kk_nvt_buf(k->rx_son, 1))) {
			tamam = 1;
			break;
		}
		msleep(10);
	}
	k->normal_run = tamam;
	n = kk_nvt_bilgi_ek(k, n, "reset durumu: %s (okuma %u, son buf1=%02x) e=%d\n",
			    tamam ? "NORMAL_RUN" : "ulasilmadi", say, kk_nvt_buf(son, 1), e);
	/* nvt_kit_get_fw_info */
	for (dene = 0; !e && dene <= KK_NVT_FWINFO_DENEME; dene++) {
		kk_nvt_cerceve_sayfa(b3, KK_NVT_EVENT_BUF | KK_NVT_EV_FWINFO);
		e = kk_nvt_cerceve(k, "set_page EVENT|78", b3, 3, 0);
		kk_nvt_okuma_istek(tx, KK_NVT_EV_FWINFO, KK_NVT_FWINFO_LEN);
		if (!e)
			e = kk_nvt_cerceve(k, "oku 0x78 (1+17)", tx, 1 + KK_NVT_FWINFO_LEN, 1);
		if (e)
			break;
		n = kk_nvt_bilgi_ek(k, n, "fwinfo %u: set_page %02x %02x %02x rx", dene, b3[0], b3[1], b3[2]);
		for (j = 0; j < 1 + KK_NVT_FWINFO_LEN; j++)
			n = kk_nvt_bilgi_ek(k, n, " %02x", k->rx_son[j]);
		n = kk_nvt_bilgi_ek(k, n, "\n");
		if (kk_nvt_fwinfo_gecerli(k->rx_son))
			break;
	}
	k->kayitsiz = false;
	k->zaman49 = false;
	if (e) {
		n = kk_nvt_bilgi_ek(k, n, "DUR: SPI cercevesi zaman asimi (%d)\n", e);
		return e;
	}
	n = kk_nvt_bilgi_ek(k, n, "fw_ver=%02x ~=%02x (%s) x_num=%u y_num=%u button_num=%u | [t] abs_x_max=%u abs_y_max=%u\n",
			    kk_nvt_buf(k->rx_son, 1), kk_nvt_buf(k->rx_son, 2),
			    kk_nvt_fwinfo_gecerli(k->rx_son) ? "gecerli" : "BOZUK", kk_nvt_buf(k->rx_son, 3),
			    kk_nvt_buf(k->rx_son, 4), kk_nvt_buf(k->rx_son, 11),
			    (kk_nvt_buf(k->rx_son, 5) << 8) | kk_nvt_buf(k->rx_son, 6),
			    (kk_nvt_buf(k->rx_son, 7) << 8) | kk_nvt_buf(k->rx_son, 8));
	return 0;
}

static ssize_t bilgi_store(struct device *d, struct device_attribute *a, const char *buf, size_t n)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	int e;

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&k->kilit);
	if (!k->oturum || k->bitti || k->son_kimlik != 2 || k->n_bilgi >= 3 ||
	    !((readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN)) >> KK_NVT_RST_PIN) & 1)) {
		mutex_unlock(&k->kilit);
		return -EBUSY;
	}
	k->n_bilgi++;
	e = kk_nvt_bilgi_calis(k);
	if (e) {
		kk_nvt_geri_al(k);
		k->bitti = true;
		kk_nvt_ek(k, "bilgi: oturum kapandi (hata %d), geri alindi\n", e);
	}
	mutex_unlock(&k->kilit);
	return n;
}

static ssize_t bilgi_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	ssize_t n;

	mutex_lock(&k->kilit);
	n = scnprintf(b, PAGE_SIZE, "%s", k->bilgi[0] ? k->bilgi : "bilgi yok\n");
	mutex_unlock(&k->kilit);
	return n;
}
KK_TES DEVICE_ATTR_RW(bilgi);

/*
 * G110 B7: TP interrupt line gpio210 (AO gpio26.2) level, polled for 1..60 s, read only: DATA through the pin-2
 * address mask every ~250 us; RIS read before and after (PL061 raw status, read has no side effect). Only when the
 * bank is clocked and answers as a PL061. Counts samples per level and edges, keeps the first 24 edges.
 */
static ssize_t irq_store(struct device *d, struct device_attribute *a, const char *buf, size_t n)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	unsigned int sn, en, st, v, eski, dus = 0, yuk = 0, kenar = 0, ris0, j = 0;
	u64 t0, son, t;
	char *b = k->irq;
	const size_t m = sizeof(k->irq);

	if (kstrtouint(buf, 10, &sn) || sn < 1 || sn > 60)
		return -EINVAL;
	mutex_lock(&k->kilit);
	en = readl(k->sc + KK_NVT_SC_CLKEN0);
	st = readl(k->sc + KK_NVT_SC_STAT0);
	if (!kk_nvt_saat_acik(en, st, KK_NVT_SC_AOGPIO4_BIT) ||
	    !kk_nvt_pl061_mi(readl(k->aog + 0xfe0), readl(k->aog + 0xfe4), readl(k->aog + 0xff0), readl(k->aog + 0xff4),
			     readl(k->aog + 0xff8), readl(k->aog + 0xffc))) {
		scnprintf(b, m, "irq: ao-gpio4 saat/PL061 yok; okunmadi\n");
		mutex_unlock(&k->kilit);
		return n;
	}
	ris0 = readl(k->aog + 0x414) & 0xff;
	j = scnprintf(b, m, "irq %us: dir=%02x is=%02x ibe=%02x iev=%02x ie=%02x ris=%02x reset=%u\n", sn,
		      readl(k->aog + KK_NVT_GPIODIR) & 0xff, readl(k->aog + 0x404) & 0xff, readl(k->aog + 0x408) & 0xff,
		      readl(k->aog + 0x40c) & 0xff, readl(k->aog + 0x410) & 0xff, ris0,
		      (readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN)) >> KK_NVT_RST_PIN) & 1);
	t0 = ktime_get_ns();
	son = t0 + (u64)sn * NSEC_PER_SEC;
	eski = (readl(k->aog + kk_nvt_data_ofs(KK_NVT_IRQ_PIN)) >> KK_NVT_IRQ_PIN) & 1;
	j += scnprintf(b + j, m - j, "ilk seviye %u\n", eski);
	while ((t = ktime_get_ns()) < son) {
		v = (readl(k->aog + kk_nvt_data_ofs(KK_NVT_IRQ_PIN)) >> KK_NVT_IRQ_PIN) & 1;
		if (v)
			yuk++;
		else
			dus++;
		if (v != eski) {
			if (kenar < 24)
				j += scnprintf(b + j, m - j, "  kenar %u: +%llu us -> %u\n", kenar, (t - t0) / 1000, v);
			kenar++;
			eski = v;
		}
		usleep_range(200, 300);
	}
	scnprintf(b + j, m - j, "ornek dusuk=%u yuksek=%u kenar=%u son seviye=%u ris sonra=%02x (once %02x)\n", dus, yuk,
		  kenar, eski, readl(k->aog + 0x414) & 0xff, ris0);
	mutex_unlock(&k->kilit);
	return n;
}

static ssize_t irq_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	ssize_t n;

	mutex_lock(&k->kilit);
	n = scnprintf(b, PAGE_SIZE, "%s", k->irq[0] ? k->irq : "irq yoklamasi yok\n");
	mutex_unlock(&k->kilit);
	return n;
}
KK_TES DEVICE_ATTR_RW(irq);

/* G111 B8: append to a text buffer */
static unsigned int kk_nvt_metin(char *b, size_t m, unsigned int n, const char *fmt, ...) __printf(4, 5);
static unsigned int kk_nvt_metin(char *b, size_t m, unsigned int n, const char *fmt, ...)
{
	va_list ap;

	if (n >= m - 1)
		return n;
	va_start(ap, fmt);
	n += vscnprintf(b + n, m - n, fmt, ap);
	va_end(ap);
	return n;
}

/* G111 B8: set_page EVENT_BUF|ofs then read ofs (1 + len); RX in k->rx_son */
static int kk_nvt_ev_oku(struct kk_nvt *k, unsigned int ofs, unsigned int len)
{
	unsigned char b3[3], tx[KK_NVT_CERC_LEN];
	int e;

	if (1 + len > KK_NVT_CERC_LEN)
		return -EINVAL;
	kk_nvt_cerceve_sayfa(b3, KK_NVT_EVENT_BUF | ofs);
	e = kk_nvt_cerceve(k, "set_page EVENT", b3, 3, 0);
	kk_nvt_okuma_istek(tx, ofs, len);
	if (!e && k->z_cift)			/* G112 B10: discard the first read after a set_page */
		e = kk_nvt_cerceve(k, "oku EVENT (atilan)", tx, 1 + len, 1);
	if (!e)
		e = kk_nvt_cerceve(k, "oku EVENT", tx, 1 + len, 1);
	return e;
}

/*
 * G111 B8: "uzun" <- N (1..10): N x [1 + 17 at 0x78, 1 + 64 at 0x00], read only. Each read compared with the first of
 * its kind; fw info validity checked at rx[2] (4.9 buf[1]) without any manual shift.
 */
static ssize_t uzun_store(struct device *d, struct device_attribute *a, const char *buf, size_t cnt)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	unsigned char ilk17[1 + KK_NVT_FWINFO_LEN], ilk64[1 + KK_NVT_UZUN_LEN];
	unsigned int sn, i, j, n = 0, fark17 = 0, fark64 = 0, gecerli = 0;
	int e = 0;

	if (kstrtouint(buf, 10, &sn) || sn < 1 || sn > KK_NVT_UZUN_MAX)
		return -EINVAL;
	mutex_lock(&k->kilit);
	if (!k->oturum || k->bitti || k->son_kimlik != 2 || k->n_uzun >= 2) {
		mutex_unlock(&k->kilit);
		return -EBUSY;
	}
	k->n_uzun++;
	n = strnlen(k->uzun, sizeof(k->uzun));
	k->kayitsiz = true;
	k->zaman49 = true;	/* G112 B9 */
	for (i = 0; i < sn && !e; i++) {
		e = kk_nvt_ev_oku(k, KK_NVT_EV_FWINFO, KK_NVT_FWINFO_LEN);
		if (e)
			break;
		if (kk_nvt_fwinfo_gecerli(k->rx_son))
			gecerli++;
		if (!i)
			memcpy(ilk17, k->rx_son, sizeof(ilk17));
		else if (memcmp(ilk17, k->rx_son, sizeof(ilk17))) {
			fark17++;
			n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, "  1+17 #%u FARKLI rx", i);
			for (j = 0; j < sizeof(ilk17); j++)
				n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, " %02x", k->rx_son[j]);
			n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, "\n");
		}
		e = kk_nvt_ev_oku(k, KK_NVT_EV_OLAY, KK_NVT_UZUN_LEN);
		if (e)
			break;
		if (!i)
			memcpy(ilk64, k->rx_son, sizeof(ilk64));
		else if (memcmp(ilk64, k->rx_son, sizeof(ilk64))) {
			fark64++;
			n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, "  1+64 #%u FARKLI rx[0..23]", i);
			for (j = 0; j < 24; j++)
				n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, " %02x", k->rx_son[j]);
			n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, "\n");
		}
	}
	k->kayitsiz = false;
	k->zaman49 = false;
	n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, "uzun %u: tur=%u e=%d | 1+17 gecerli=%u fark=%u | 1+64 fark=%u\n", k->n_uzun,
			 i, e, gecerli, fark17, fark64);
	if (i) {
		n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, "  1+17 ilk rx");
		for (j = 0; j < sizeof(ilk17); j++)
			n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, " %02x", ilk17[j]);
		n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, "\n  fw_ver=%02x ~=%02x x_num=%u y_num=%u abs=%ux%u button=%u\n",
				 kk_nvt_buf(ilk17, 1), kk_nvt_buf(ilk17, 2), kk_nvt_buf(ilk17, 3), kk_nvt_buf(ilk17, 4),
				 (kk_nvt_buf(ilk17, 5) << 8) | kk_nvt_buf(ilk17, 6),
				 (kk_nvt_buf(ilk17, 7) << 8) | kk_nvt_buf(ilk17, 8), kk_nvt_buf(ilk17, 11));
		n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, "  1+64 ilk rx");
		for (j = 0; j < sizeof(ilk64); j++)
			n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, " %02x", ilk64[j]);
		n = kk_nvt_metin(k->uzun, sizeof(k->uzun), n, "\n");
	}
	if (e) {
		kk_nvt_geri_al(k);
		k->bitti = true;
		kk_nvt_ek(k, "uzun: oturum kapandi (hata %d), geri alindi\n", e);
	}
	mutex_unlock(&k->kilit);
	return cnt;
}

static ssize_t uzun_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	ssize_t n;

	mutex_lock(&k->kilit);
	n = scnprintf(b, PAGE_SIZE, "%s", k->uzun[0] ? k->uzun : "uzun yok\n");
	mutex_unlock(&k->kilit);
	return n;
}
KK_TES DEVICE_ATTR_RW(uzun);

/*
 * G111 B8: "komut" <- 72 | 76 | 7e, only in this order, once each, after bilgi saw NORMAL_RUN (karar.h: 4.9 lines).
 * 35 ms wait, set_page EVENT_BUF|0x50, read 0x5A (1+2) and 0x50 (1+1), write D0 cc, then 0x50 polled back to 0
 * (<= 10 x 10 ms) and 0x5A bit read. Any mismatch: no further command, reset low (geri al), session ends.
 */
static ssize_t komut_store(struct device *d, struct device_attribute *a, const char *buf, size_t cnt)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	unsigned char b2[2];
	unsigned int cmd, n, d5a0, d500, d50 = 0xff, d5a1, j;
	int idx, e;
	u64 t0;

	if (kstrtouint(buf, 16, &cmd))
		return -EINVAL;
	mutex_lock(&k->kilit);
	idx = kk_nvt_komut_izin(k->n_komut, cmd);
	if (idx < 0 || !k->oturum || k->bitti || k->son_kimlik != 2 || !k->normal_run) {
		mutex_unlock(&k->kilit);
		return -EBUSY;
	}
	k->n_komut++;
	n = strnlen(k->komut, sizeof(k->komut));
	k->kayitsiz = true;
	k->zaman49 = true;	/* G112 B9 */
	msleep(KK_NVT_KOMUT_MS);
	e = kk_nvt_ev_oku(k, KK_NVT_EV_DURUM, 2);
	d5a0 = kk_nvt_buf(k->rx_son, 1);
	if (!e)
		e = kk_nvt_ev_oku(k, KK_NVT_EV_HOST_CMD, 1);
	d500 = kk_nvt_buf(k->rx_son, 1);
	kk_nvt_cerceve_yaz(b2, KK_NVT_EV_HOST_CMD, cmd);
	if (!e)
		e = kk_nvt_cerceve(k, "HOST_CMD", b2, 2, 0);
	t0 = ktime_get_ns();
	for (j = 0; !e && j < 10; j++) {
		msleep(10);
		e = kk_nvt_ev_oku(k, KK_NVT_EV_HOST_CMD, 1);
		d50 = kk_nvt_buf(k->rx_son, 1);
		if (!d50)
			break;
	}
	if (!e)
		e = kk_nvt_ev_oku(k, KK_NVT_EV_DURUM, 2);
	d5a1 = kk_nvt_buf(k->rx_son, 1);
	k->kayitsiz = false;
	k->zaman49 = false;
	n = kk_nvt_metin(k->komut, sizeof(k->komut), n,
			 "komut %u %02x (%s): yaz %02x %02x | once 5a=%02x 50=%02x | 50 -> %02x (+%llu ms, okuma %u) | 5a=%02x bit%u=%u | e=%d\n",
			 k->n_komut, cmd, kk_nvt_komut_49[idx].ad, b2[0], b2[1], d5a0, d500, d50,
			 (ktime_get_ns() - t0) / 1000000, j + 1, d5a1, kk_nvt_komut_49[idx].bit,
			 (d5a1 >> kk_nvt_komut_49[idx].bit) & 1, e);
	if (e || d50 || ((d5a1 >> kk_nvt_komut_49[idx].bit) & 1)) {
		n = kk_nvt_metin(k->komut, sizeof(k->komut), n, "DUR: el sikisma tutmadi; geri alindi (reset dusuk)\n");
		kk_nvt_geri_al(k);
		k->bitti = true;
		kk_nvt_ek(k, "komut %02x: DUR, geri alindi\n", cmd);
	}
	mutex_unlock(&k->kilit);
	return cnt;
}

static ssize_t komut_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	ssize_t n;

	mutex_lock(&k->kilit);
	n = scnprintf(b, PAGE_SIZE, "%s", k->komut[0] ? k->komut : "komut yok\n");
	mutex_unlock(&k->kilit);
	return n;
}
KK_TES DEVICE_ATTR_RW(komut);

/*
 * G114 B12: "dokun" <- seconds (1..300; 0 stops) as the 4.9 touch path:
 *  - interrupt: gpio210 = AO PL061 pin 2 through the kernel pl061 driver (DT karakutu,tp-irq-gpios = <&ao_gpio4 2 0>;
 *    only pin 2 is requested), 4.9 trigger irq_config 3 = TS_IRQ_FALL_EDGE (huawei_ts_kit.h:417-423,
 *    huawei_ts_kit_core.c:3336-3357). Top half = 4.9 ts_irq_handler (:1390-1414): disable_irq_nosync + hand off; the
 *    thread reads, then enable_irq (4.9 ts thread). Spare: if no interrupt arrived at all, 20 ms level poll (read only).
 *  - read: 4.9 novatek_irq_bottom_half (nt36xxx_ops.c:3155-3171): support_aft = 1, wx_support = 1 (device DT) ->
 *    read_length = POINT_AFT_DATA_LEN_WX 153 = address 0x00 + 152 data, one message split 1 + 152
 *    (novatek_ts_kit_spi_read_transfer :290-330); no set_page there. The EVENT_BUF page is already selected by the
 *    0x78 fw-info read (bilgi), byte for byte the same page frame (ff 04 38) as 4.9 nvt_fw_crc_enable :628; one
 *    identical set_page at the start is kept.
 *  - log: every read's 152 raw bytes + time + source (ring of KK_NVT_HAM_KAP, newest kept), decoded points, counts.
 * No write to the chip, reads + that one set_page only. Storm guard: > KK_NVT_FIRTINA interrupts in one second ->
 * interrupt released, level poll for the rest of the run.
 */
struct kk_nvt_ham {
	u32 ms;
	u16 sira;
	u8 kaynak;		/* 1 = interrupt, 2 = level poll */
	u8 parmak;		/* decoded fingers down */
	u8 veri[KK_NVT_DOKUN_LEN];
};

static irqreturn_t kk_nvt_kesme_isr(int irq, void *v)
{
	struct kk_nvt *k = v;

	disable_irq_nosync(irq);		/* 4.9 ts_irq_handler */
	atomic_inc(&k->d_kesme);
	WRITE_ONCE(k->d_bekleyen, 1);
	wake_up(&k->d_kuyruk);
	return IRQ_HANDLED;
}

static void kk_nvt_aog_goruntu(struct kk_nvt *k, char *b, size_t m)
{
	scnprintf(b, m, "dir=%02x is=%02x ibe=%02x iev=%02x ie=%02x", readl(k->aog + KK_NVT_GPIODIR) & 0xff,
		  readl(k->aog + 0x404) & 0xff, readl(k->aog + 0x408) & 0xff, readl(k->aog + 0x40c) & 0xff,
		  readl(k->aog + 0x410) & 0xff);
}

/* request pin 2 + its interrupt; on failure the thread level-polls */
static void kk_nvt_kesme_al(struct kk_nvt *k)
{
	struct gpio_desc *g;
	int irq, e;

	kk_nvt_aog_goruntu(k, k->d_aog_once, sizeof(k->d_aog_once));
	g = fwnode_gpiod_get_index(of_fwnode_handle(k->dev->of_node), "karakutu,tp-irq", 0, GPIOD_IN, "kk-nvt-irq");
	if (IS_ERR(g)) {
		k->d_kesme_hata = (int)PTR_ERR(g);
		return;
	}
	irq = gpiod_to_irq(g);
	if (irq < 0) {
		gpiod_put(g);
		k->d_kesme_hata = irq;
		return;
	}
	e = request_irq(irq, kk_nvt_kesme_isr, IRQF_TRIGGER_FALLING, "kk-nvt-dokun", k);
	if (e) {
		gpiod_put(g);
		k->d_kesme_hata = e;
		return;
	}
	k->d_gpio = g;
	k->d_irq = irq;
}

static void kk_nvt_kesme_birak(struct kk_nvt *k)
{
	if (k->d_irq > 0) {
		free_irq(k->d_irq, k);
		k->d_irq = 0;
	}
	if (k->d_gpio) {
		gpiod_put(k->d_gpio);
		k->d_gpio = NULL;
	}
	kk_nvt_aog_goruntu(k, k->d_aog_sonra, sizeof(k->d_aog_sonra));
}

/* G115 B13: report the state after a change (inen/kalkan masks); caller holds k->kilit */
static void kk_nvt_girdi_rapor(struct kk_nvt *k, unsigned int inen, unsigned int kalkan)
{
	struct input_dev *in = k->g_in;
	unsigned int s;

	k->g_inen += hweight32(inen);
	k->g_toplam += hweight32(inen);
	k->g_kalkan += hweight32(kalkan);
	if (!in)
		return;
	for (s = 0; s < KK_NVT_PARMAK; s++) {
		if (k->g.maske & BIT(s)) {
			input_mt_slot(in, s);
			input_mt_report_slot_state(in, MT_TOOL_FINGER, true);
			input_report_abs(in, ABS_MT_POSITION_X, k->g.x[s]);
			input_report_abs(in, ABS_MT_POSITION_Y, k->g.y[s]);
		} else if (kalkan & BIT(s)) {
			input_mt_slot(in, s);
			input_mt_report_slot_inactive(in);
		}
	}
	input_mt_sync_frame(in);	/* BTN_TOUCH + ABS_X/Y (INPUT_MT_DIRECT) */
	input_sync(in);
}

static void kk_nvt_girdi_birak(struct kk_nvt *k)
{
	unsigned int m = k->g.maske;

	k->g.maske = 0;
	if (m)
		kk_nvt_girdi_rapor(k, 0, m);
}

/* one 4.9 point read; caller holds k->kilit */
static void kk_nvt_dokun_oku(struct kk_nvt *k, u64 t0, u8 kaynak)
{
	unsigned char tx[1 + KK_NVT_DOKUN_LEN];
	struct kk_nvt_parmak p[KK_NVT_PARMAK];
	int e, n, kalkan;

	k->kayitsiz = true;
	k->zaman49 = true;
	kk_nvt_okuma_istek(tx, KK_NVT_EV_OLAY, KK_NVT_DOKUN_LEN);
	e = kk_nvt_cerceve(k, "oku 0x00 (153)", tx, 1 + KK_NVT_DOKUN_LEN, 1);
	k->kayitsiz = false;
	k->zaman49 = false;
	if (e) {
		k->d_hata++;
		return;
	}
	k->d_okuma++;
	n = kk_nvt_nokta_coz(k->rx_son + 1, KK_NVT_DOKUN_LEN, p, KK_NVT_PARMAK, &kalkan);
	k->d_kalkan += kalkan;
	{	/* G115 B13 */
		unsigned int inen, up, once = k->g.maske;

		inen = kk_nvt_gdurum_kare(&k->g, p, n, (unsigned int)(ktime_get_ns() / 1000000), &up);
		if (inen || up || once || k->g.maske)
			kk_nvt_girdi_rapor(k, inen, up);
	}
	if (k->d_ham) {
		struct kk_nvt_ham *h = &k->d_ham[k->d_ham_n % KK_NVT_HAM_KAP];

		h->ms = (u32)((ktime_get_ns() - t0) / 1000000);
		h->sira = (u16)k->d_ham_n;
		h->kaynak = kaynak;
		h->parmak = (u8)n;
		memcpy(h->veri, k->rx_son + 1, KK_NVT_DOKUN_LEN);
		k->d_ham_n++;
	}
	if (n || kalkan) {
		unsigned int i = k->d_n++ % ARRAY_SIZE(k->d_kayit);

		k->d_olay++;
		k->d_kayit[i].ms = (unsigned int)((ktime_get_ns() - t0) / 1000000);
		k->d_kayit[i].n = (unsigned char)n;
		memcpy(k->d_kayit[i].p, p, sizeof(k->d_kayit[i].p));
	}
}

static int kk_nvt_dokun_is(void *v)
{
	struct kk_nvt *k = v;
	unsigned char b3[3];
	u64 t0 = ktime_get_ns();
	unsigned long pencere = jiffies + HZ;
	int e, pencere_kesme = 0;

	mutex_lock(&k->kilit);
	k->kayitsiz = true;
	k->zaman49 = true;
	kk_nvt_cerceve_sayfa(b3, KK_NVT_EVENT_BUF | KK_NVT_EV_OLAY);
	e = kk_nvt_cerceve(k, "set_page EVENT", b3, 3, 0);
	k->kayitsiz = false;
	k->zaman49 = false;
	mutex_unlock(&k->kilit);
	if (!e)
		kk_nvt_kesme_al(k);
	while (!e && !kthread_should_stop() && (k->d_surekli || time_before(jiffies, k->dokun_son))) {
		bool kesme;
		unsigned int z, bek;

		/* G116: finger down (or no interrupt) -> 20 ms; otherwise only the interrupt, 1 s safety poll */
		bek = (k->g.maske || k->d_irq <= 0) ? KK_NVT_DOKUN_MS : KK_NVT_GUVEN_MS;
		wait_event_idle_timeout(k->d_kuyruk, READ_ONCE(k->d_bekleyen) || kthread_should_stop(),
					msecs_to_jiffies(bek));
		if (kthread_should_stop())
			break;
		kesme = READ_ONCE(k->d_bekleyen);
		if (!kesme && k->g.maske) {	/* G116: not seen for >= 40 ms -> lift */
			mutex_lock(&k->kilit);
			z = kk_nvt_gdurum_zaman(&k->g, (unsigned int)(ktime_get_ns() / 1000000));
			if (z) {
				k->g_zaman += hweight32(z);
				kk_nvt_girdi_rapor(k, 0, z);
			}
			mutex_unlock(&k->kilit);
		}
		if (kesme) {
			WRITE_ONCE(k->d_bekleyen, 0);
			pencere_kesme++;
		} else {	/* timeout: read only if the line is low (missed edge / no interrupt) */
			k->d_yokla++;
			if ((readl(k->aog + kk_nvt_data_ofs(KK_NVT_IRQ_PIN)) >> KK_NVT_IRQ_PIN) & 1)
				goto pencere;
			k->d_dusuk++;
		}
		mutex_lock(&k->kilit);
		if (!k->bitti)
			kk_nvt_dokun_oku(k, t0, kesme ? 1 : 2);
		mutex_unlock(&k->kilit);
		if (kesme)
			enable_irq(k->d_irq);	/* 4.9: after the bottom half */
pencere:
		if (time_after_eq(jiffies, pencere)) {
			if (pencere_kesme > KK_NVT_FIRTINA && k->d_irq > 0) {
				k->d_firtina = pencere_kesme;
				kk_nvt_kesme_birak(k);
				atomic_set(&k->d_kesme, 0);
			}
			pencere_kesme = 0;
			pencere = jiffies + HZ;
		}
	}
	kk_nvt_kesme_birak(k);
	mutex_lock(&k->kilit);
	kk_nvt_girdi_birak(k);		/* G115 B13: no finger stays down after the run */
	k->d_sure_ms = (unsigned int)((ktime_get_ns() - t0) / 1000000);
	k->dokun_is = NULL;
	mutex_unlock(&k->kilit);
	return 0;
}

static void kk_nvt_dokun_durdur(struct kk_nvt *k)
{
	struct task_struct *t;

	mutex_lock(&k->kilit);
	t = k->dokun_is;
	if (t)
		get_task_struct(t);
	mutex_unlock(&k->kilit);
	if (t) {
		kthread_stop(t);
		put_task_struct(t);
	}
}

/* counters reset + thread created (not woken); sn = 0 -> no deadline (B13). Caller holds k->kilit. */
static struct task_struct *kk_nvt_dokun_hazirla(struct kk_nvt *k, unsigned int sn)
{
	struct task_struct *t;

	if (!k->d_ham)
		k->d_ham = vzalloc(array_size(KK_NVT_HAM_KAP, sizeof(*k->d_ham)));
	k->d_surekli = !sn;
	k->dokun_son = jiffies + (unsigned long)sn * HZ;
	k->d_yokla = k->d_dusuk = k->d_okuma = k->d_olay = k->d_kalkan = k->d_n = k->d_hata = 0;
	k->d_ham_n = k->d_firtina = k->d_sure_ms = 0;
	k->d_kesme_hata = 0;
	k->d_aog_once[0] = k->d_aog_sonra[0] = 0;
	memset(&k->g, 0, sizeof(k->g));
	k->g_inen = k->g_kalkan = k->g_zaman = 0;
	atomic_set(&k->d_kesme, 0);
	WRITE_ONCE(k->d_bekleyen, 0);
	t = kthread_create(kk_nvt_dokun_is, k, "kk-nvt-dokun");
	if (!IS_ERR(t))
		k->dokun_is = t;
	return t;
}

static bool kk_nvt_aog_hazir(struct kk_nvt *k)
{
	return kk_nvt_saat_acik(readl(k->sc + KK_NVT_SC_CLKEN0), readl(k->sc + KK_NVT_SC_STAT0), KK_NVT_SC_AOGPIO4_BIT) &&
	       kk_nvt_pl061_mi(readl(k->aog + 0xfe0), readl(k->aog + 0xfe4), readl(k->aog + 0xff0), readl(k->aog + 0xff4),
			       readl(k->aog + 0xff8), readl(k->aog + 0xffc));
}

static ssize_t dokun_store(struct device *d, struct device_attribute *a, const char *buf, size_t cnt)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	struct task_struct *t;
	unsigned int sn;

	if (kstrtouint(buf, 10, &sn) || sn > KK_NVT_DOKUN_MAX_SN)
		return -EINVAL;
	if (!sn) {
		kk_nvt_dokun_durdur(k);
		return cnt;
	}
	mutex_lock(&k->kilit);
	if (k->dokun_is || !k->oturum || k->bitti || k->son_kimlik != 2 || !k->normal_run ||
	    !kk_nvt_saat_acik(readl(k->sc + KK_NVT_SC_CLKEN0), readl(k->sc + KK_NVT_SC_STAT0), KK_NVT_SC_AOGPIO4_BIT) ||
	    !kk_nvt_pl061_mi(readl(k->aog + 0xfe0), readl(k->aog + 0xfe4), readl(k->aog + 0xff0), readl(k->aog + 0xff4),
			     readl(k->aog + 0xff8), readl(k->aog + 0xffc))) {
		mutex_unlock(&k->kilit);
		return -EBUSY;
	}
	t = kk_nvt_dokun_hazirla(k, sn);
	mutex_unlock(&k->kilit);
	if (IS_ERR(t))
		return PTR_ERR(t);
	wake_up_process(t);
	return cnt;
}

static ssize_t dokun_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	unsigned int i, bas;
	int n;

	mutex_lock(&k->kilit);
	n = scnprintf(b, PAGE_SIZE, "dokun calisiyor=%u sure_ms=%u kesme=%d irq=%d kesme_hata=%d firtina=%u yokla=%u dusuk=%u "
		      "okuma=%u olay=%u kalkan=%u hata=%u ham=%u\naog once %s\naog sonra %s\n", !!k->dokun_is, k->d_sure_ms,
		      atomic_read(&k->d_kesme), k->d_irq, k->d_kesme_hata, k->d_firtina, k->d_yokla, k->d_dusuk,
		      k->d_okuma, k->d_olay, k->d_kalkan, k->d_hata, k->d_ham_n, k->d_aog_once, k->d_aog_sonra);
	bas = k->d_n > 60 ? k->d_n - 60 : 0;
	for (i = bas; i < k->d_n && n < PAGE_SIZE - 80; i++) {
		typeof(&k->d_kayit[0]) r = &k->d_kayit[i % ARRAY_SIZE(k->d_kayit)];

		n += scnprintf(b + n, PAGE_SIZE - n, "%u ms n=%u", r->ms, r->n);
		if (r->n)
			n += scnprintf(b + n, PAGE_SIZE - n, " id%u st%u %u,%u", r->p[0].id, r->p[0].durum, r->p[0].x, r->p[0].y);
		if (r->n > 1)
			n += scnprintf(b + n, PAGE_SIZE - n, " id%u st%u %u,%u", r->p[1].id, r->p[1].durum, r->p[1].x, r->p[1].y);
		n += scnprintf(b + n, PAGE_SIZE - n, "\n");
	}
	mutex_unlock(&k->kilit);
	return n;
}
KK_TES DEVICE_ATTR_RW(dokun);

/* G114 B12: raw reads, oldest kept first, sizeof(struct kk_nvt_ham) bytes each (read only) */
static ssize_t dokun_ham_read(struct file *f, struct kobject *ko, struct bin_attribute *a, char *buf, loff_t off,
			      size_t cnt)
{
	struct kk_nvt *k = dev_get_drvdata(kobj_to_dev(ko));
	const size_t r = sizeof(struct kk_nvt_ham);
	size_t say, top, kopya = 0;
	unsigned int ilk;

	mutex_lock(&k->kilit);
	if (!k->d_ham || k->dokun_is) {
		mutex_unlock(&k->kilit);
		return k->d_ham ? -EBUSY : 0;
	}
	say = min_t(size_t, k->d_ham_n, KK_NVT_HAM_KAP);
	ilk = k->d_ham_n > KK_NVT_HAM_KAP ? k->d_ham_n - KK_NVT_HAM_KAP : 0;
	top = say * r;
	while (off < top && kopya < cnt) {
		size_t kayit = (size_t)off / r, ic = (size_t)off % r, m = min(r - ic, cnt - kopya);

		memcpy(buf + kopya, (u8 *)&k->d_ham[(ilk + kayit) % KK_NVT_HAM_KAP] + ic, m);
		kopya += m;
		off += m;
	}
	mutex_unlock(&k->kilit);
	return kopya;
}
KK_TES BIN_ATTR_RO(dokun_ham, 0);

/*
 * G115 B13: repeatable session.
 *  baslat <- 1: per-session state cleared (bitti, trial/bilgi limits, record rings), then session open + the fixed D1
 *    trial (KK_NVT_D1_DIZGE) -> identity at index 2 -> bilgi (NORMAL_RUN + fw info) -> touch thread with no deadline
 *    (4.9 interrupt + 153 B read, input reports). Any failure: geri_al (state found at probe), -EIO.
 *  durdur <- 1: thread stopped (interrupt released, fingers lifted) -> geri_al: PL022 registers, interrupt line
 *    direction, TP pinctrl back; reset low; CS back to the state found; SPI1 gate closed (4.9 novatek_suspend:
 *    nvt_hw_reset_down, pinctrl lowpower, CS low, nt36xxx_ops.c:3507-3515; the 0x11 sleep host command before it is
 *    not sent). The next baslat starts from the same state.
 * Three failed baslat in a row -> refused until reboot.
 */
static void kk_nvt_oturum_sifirla(struct kk_nvt *k)
{
	k->b_yazma_top += k->n_kayit;
	k->oturum = false;
	k->bitti = false;
	k->n_dene = 0;
	k->n_bilgi = 0;
	k->normal_run = false;
	k->son_kimlik = -1;
	k->n_kayit = 0;
	k->n_cerc = 0;
	k->n_son = 0;
	k->sonuclar[0] = 0;
	k->bilgi[0] = 0;
}

static int kk_nvt_baslat_calis(struct kk_nvt *k)
{
	struct kk_nvt_b4 p;
	struct task_struct *t;
	int e;

	if (kk_nvt_b4_ayristir(KK_NVT_D1_DIZGE, &p))
		return -EINVAL;
	kk_nvt_oturum_sifirla(k);
	k->n_dene = 1;
	kk_nvt_sonuc(k, "oturum");
	e = kk_nvt_oturum_ac(k, p.pin, p.ssp == 2);
	if (!e)
		e = kk_nvt_dene(k, &p, true);
	if (!e && k->son_kimlik != 2)
		e = -EIO;
	if (!e && !((readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN)) >> KK_NVT_RST_PIN) & 1))
		e = -EIO;
	if (!e) {
		k->n_bilgi = 1;
		e = kk_nvt_bilgi_calis(k);
	}
	if (!e && !k->normal_run)
		e = -EIO;
	if (!e) {
		t = kk_nvt_dokun_hazirla(k, 0);
		if (IS_ERR(t))
			e = PTR_ERR(t);
		else
			wake_up_process(t);
	}
	if (e) {
		kk_nvt_geri_al(k);
		k->oturum = false;
		k->bitti = true;
		kk_nvt_ek(k, "baslat: hata %d (kimlik=%d normal_run=%u), geri alindi\n", e, k->son_kimlik, k->normal_run);
	}
	return e;
}

static ssize_t baslat_store(struct device *d, struct device_attribute *a, const char *buf, size_t n)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	int e;

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&k->kilit);
	if (k->dokun_is || (k->oturum && !k->bitti) || k->b_ardisik >= 3 || !kk_nvt_aog_hazir(k)) {
		mutex_unlock(&k->kilit);
		return -EBUSY;
	}
	k->b_baslat++;
	e = kk_nvt_baslat_calis(k);
	k->b_son = e;
	if (e) {
		k->b_hata++;
		k->b_ardisik++;
	} else {
		k->b_ardisik = 0;
	}
	mutex_unlock(&k->kilit);
	dev_info(d, "kk: nvt: B13 baslat #%u: %d\n", k->b_baslat, e);
	return e ? e : n;
}
static DEVICE_ATTR_WO(baslat);

static ssize_t durdur_store(struct device *d, struct device_attribute *a, const char *buf, size_t n)
{
	struct kk_nvt *k = dev_get_drvdata(d);

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	kk_nvt_dokun_durdur(k);		/* the thread takes the lock itself */
	mutex_lock(&k->kilit);
	if (k->oturum && !k->bitti) {
		kk_nvt_geri_al(k);
		k->bitti = true;
	}
	k->oturum = false;
	k->b_durdur++;
	mutex_unlock(&k->kilit);
	dev_info(d, "kk: nvt: B13 durdur #%u (yazma=%u)\n", k->b_durdur, k->n_kayit);
	return n;
}
static DEVICE_ATTR_WO(durdur);

static ssize_t b13_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	int n;

	mutex_lock(&k->kilit);
	n = sysfs_emit(b, "baslat=%u durdur=%u hata=%u ardisik=%u son=%d calisiyor=%u oturum=%u kimlik=%d normal_run=%u "
		       "inen=%u kalkan=%u zaman_kalkis=%u maske=%x kesme=%d irq=%d kesme_hata=%d firtina=%u okuma=%u "
		       "hata_okuma=%u yazma=%u yazma_top=%u reset=%u cs=%u input=%s\n",
		       k->b_baslat, k->b_durdur, k->b_hata, k->b_ardisik, k->b_son, !!k->dokun_is, k->oturum && !k->bitti,
		       k->son_kimlik, k->normal_run, k->g_inen, k->g_kalkan, k->g_zaman, k->g.maske,
		       atomic_read(&k->d_kesme), k->d_irq, k->d_kesme_hata, k->d_firtina, k->d_okuma, k->d_hata,
		       k->n_kayit, k->b_yazma_top + k->n_kayit,
		       (readl(k->g5 + kk_nvt_data_ofs(KK_NVT_RST_PIN)) >> KK_NVT_RST_PIN) & 1,
		       !!(readl(k->g1 + kk_nvt_data_ofs(KK_NVT_CS_PIN)) & BIT(KK_NVT_CS_PIN)),
		       k->g_in ? dev_name(&k->g_in->dev) : "yok");
	mutex_unlock(&k->kilit);
	return n;
}
static DEVICE_ATTR_RO(b13);

/* G116: fingers down since boot (read only; kk-idle-bekci keeps the screen awake while it grows) */
static ssize_t dokunma_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);

	return sysfs_emit(b, "%u\n", READ_ONCE(k->g_toplam));
}
static DEVICE_ATTR_RO(dokunma);

/*
 * G112 B10: "zaman" <- "sayfa=<60..2000> ara=<10..500> mesaj=<15..2000> cift=<0|1>" (any subset); timing never
 * below the 4.9 minimum. Also allows "uzun" to run again (one sweep step per write). Reading shows the values.
 */
static ssize_t zaman_store(struct device *d, struct device_attribute *a, const char *buf, size_t cnt)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	char s[96], *p, *t;
	unsigned int v, sa, ar, me, ci;

	if (cnt >= sizeof(s))
		return -EINVAL;
	memcpy(s, buf, cnt);
	s[cnt] = 0;
	mutex_lock(&k->kilit);
	sa = k->z_sayfa;
	ar = k->z_ara;
	me = k->z_mesaj;
	ci = k->z_cift;
	p = s;
	while ((t = strsep(&p, " \n\t"))) {
		if (!*t)
			continue;
		if (!strncmp(t, "sayfa=", 6) && !kstrtouint(t + 6, 10, &v) && v >= KK_NVT_49_SAYFA_US && v <= 2000)
			sa = v;
		else if (!strncmp(t, "ara=", 4) && !kstrtouint(t + 4, 10, &v) && v >= KK_NVT_49_ARA_US && v <= 500)
			ar = v;
		else if (!strncmp(t, "mesaj=", 6) && !kstrtouint(t + 6, 10, &v) && v >= KK_NVT_49_MESAJ_US && v <= 2000)
			me = v;
		else if (!strncmp(t, "cift=", 5) && !kstrtouint(t + 5, 10, &v) && v <= 1)
			ci = v;
		else {
			mutex_unlock(&k->kilit);
			return -EINVAL;
		}
	}
	k->z_sayfa = sa;
	k->z_ara = ar;
	k->z_mesaj = me;
	k->z_cift = ci;
	k->n_uzun = 0;
	k->uzun[0] = 0;
	mutex_unlock(&k->kilit);
	return cnt;
}

static ssize_t zaman_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);

	return scnprintf(b, PAGE_SIZE, "sayfa=%u ara=%u mesaj=%u cift=%u\n", k->z_sayfa, k->z_ara, k->z_mesaj, k->z_cift);
}
KK_TES DEVICE_ATTR_RW(zaman);

/*
 * G113 B11: "oku" <- "ofs=<0..127> n=<1..64> sp=<0|1> kez=<1..8>": optional set_page EVENT_BUF, then kez reads of
 * (1 + n) at ofs, raw RX appended to "oku" (read side). Only set_page + reads (diagnostic for the read pointer).
 */
static ssize_t oku_store(struct device *d, struct device_attribute *a, const char *buf, size_t cnt)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	unsigned char b3[3], tx[KK_NVT_CERC_LEN];
	unsigned int ofs = 0x78, nn = 16, sp = 1, kez = 1, v, i, j, n;
	char s[96], *p, *t;
	int e = 0;

	if (cnt >= sizeof(s))
		return -EINVAL;
	memcpy(s, buf, cnt);
	s[cnt] = 0;
	p = s;
	while ((t = strsep(&p, " \n\t"))) {
		if (!*t)
			continue;
		if (!strncmp(t, "ofs=", 4) && !kstrtouint(t + 4, 0, &v) && v <= 127)
			ofs = v;
		else if (!strncmp(t, "n=", 2) && !kstrtouint(t + 2, 10, &v) && v >= 1 && v <= KK_NVT_UZUN_LEN)
			nn = v;
		else if (!strncmp(t, "sp=", 3) && !kstrtouint(t + 3, 10, &v) && v <= 1)
			sp = v;
		else if (!strncmp(t, "kez=", 4) && !kstrtouint(t + 4, 10, &v) && v >= 1 && v <= 8)
			kez = v;
		else
			return -EINVAL;
	}
	mutex_lock(&k->kilit);
	if (!k->oturum || k->bitti || k->son_kimlik != 2 || !k->normal_run) {
		mutex_unlock(&k->kilit);
		return -EBUSY;
	}
	n = strnlen(k->okumalar, sizeof(k->okumalar));
	k->kayitsiz = true;
	k->zaman49 = true;
	if (sp) {
		kk_nvt_cerceve_sayfa(b3, KK_NVT_EVENT_BUF | ofs);
		e = kk_nvt_cerceve(k, "set_page EVENT", b3, 3, 0);
	}
	for (i = 0; !e && i < kez; i++) {
		kk_nvt_okuma_istek(tx, ofs, nn);
		e = kk_nvt_cerceve(k, "oku", tx, 1 + nn, 1);
		if (e)
			break;
		n = kk_nvt_metin(k->okumalar, sizeof(k->okumalar), n, "%02x/%u%s#%u:", ofs, nn, sp ? "+sp" : "", i);
		for (j = 0; j < 1 + nn; j++)
			n = kk_nvt_metin(k->okumalar, sizeof(k->okumalar), n, " %02x", k->rx_son[j]);
		n = kk_nvt_metin(k->okumalar, sizeof(k->okumalar), n, "\n");
	}
	k->kayitsiz = false;
	k->zaman49 = false;
	if (e) {
		kk_nvt_geri_al(k);
		k->bitti = true;
		kk_nvt_ek(k, "oku: oturum kapandi (hata %d), geri alindi\n", e);
	}
	mutex_unlock(&k->kilit);
	return cnt;
}

static ssize_t oku_show(struct device *d, struct device_attribute *a, char *b)
{
	struct kk_nvt *k = dev_get_drvdata(d);
	ssize_t n;

	mutex_lock(&k->kilit);
	n = scnprintf(b, PAGE_SIZE, "%s", k->okumalar[0] ? k->okumalar : "okuma yok\n");
	k->okumalar[0] = 0;			/* read-and-clear (log of this tool only) */
	mutex_unlock(&k->kilit);
	return n;
}
KK_TES DEVICE_ATTR_RW(oku);

static struct attribute *kk_nvt_attrs[] = {
	&dev_attr_durum.attr, &dev_attr_baslat.attr, &dev_attr_durdur.attr, &dev_attr_b13.attr, &dev_attr_dokunma.attr,
#ifdef CONFIG_KK_NVT_TESHIS
	&dev_attr_ilk.attr, &dev_attr_dene.attr, &dev_attr_sonuclar.attr, &dev_attr_bitir.attr,
	&dev_attr_yazmalar.attr, &dev_attr_yazmalar2.attr, &dev_attr_yazmalar3.attr, &dev_attr_yazmalar4.attr,
	&dev_attr_yazmalar5.attr, &dev_attr_cerceveler.attr, &dev_attr_cerceveler2.attr, &dev_attr_cerceveler3.attr,
	&dev_attr_bilgi.attr, &dev_attr_irq.attr, &dev_attr_uzun.attr, &dev_attr_komut.attr, &dev_attr_dokun.attr,
	&dev_attr_zaman.attr, &dev_attr_oku.attr,
#endif
	NULL,
};
#ifdef CONFIG_KK_NVT_TESHIS
static struct bin_attribute *kk_nvt_bin_attrs[] = { &bin_attr_dokun_ham, NULL };
static const struct attribute_group kk_nvt_group = { .attrs = kk_nvt_attrs, .bin_attrs = kk_nvt_bin_attrs };
#else
static const struct attribute_group kk_nvt_group = { .attrs = kk_nvt_attrs };
#endif
__ATTRIBUTE_GROUPS(kk_nvt);

static void __iomem *kk_nvt_esle(struct platform_device *p, const char *ad, unsigned int *fiz)
{
	struct resource *r = platform_get_resource_byname(p, IORESOURCE_MEM, ad);

	if (!r)
		return NULL;
	*fiz = (unsigned int)r->start;
	/* no request_mem_region: CRG/pad blocks are shared read areas, gpio5 is also read by the display driver */
	return devm_ioremap(&p->dev, r->start, resource_size(r));
}

static int kk_nvt_probe(struct platform_device *p)
{
	struct device *dev = &p->dev;
	struct kk_nvt *k;

	k = devm_kzalloc(dev, sizeof(*k), GFP_KERNEL);
	if (!k)
		return -ENOMEM;
	k->dev = dev;
	mutex_init(&k->kilit);
	init_waitqueue_head(&k->d_kuyruk);	/* G114 B12 */
	k->hedef_hz = 1000000;
	k->trim = -1;
	k->son_kimlik = -1;
	k->z_sayfa = KK_NVT_49_SAYFA_US;	/* G112 B10 */
	k->z_ara = KK_NVT_49_ARA_US;
	k->z_mesaj = KK_NVT_49_MESAJ_US;
	of_property_read_u32(dev->of_node, "karakutu,spi-hedef-hz", &k->hedef_hz);
	of_property_read_u32(dev->of_node, "karakutu,sspclk-hz", &k->sspclk_dt);
	k->crg = kk_nvt_esle(p, "crg", &k->f_crg);
	k->spi = kk_nvt_esle(p, "spi", &k->f_spi);
	k->g1 = kk_nvt_esle(p, "gpio1", &k->f_g1);
	k->g5 = kk_nvt_esle(p, "gpio5", &k->f_g5);
	k->pmx = kk_nvt_esle(p, "pmx", &k->f_pmx);
	k->cfg = kk_nvt_esle(p, "cfg", &k->f_cfg);
	k->sc = kk_nvt_esle(p, "sctrl", &k->f_sc);
	k->aog = kk_nvt_esle(p, "aogpio", &k->f_aog);
	k->aoioc = kk_nvt_esle(p, "aoioc", &k->f_aoioc);
	if (!k->crg || !k->spi || !k->g1 || !k->g5 || !k->pmx || !k->cfg || !k->sc || !k->aog || !k->aoioc)
		return dev_err_probe(dev, -ENODEV, "kk: nvt: reg eksik\n");
	platform_set_drvdata(p, k);
	/* G115 B13: input device (protocol B, 0-1079 x 0-2309, BTN_TOUCH); failure leaves the driver without it */
	k->g_in = devm_input_allocate_device(dev);
	if (k->g_in) {
		k->g_in->name = "kk-nvt-dokun";
		k->g_in->phys = "kk-nvt/input0";
		k->g_in->id.bustype = BUS_SPI;
		input_set_abs_params(k->g_in, ABS_MT_POSITION_X, 0, KK_NVT_EKRAN_X, 0, 0);
		input_set_abs_params(k->g_in, ABS_MT_POSITION_Y, 0, KK_NVT_EKRAN_Y, 0, 0);
		if (input_mt_init_slots(k->g_in, KK_NVT_PARMAK, INPUT_MT_DIRECT) || input_register_device(k->g_in)) {
			dev_warn(dev, "kk: nvt: input aygiti kaydedilemedi\n");
			k->g_in = NULL;
		}
	}
	/* G108 B4: the starting state is only read here; no write, no reset/CS/SPI traffic */
	kk_nvt_ilk_oku(k);
#ifdef CONFIG_KK_NVT_TESHIS
	dev_info(dev, "kk: nvt: probe (sysfs: durum baslat durdur b13 dokunma; teshis: ilk dene sonuclar bitir yazmalar1-5 cerceveler1-3 bilgi irq uzun komut dokun zaman oku dokun_ham; input %s)\n%s",
		 k->g_in ? "kk-nvt-dokun" : "yok", k->ilk);
#else
	dev_info(dev, "kk: nvt: probe (sysfs: durum baslat durdur b13 dokunma; input %s)\n%s",
		 k->g_in ? "kk-nvt-dokun" : "yok", k->ilk);
#endif
	return 0;
}

static const struct of_device_id kk_nvt_of[] = {
	{ .compatible = "karakutu,nvt-k3a" },
	{ }
};

static struct platform_driver kk_nvt_surucu = {
	.probe = kk_nvt_probe,
	.driver = {
		.name = "kk-nvt",
		.of_match_table = kk_nvt_of,
		.dev_groups = kk_nvt_groups,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(kk_nvt_surucu);
