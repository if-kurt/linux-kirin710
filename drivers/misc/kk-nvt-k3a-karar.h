/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G99 (Ekran-3a): pure helpers for the thin Novatek NT36xxx identity reader kk-nvt-k3a.
 * Kernel-independent so the user-space unit test compiles the same code.
 *
 * Wire formats follow the 4.9 vendor driver (drivers/devkit/tpkit/panel/novatek/nt36xxx_ops.c):
 *   set page   {0xFF, (addr >> 15) & 0xFF, (addr >> 7) & 0xFF}            (nvt_set_page, SPI branch)
 *   write      {(addr & 0x7F) | 0x80, data}                               (nvt_write_addr + SPI_WRITE_MASK)
 *   read       {addr & 0x7F, 0 x 7} on MOSI; data starts at MISO byte 2   (spi_read: DUMMY_BYTES 1, RX_DATA_START 2)
 */
#ifndef KK_NVT_K3A_KARAR_H
#define KK_NVT_K3A_KARAR_H

/* ---- PERI CRG (fff35000), hi3xxx-clkgate: enable +0x0, disable +0x4, clock status +0x8, final status +0xC ---- */
#define KK_NVT_CRG_SPI1_EN	0x20	/* PEREN2: clk_spi1 / pclk_spi1, mask 0x200 (bit 9) */
#define KK_NVT_CRG_SPI1_DIS	0x24
#define KK_NVT_CRG_SPI1_ST	0x28
#define KK_NVT_CRG_SPI1_ACK	0x2c
#define KK_NVT_CRG_SPI1_BIT	9
#define KK_NVT_CRG_G1_ST	0x18	/* PERCLKEN1: pclk_gpio1 (bit 1), pclk_gpio5 (bit 5); enable reg is +0x10 */
#define KK_NVT_CRG_G1_ACK	0x1c
#define KK_NVT_CRG_G1_BIT	1
#define KK_NVT_CRG_G5_BIT	5
#define KK_NVT_CRG_SPIMUX	0xac	/* clkmux_spi, hiword, bit 8: 0 = clkin_sys (19.2 MHz), 1 = clkdiv_spi */
#define KK_NVT_CRG_SPIDIV	0xc4	/* clkdiv_spi, hiword, [15:12] */
#define KK_NVT_CRG_SPIGT	0xf4	/* clkgt_spi gate (always_on), bit 13; read only */
#define KK_NVT_CLKIN_SYS_HZ	19200000u

/* ---- PL061 (gpio1 = CS bank, gpio5 = reset bank) ---- */
#define KK_NVT_GPIODIR		0x400
#define KK_NVT_CS_PIN		2	/* gpio1.2 = GPIO10 */
#define KK_NVT_RST_PIN		0	/* gpio5.0 = GPIO40 */

/* ---- PL022 ---- */
#define KK_NVT_SSP_CR0		0x00
#define KK_NVT_SSP_CR1		0x04
#define KK_NVT_SSP_DR		0x08
#define KK_NVT_SSP_SR		0x0c
#define KK_NVT_SSP_CPSR		0x10
#define KK_NVT_SSP_ICR		0x20
#define KK_NVT_SSP_SR_TFE	0x01
#define KK_NVT_SSP_SR_TNF	0x02
#define KK_NVT_SSP_SR_RNE	0x04
#define KK_NVT_SSP_SR_BSY	0x10
#define KK_NVT_SSP_CR1_SSE	0x02
#define KK_NVT_SSP_PID0		0xfe0
#define KK_NVT_SSP_PID1		0xfe4
#define KK_NVT_SSP_CID0		0xff0
#define KK_NVT_SSP_CID1		0xff4
#define KK_NVT_SSP_CID2		0xff8
#define KK_NVT_SSP_CID3		0xffc

/* ---- pad mux / pad config (e896c000 / e896c800), 4.9 gpio007..010 ---- */
#define KK_NVT_PMX_CLK		0x708	/* SPI1 CLK  (func 1) */
#define KK_NVT_PMX_DI		0x70c	/* SPI1 DI   (func 1) */
#define KK_NVT_PMX_DO		0x710	/* SPI1 DO   (func 1) */
#define KK_NVT_PMX_CS		0x714	/* gpio10 = software CS (func 0, GPIO) */
#define KK_NVT_CFG_MASK		0xf3	/* pull b0/b1, drive [6:4], slew b7 */
#define KK_NVT_CFG_FUNC		0x40	/* 4.9 *_cfg_func: pulls off, drive 0x40, slew 0 */

/* ---- NVT chip ---- */
#define KK_NVT_SWRST_ADDR	0x03f0feu
#define KK_NVT_SWRST_VAL	0x69
#define KK_NVT_ID_ADDR_PAGE	0x1f600u
#define KK_NVT_ID_REG		0x4e
#define KK_NVT_ID_LEN		6
#define KK_NVT_RD_LEN		8	/* address byte + 1 dummy + 6 id bytes */
#define KK_NVT_RST_BEKLE_MS	40	/* G105 B1: reset release -> first frame (was 5, 4.9 nvt_kit_hw_reset) */
#define KK_NVT_CS_SETUP_NS	10	/* DT cs_reset_low_delay */
#define KK_NVT_CS_HOLD_NS	200	/* DT cs_reset_high_delay */

/* A block is touched only when BOTH the gate status and the clock acknowledge bit are set. */
static inline int kk_nvt_saat_acik(unsigned int st, unsigned int ack, unsigned int bit)
{
	if (bit > 31)
		return 0;
	return ((st >> bit) & 1) && ((ack >> bit) & 1);
}

/* PL061 data register through the address mask: only this pin's bit */
static inline unsigned int kk_nvt_data_ofs(unsigned int pin)
{
	return (1u << pin) << 2;
}

/* nvt_set_page, SPI branch: 3 bytes */
static inline void kk_nvt_cerceve_sayfa(unsigned char b[3], unsigned int addr)
{
	b[0] = 0xff;
	b[1] = (addr >> 15) & 0xff;
	b[2] = (addr >> 7) & 0xff;
}

/* nvt_write_addr second frame: 2 bytes (write bit set) */
static inline void kk_nvt_cerceve_yaz(unsigned char b[2], unsigned int addr, unsigned int val)
{
	b[0] = (addr & 0x7f) | 0x80;
	b[1] = val & 0xff;
}

/* identity read request: MOSI 8 bytes, 0x4E then zeros */
static inline void kk_nvt_cerceve_oku(unsigned char b[KK_NVT_RD_LEN], unsigned int reg)
{
	unsigned int i;

	b[0] = reg & 0x7f;
	for (i = 1; i < KK_NVT_RD_LEN; i++)
		b[i] = 0;
}

/* identity bytes from the 8 MISO bytes: byte 0 = address phase, byte 1 = dummy, bytes 2..7 = id[0..5] */
static inline void kk_nvt_kimlik_al(const unsigned char rx[KK_NVT_RD_LEN], unsigned char id[KK_NVT_ID_LEN])
{
	unsigned int i;

	for (i = 0; i < KK_NVT_ID_LEN; i++)
		id[i] = rx[2 + i];
}

/* 4.9 trim_id_table (nt36xxx_mem_map.h:226-): id, mask (1 = byte compared), memory-map family */
struct kk_nvt_trim {
	unsigned char id[KK_NVT_ID_LEN];
	unsigned char mask[KK_NVT_ID_LEN];
	const char *aile;
};

#define KK_NVT_TRIM_N 17
static const struct kk_nvt_trim kk_nvt_trim_tablo[KK_NVT_TRIM_N] = {
	{ { 0x0A, 0xFF, 0xFF, 0x72, 0x65, 0x03 }, { 1, 0, 0, 1, 1, 1 }, "NT36672A" },
	{ { 0x0A, 0xFF, 0xFF, 0x72, 0x66, 0x03 }, { 1, 0, 0, 1, 1, 1 }, "NT36672A" },
	{ { 0x0A, 0xFF, 0xFF, 0x82, 0x66, 0x03 }, { 1, 0, 0, 1, 1, 1 }, "NT36672A" },
	{ { 0x0A, 0xFF, 0xFF, 0x70, 0x66, 0x03 }, { 1, 0, 0, 1, 1, 1 }, "NT36672A" },
	{ { 0x0B, 0xFF, 0xFF, 0x70, 0x66, 0x03 }, { 1, 0, 0, 1, 1, 1 }, "NT36672A" },
	{ { 0x0A, 0xFF, 0xFF, 0x72, 0x67, 0x03 }, { 1, 0, 0, 1, 1, 1 }, "NT36672A" },
	{ { 0x55, 0x00, 0xFF, 0x00, 0x00, 0x00 }, { 1, 1, 0, 1, 1, 1 }, "NT36772" },
	{ { 0x55, 0x72, 0xFF, 0x00, 0x00, 0x00 }, { 1, 1, 0, 1, 1, 1 }, "NT36772" },
	{ { 0xAA, 0x00, 0xFF, 0x00, 0x00, 0x00 }, { 1, 1, 0, 1, 1, 1 }, "NT36772" },
	{ { 0xAA, 0x72, 0xFF, 0x00, 0x00, 0x00 }, { 1, 1, 0, 1, 1, 1 }, "NT36772" },
	{ { 0xFF, 0xFF, 0xFF, 0x72, 0x67, 0x03 }, { 0, 0, 0, 1, 1, 1 }, "NT36772" },
	{ { 0xFF, 0xFF, 0xFF, 0x70, 0x66, 0x03 }, { 0, 0, 0, 1, 1, 1 }, "NT36772" },
	{ { 0xFF, 0xFF, 0xFF, 0x70, 0x67, 0x03 }, { 0, 0, 0, 1, 1, 1 }, "NT36772" },
	{ { 0xFF, 0xFF, 0xFF, 0x72, 0x66, 0x03 }, { 0, 0, 0, 1, 1, 1 }, "NT36772" },
	{ { 0xFF, 0xFF, 0xFF, 0x25, 0x65, 0x03 }, { 0, 0, 0, 1, 1, 1 }, "NT36525" },
	{ { 0xFF, 0xFF, 0xFF, 0x70, 0x68, 0x03 }, { 0, 0, 0, 1, 1, 1 }, "NT36870" },
	{ { 0xFF, 0xFF, 0xFF, 0x76, 0x66, 0x03 }, { 0, 0, 0, 1, 1, 1 }, "NT36676F" },
};

/* First matching table index (4.9 order), or -1 */
static inline int kk_nvt_trim_esle(const unsigned char id[KK_NVT_ID_LEN])
{
	int l;
	unsigned int i;

	for (l = 0; l < KK_NVT_TRIM_N; l++) {
		for (i = 0; i < KK_NVT_ID_LEN; i++)
			if (kk_nvt_trim_tablo[l].mask[i] && id[i] != kk_nvt_trim_tablo[l].id[i])
				break;
		if (i == KK_NVT_ID_LEN)
			return l;
	}
	return -1;
}

/*
 * SSPCLK source: clkmux_spi bit 8 = 0 selects clkin_sys (19.2 MHz, known); 1 selects clkdiv_spi whose input
 * rate is not derivable here, so the DT-provided value (0 = unknown) is returned.
 */
static inline unsigned int kk_nvt_sspclk(unsigned int mux_reg, unsigned int dt_hz)
{
	return ((mux_reg >> 8) & 1) ? dt_hz : KK_NVT_CLKIN_SYS_HZ;
}

/*
 * PL022 divisors for the highest rate not above 'hedef': rate = sspclk / (cps * (1 + scr)), cps even 2..254,
 * scr 0..255. Returns the resulting rate, 0 when impossible.
 */
static inline unsigned int kk_nvt_bolen(unsigned int sspclk, unsigned int hedef, unsigned int *cps, unsigned int *scr)
{
	unsigned int c, s, r, best = 0;

	if (!sspclk || !hedef)
		return 0;
	for (c = 2; c <= 254; c += 2) {
		s = (sspclk + c * hedef - 1) / (c * hedef);	/* ceil(sspclk / (c * hedef)) = 1 + scr */
		if (s < 1)
			s = 1;
		if (s > 256)
			continue;
		r = sspclk / (c * s);
		if (r <= hedef && r > best) {
			best = r;
			*cps = c;
			*scr = s - 1;
		}
	}
	return best;
}

/*
 * G105 B2: the 4.9 boot probed the Synaptics TCM driver first on the same SPI device (ts_kit, CS gpio1.2):
 * syna_tcm_gpio_reset = reset output 1 (no low pulse) + mdelay(1) (synaptics_tcm_core.c:1725-1745), then
 * syna_tcm_comm_check -> rmi_read(PDT_START_ADDR 0x00e9, 6) at SPI mode 3 (DT synaptics,spi-mode = 3),
 * SPI_MAX_SPEED_RMI_READ 100 kHz, one CS frame of two transfers: TX 0x80|0x00, 0xe9 then 6 x 0xff
 * (synaptics_tcm_core.c:552-590, :2402-2416, :3462-3479); kmsg uboot = ff 00 ff ff 0a 00 -> F$35 missing ->
 * NVT probe: pinctrl default, nvt_kit_hw_reset SPI branch = output 1 + mdelay(5) (nt36xxx_ops.c:766-783),
 * SPI mode 0 (:2752-2754), then the identity sequence.
 */
#define KK_NVT_SYNA_HZ		100000u
#define KK_NVT_SYNA_ONCE_MS	1	/* syna_tcm_gpio_reset mdelay(1) */
#define KK_NVT_SYNA_SONRA_MS	5	/* nvt_kit_hw_reset mdelay(5) */
#define KK_NVT_SYNA_LEN		8
static inline void kk_nvt_syna_cerceve(unsigned char b[KK_NVT_SYNA_LEN])
{
	unsigned int i;

	b[0] = 0x80;	/* (PDT_START_ADDR >> 8) | 0x80 */
	b[1] = 0xe9;	/* PDT_START_ADDR & 0xff */
	for (i = 2; i < KK_NVT_SYNA_LEN; i++)
		b[i] = 0xff;
}

/* CR0 for SPI mode 3 (SPO = SPH = 1), 8 bit Motorola */
static inline unsigned int kk_nvt_cr0_kip3(unsigned int scr)
{
	return 0xc7u | ((scr & 0xffu) << 8);
}

/* CR0: DSS = 8 bit (7), Motorola frame, SPI mode 0 (SPO = SPH = 0), serial clock rate scr */
static inline unsigned int kk_nvt_cr0(unsigned int scr)
{
	return 0x7u | ((scr & 0xffu) << 8);
}

/* PL022 PrimeCell ID check (part 0x022; cell id 0xB105F00D). Returns 1 when it looks like a PL022. */
static inline int kk_nvt_pl022_mi(unsigned int p0, unsigned int p1, unsigned int c0, unsigned int c1,
				  unsigned int c2, unsigned int c3)
{
	return (p0 & 0xff) == 0x22 && (p1 & 0x0f) == 0x00 && (c0 & 0xff) == 0x0d && (c1 & 0xff) == 0xf0 &&
	       (c2 & 0xff) == 0x05 && (c3 & 0xff) == 0xb1;
}

/*
 * G104 (plan): controller state as 4.9 restore_state (spi-pl022.c:606-627, hisi-spi-pl022.c:4-24) leaves it:
 * DMACR = chip->dmacr (POLLING_TRANSFER: RXDMAE = TXDMAE = 0, spi-pl022.c:2132-2148), IMSC = DISABLE_ALL_INTERRUPTS (0),
 * TXFIFOCR = GEN_MASK_BITS(SSP_TX_64_OR_MORE_EMPTY_LOC = 5, 0x7, 0) | GEN_MASK_BITS(5, 0x18, 3) = 0x05 | 0x08 = 0x0d,
 * RXFIFOCR = GEN_MASK_BITS(SSP_RX_16_OR_MORE_ELEM = 3, 0x7, 0) | GEN_MASK_BITS(3, 0x18, 3) = 0x03 | 0x18 = 0x1b.
 */
#define KK_NVT_SSP_IMSC		0x14
#define KK_NVT_SSP_DMACR	0x24
#define KK_NVT_SSP_TXFIFOCR	0x28
#define KK_NVT_SSP_RXFIFOCR	0x2c
#define KK_NVT_49_DMACR		0x00
#define KK_NVT_49_IMSC		0x00
#define KK_NVT_49_TXFIFOCR	0x0d
#define KK_NVT_49_RXFIFOCR	0x1b
#define KK_NVT_FIFO		256	/* G111 B8: bytes in flight = 4.9 HISI vendor fifodepth (spi-pl022.c:2711-2712), 4.9 readwriter :768-800 */

/*
 * G104: TP interrupt line = gpio210 = gpio26 (AO PL061 @ fff0f000) pin 2 (stock DT ts_kit irq_gpio <&gpio26 2>).
 * Bank clock pclk_ao_gpio4 = SCTRL 0x160 bit 21; read back in SCPERCLKEN0 0x168 and SCPERSTAT0 0x16c (both must be set).
 * 4.9 "default" pinctrl of the TP (gpio210_pmx_func / gpio210_cfg_func): AO IOC fff11000 + 0x708 = 0 (GPIO),
 * pad config fff11800 + 0x708 (pull-up on). G104/G105: only read; G106 B3: written as 4.9 does (below).
 */
#define KK_NVT_IRQ_PIN		2
#define KK_NVT_SC_CLKEN0	0x168
#define KK_NVT_SC_STAT0		0x16c
#define KK_NVT_SC_AOGPIO4_BIT	21
#define KK_NVT_AOIOC_PMX	0x708	/* in the AO IOC window (fff11000) */
#define KK_NVT_AOIOC_CFG	0xf08	/* fff11800 + 0x708 */

/* PL061 PrimeCell identity (pid 0x00041061, cid 0xb105f00d): the bank answers in the normal world */
static inline int kk_nvt_pl061_mi(unsigned int p0, unsigned int p1, unsigned int c0, unsigned int c1,
				  unsigned int c2, unsigned int c3)
{
	return (p0 & 0xff) == 0x61 && (p1 & 0xff) == 0x10 && (c0 & 0xff) == 0x0d && (c1 & 0xff) == 0xf0 &&
	       (c2 & 0xff) == 0x05 && (c3 & 0xff) == 0xb1;
}

/* GPIODIR value that makes only the IRQ pin an input; every other pin's direction is kept */
static inline unsigned int kk_nvt_irq_giris(unsigned int dir)
{
	return (dir & 0xff) & ~(1u << KK_NVT_IRQ_PIN);
}

/*
 * Pad mux decision for the three SPI1 pads (want = 1): 0 = already right, 1 = write the 4.9 value (current is
 * GPIO 0), -1 = another function is selected (STOP, never overwritten). For the CS pad (want = 0) any other
 * value is -1 and nothing is ever written.
 */
static inline int kk_nvt_pmx_karar(unsigned int cur, unsigned int want)
{
	cur &= 0x7;
	if (cur == want)
		return 0;
	if (want == 1 && cur == 0)
		return 1;
	return -1;
}

/* Pad config: 1 when the masked bits differ from the 4.9 "func" value */
static inline int kk_nvt_cfg_farkli(unsigned int cur)
{
	return (cur & KK_NVT_CFG_MASK) != KK_NVT_CFG_FUNC;
}

static inline unsigned int kk_nvt_cfg_yeni(unsigned int cur)
{
	return (cur & ~(unsigned int)KK_NVT_CFG_MASK) | KK_NVT_CFG_FUNC;
}

/*
 * Reset line state, read only: DIR bit and DATA bit of gpio5.0. Result: 1 = driven high (chip out of reset),
 * 0 = driven low (chip held in reset), -1 = input (floating / external pull, state not decided here).
 */
static inline int kk_nvt_reset_durum(unsigned int dir, unsigned int data)
{
	if (!((dir >> KK_NVT_RST_PIN) & 1))
		return -1;
	return (data >> KK_NVT_RST_PIN) & 1;
}

/*
 * G106 B3: 4.9 TP pinctrl "default" (novatek_power_on -> novatek_pinctrl_select_normal, kmsg 14.759826, after the
 * Synaptics frame and before nvt_kit_hw_reset). pinctrl-single 4.9 (pinctrl-single.c:641-700, 1028-1075):
 *   gpio210_pmx_func: AO IOMG fff11000 + 0x708, function mask 7 <- 0 (GPIO);
 *   gpio210_cfg_func: AO IOCG fff11800 + 0x708: bias-pulldown <0 2 0 2> -> b1 = 0, bias-pullup <1 1 0 1> -> b0 = 1,
 *   drive-strength <0 0x70> -> b6:4 = 0, slew-rate <0 0x80> -> b7 = 0. Bits 2-3 and 8-31 are kept.
 */
#define KK_NVT_AOPMX_MASKE	0x7u
#define KK_NVT_AOCFG_MASKE	0xf3u
#define KK_NVT_AOCFG_49		0x01u

static inline unsigned int kk_nvt_aopmx_49(unsigned int cur)
{
	return cur & ~KK_NVT_AOPMX_MASKE;
}

static inline unsigned int kk_nvt_aocfg_49(unsigned int cur)
{
	return (cur & ~KK_NVT_AOCFG_MASKE) | KK_NVT_AOCFG_49;
}

/*
 * G106 B3: nvt_ts_check_chip_ver_trim (nt36xxx_ops.c) loop: at most 5 x [nvt_kit_bootloader_reset = set_page +
 * SWRST write + msleep(5); msleep(10); set_page 0x1F600; read 0x4E 1+7], msleep(10) after a failed compare.
 * Diagnostic read (plan G106): 0x4E then 8 bytes under one CS (1 + 8).
 */
#define KK_NVT_DENEME		5
#define KK_NVT_DENEME_ARA_MS	10
#define KK_NVT_TESHIS_LEN	9
#define KK_NVT_CERC_LEN		153	/* frame buffer: G114 B12 longest frame is the 4.9 1 + 152 point read */

/* identity the 4.9 kernel read on this board (kmsg 14.793090) */
static const unsigned char kk_nvt_id_49[KK_NVT_ID_LEN] = { 0x0a, 0x00, 0x00, 0x82, 0x66, 0x03 };

/* 1 when the 8-byte read shows the 4.9 identity one byte late: rx[3..7] = id_49[0..4] */
static inline int kk_nvt_kayik1(const unsigned char rx[KK_NVT_RD_LEN])
{
	unsigned int i;

	for (i = 0; i < KK_NVT_ID_LEN - 1; i++)
		if (rx[3 + i] != kk_nvt_id_49[i])
			return 0;
	return 1;
}

static inline void kk_nvt_teshis_istek(unsigned char b[KK_NVT_TESHIS_LEN], unsigned int reg)
{
	unsigned int i;

	b[0] = reg & 0x7f;
	for (i = 1; i < KK_NVT_TESHIS_LEN; i++)
		b[i] = 0;
}

/* 1 when the 9-byte diagnostic read carries the full 4.9 identity at rx[3..8] */
static inline int kk_nvt_teshis_tutar(const unsigned char rx[KK_NVT_TESHIS_LEN])
{
	unsigned int i;

	for (i = 0; i < KK_NVT_ID_LEN; i++)
		if (rx[3 + i] != kk_nvt_id_49[i])
			return 0;
	return 1;
}

/*
 * G108 B4 (plan): timing / reset matrix. One trial = set_page 0x03F0FE + SWRST, wait, set_page 0x1F600, read 0x4E
 * (1 + 7 or 1 + 8 under one CS). Parameters come as "key=value" words from sysfs:
 *   ad=<label 1-7 chars>  rst=yok|darbe  bekle_us=<0..1000000>  hz=<100000..10000000>  cs_us=<0..50>
 *   ara_us=<0..50>  oku=7|8  swrst_us=<5000..50000>  pin=once|sonra
 * G109 B6: olc=0|1 (default 1): 0 drops the ktime reads inside the frame, so the frame path is the B3 code byte
 * for byte (timings then read 0); 1 = B4/B5 frame with the v5.5-dbg measuring points.
 * G109 B5: pin= only matters on the first trial (session set-up): once = TP pinctrl "default" before the first reset
 * release (B4 order), sonra = right after the reset action of the first trial (B3 order: after release).
 * rst=yok: the reset line is not pulsed; when it is found driven low it is only raised (4.9 nvt_kit_hw_reset
 * SPI branch). rst=darbe: low for KK_NVT_DARBE_MS (4.9 nvt_kit_hw_reset "pull low for 10ms"), then high.
 * bekle_us: from the reset release of this trial (if any) else from now, to the first frame.
 * cs_us: extra delay after CS low before the first byte of every frame; ara_us: extra delay between the address
 * byte transfer and the data transfer of the read.
 * G110 B7 (plan D1/D2): ssp=once|sonra places the PL022 4.9 restore_state writes (DMACR, IMSC, ICR, TXFIFOCR,
 * RXFIFOCR). Default (no ssp=) = D1: the session writes them before the first reset release (B4-B6 order) and later
 * trials do not repeat them. ssp=sonra (D2, test only): written right after this trial's reset action (B3 order;
 * on the first trial the session then skips them). ssp=once on a later trial: written again while the reset line
 * is held low (rst=darbe) or before it is raised (rst=yok, line found low); otherwise before the frames.
 */
#define KK_NVT_DARBE_MS		10
#define KK_NVT_B4_AD		8
#define KK_NVT_B4_MAX_DENEME	16

struct kk_nvt_b4 {
	char ad[KK_NVT_B4_AD];
	int rst;			/* 0 yok, 1 darbe */
	int pin;			/* G109: 0 once (B4), 1 sonra (B3) */
	int olc;			/* G109 B6: 1 = ktime points in the frame (B4), 0 = B3 frame code exactly */
	int ssp;			/* G110 B7: PL022 restore_state writes: 0 default, 1 once, 2 sonra */
	unsigned int bekle_us, hz, cs_us, ara_us, oku, swrst_us;
};

static inline int kk_nvt_b4_sayi(const char *s, unsigned int n, unsigned int *v)
{
	unsigned long long x = 0;
	unsigned int i;

	if (!n || n > 9)
		return -1;
	for (i = 0; i < n; i++) {
		if (s[i] < '0' || s[i] > '9')
			return -1;
		x = x * 10 + (unsigned int)(s[i] - '0');
	}
	*v = (unsigned int)x;
	return 0;
}

static inline int kk_nvt_b4_esit(const char *s, unsigned int n, const char *k)
{
	unsigned int i;

	for (i = 0; i < n; i++)
		if (!k[i] || s[i] != k[i])
			return 0;
	return !k[n];
}

/* parse + range check; 0 ok, -1 rejected (nothing runs) */
static inline int kk_nvt_b4_ayristir(const char *s, struct kk_nvt_b4 *p)
{
	unsigned int i = 0, a, ka, v;

	p->ad[0] = 0;
	p->rst = 0;
	p->pin = 0;
	p->olc = 1;
	p->ssp = 0;
	p->bekle_us = 0;
	p->hz = 10000000;
	p->cs_us = 0;
	p->ara_us = 0;
	p->oku = 8;
	p->swrst_us = 25000;
	for (;;) {
		while (s[i] == ' ' || s[i] == '\n' || s[i] == '\t')
			i++;
		if (!s[i])
			break;
		a = i;
		while (s[i] && s[i] != '=' && s[i] != ' ' && s[i] != '\n')
			i++;
		if (s[i] != '=')
			return -1;
		ka = i - a;
		i++;
		v = i;
		while (s[i] && s[i] != ' ' && s[i] != '\n' && s[i] != '\t')
			i++;
		if (kk_nvt_b4_esit(s + a, ka, "ad")) {
			unsigned int j;

			if (i - v < 1 || i - v >= KK_NVT_B4_AD)
				return -1;
			for (j = 0; j < i - v; j++) {
				char c = s[v + j];

				if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
					return -1;
				p->ad[j] = c;
			}
			p->ad[i - v] = 0;
		} else if (kk_nvt_b4_esit(s + a, ka, "rst")) {
			if (kk_nvt_b4_esit(s + v, i - v, "yok"))
				p->rst = 0;
			else if (kk_nvt_b4_esit(s + v, i - v, "darbe"))
				p->rst = 1;
			else
				return -1;
		} else if (kk_nvt_b4_esit(s + a, ka, "pin")) {
			if (kk_nvt_b4_esit(s + v, i - v, "once"))
				p->pin = 0;
			else if (kk_nvt_b4_esit(s + v, i - v, "sonra"))
				p->pin = 1;
			else
				return -1;
		} else if (kk_nvt_b4_esit(s + a, ka, "ssp")) {
			if (kk_nvt_b4_esit(s + v, i - v, "once"))
				p->ssp = 1;
			else if (kk_nvt_b4_esit(s + v, i - v, "sonra"))
				p->ssp = 2;
			else
				return -1;
		} else {
			unsigned int x;

			if (kk_nvt_b4_sayi(s + v, i - v, &x))
				return -1;
			if (kk_nvt_b4_esit(s + a, ka, "bekle_us") && x <= 1000000)
				p->bekle_us = x;
			else if (kk_nvt_b4_esit(s + a, ka, "hz") && x >= 100000 && x <= 10000000)
				p->hz = x;
			else if (kk_nvt_b4_esit(s + a, ka, "cs_us") && x <= 50)
				p->cs_us = x;
			else if (kk_nvt_b4_esit(s + a, ka, "ara_us") && x <= 50)
				p->ara_us = x;
			else if (kk_nvt_b4_esit(s + a, ka, "oku") && (x == 7 || x == 8))
				p->oku = x;
			else if (kk_nvt_b4_esit(s + a, ka, "swrst_us") && x >= 5000 && x <= 50000)
				p->swrst_us = x;
			else if (kk_nvt_b4_esit(s + a, ka, "olc") && x <= 1)
				p->olc = x;
			else
				return -1;
		}
	}
	return p->ad[0] ? 0 : -1;
}

/*
 * G110 B7: Ekran-3b step 1, the 4.9 SPI path after the identity read with no firmware file (our 4.9 kmsg
 * g107/nvt-49-dbg.ham m8-m14): novatek_after_resume (nt36xxx_ops.c:3675-3689) -> nvt_kit_fw_update_boot_spi fails
 * at request_firmware (no chip traffic) -> nvt_kit_check_fw_reset_state(RESET_STATE_NORMAL_RUN) (:882-915):
 * set_page EVENT_BUF | 0x60 once, then read 0x60 len 6 up to 50 times, 10 ms apart, until buf[1] is in
 * [0xA3, 0xAF). Fw info as nvt_kit_get_fw_info (nt36xxx_ext_proc.c:390-430; 4.9 SPI calls it only after a firmware
 * download, nt36xxx_fw_update_spi.c:704): set_page EVENT_BUF | 0x78, read 0x78 len 17, up to 3 retries while
 * buf[1] + buf[2] != 0xFF. EVENT_BUF = 0x21C00 (trim idx 2 -> NT36672A map, nt36xxx_mem_map.h:68, 231).
 * 4.9 read (novatek_ts_kit_spi_read, nt36xxx_ops.c:366-402): one CS, address byte then len bytes; buf[i] = rx[1 + i]
 * for i >= 1 (RX_DATA_START 2). Only set_page frames and reads; no host command.
 */
#define KK_NVT_EVENT_BUF	0x21c00u
#define KK_NVT_EV_RESET		0x60
#define KK_NVT_EV_FWINFO	0x78
#define KK_NVT_RESET_LEN	6
#define KK_NVT_FWINFO_LEN	17
#define KK_NVT_RESET_NORMAL	0xa3
#define KK_NVT_RESET_MAX	0xaf
#define KK_NVT_RESET_DENEME	50
#define KK_NVT_FWINFO_DENEME	3

/*
 * G111 B8: long read check (plan): alternating 1 + 17 (0x78, fw info) and 1 + 64 (0x00, event buffer start; 4.9
 * novatek_irq_bottom_half reads from 0x00) on the EVENT_BUF page. Read only.
 */
#define KK_NVT_EV_OLAY		0x00
#define KK_NVT_UZUN_LEN		64
#define KK_NVT_UZUN_MAX		10

/*
 * G111 B8: host commands, only the three 4.9 sends on a file-less boot (kmsg g107 m15-m17), in 4.9 order
 * (novatek_status_resume nt36xxx_ops.c:3697-3745): glove off 0x72 (novatek_glove_switch :948-1006), holster off 0x76
 * (novatek_holster_switch :1089-1155), charger off 0x7E (novatek_charger_switch :3602-3652, COMMAND_0X7E :95).
 * Each: msleep(NOVATEK_FRAME_PERIOD 35 ms, :64), then a 2-byte write EVENT_MAP_HOST_CMD 0x50 <- cmd (D0 cc) on the
 * EVENT_BUF page. Read-back (ours; 4.9 does not poll): 0x50 back to 0, and the 0x5A status byte bit
 * (4.9 TS_ACTION_READ: glove b1 :971, holster b2 :1110, charger b5 :3623) is 0.
 */
/*
 * G112 B9: 4.9 SPI timing on the NORMAL_RUN paths (kmsg g107/nvt-49-dbg.ham, message start to message start):
 * set_page -> read 61 us (m3, m9) / 122 us (m5, m20); address byte -> data transfer 7..31 us (m5 7, m9 7, m12 8,
 * m18 10, m13 18, m11 27, m10 31). Here: >= 60 us after a set_page frame, >= 15 us after any other frame, >= 10 us
 * between the address byte and the data of a read.
 */
#define KK_NVT_49_SAYFA_US	60
#define KK_NVT_49_MESAJ_US	15
#define KK_NVT_49_ARA_US	10

/*
 * G112 B9: touch read (4.9 novatek_irq_bottom_half nt36xxx_ops.c:3083-3260): read 0x00 on the EVENT_BUF page (4.9
 * does no set_page there); finger i at buf[1 + 6i]: id = b0 >> 3 (1..10), status = b0 & 7 (1 enter, 2 moving,
 * 6 glove = down; 3 up), x = b1 << 4 | b3 >> 4, y = b2 << 4 | b3 & 0xf (:3207-3226; FINGER_* :65-67).
 */
#define KK_NVT_PARMAK		10
#define KK_NVT_DOKUN_MS		20
#define KK_NVT_GUVEN_MS		1000	/* G116: no finger down: interrupt only, safety poll */
#define KK_NVT_DOKUN_MAX_SN	300	/* G114: at most 5 min */
#define KK_NVT_DOKUN_LEN	152	/* G114 B12: 4.9 POINT_AFT_DATA_LEN_WX 153 (nt36xxx_ops.c:74, :3157-3159) - address byte */
#define KK_NVT_HAM_KAP		16384	/* G114 B12: raw read ring (newest kept) */
#define KK_NVT_FIRTINA		1000	/* G114 B12: interrupts per second -> release, level poll */

struct kk_nvt_parmak { unsigned char id, durum; unsigned short x, y; };

/* decode one 4.9 point buffer (buf[i] = 4.9 buf[i], i >= 1); returns fingers down, fills up to cap; *kalkan = ups */
static inline int kk_nvt_nokta_coz(const unsigned char *buf, unsigned int n, struct kk_nvt_parmak *p, int cap, int *kalkan)
{
	int i, say = 0;

	*kalkan = 0;
	for (i = 0; i < KK_NVT_PARMAK && 1 + 6 * i + 3 < (int)n; i++) {
		const unsigned char *b = buf + 1 + 6 * i;
		unsigned int id = b[0] >> 3, st = b[0] & 7;

		if (id < 1 || id > KK_NVT_PARMAK)
			continue;
		if (st == 3) {
			(*kalkan)++;
			continue;
		}
		if (st != 1 && st != 2 && st != 6)
			continue;
		if (say < cap) {
			p[say].id = (unsigned char)id;
			p[say].durum = (unsigned char)st;
			p[say].x = (unsigned short)((b[1] << 4) | (b[3] >> 4));
			p[say].y = (unsigned short)((b[2] << 4) | (b[3] & 0xf));
		}
		say++;
	}
	return say;
}

/*
 * G115 B13 / G116: input state (multi-touch protocol B, slot = id - 1). A finger is down while its id is in the decoded
 * frame (status 1/2/6). plan G116: it goes up only when it has not been seen for >= KK_NVT_KALKIS_MS (all-ff frames,
 * 4.9 status 3 or no frame at all); seen again within that time it is the same contact (G114 data: 20 ms all-ff gaps
 * inside contacts 2 and 3).
 */
#define KK_NVT_KALKIS_MS	40
#define KK_NVT_EKRAN_X		1079	/* fw info abs_x_max 1080, abs_y_max 2310 (G115 A2 frame) */
#define KK_NVT_EKRAN_Y		2309

struct kk_nvt_gdurum {
	unsigned int maske;		/* bit id-1: finger down */
	unsigned int gor[KK_NVT_PARMAK];	/* last time each finger was seen (ms) */
	unsigned short x[KK_NVT_PARMAK], y[KK_NVT_PARMAK];
};

/* fingers down and not seen for >= KK_NVT_KALKIS_MS at ms: cleared and returned */
static inline unsigned int kk_nvt_gdurum_zaman(struct kk_nvt_gdurum *g, unsigned int ms)
{
	unsigned int s, m = 0;

	for (s = 0; s < KK_NVT_PARMAK; s++)
		if ((g->maske & (1u << s)) && ms - g->gor[s] >= KK_NVT_KALKIS_MS)
			m |= 1u << s;
	g->maske &= ~m;
	return m;
}

/* one decoded frame at ms: returns fingers that went down (*kalkan = went up by the time rule) */
static inline unsigned int kk_nvt_gdurum_kare(struct kk_nvt_gdurum *g, const struct kk_nvt_parmak *p, int n,
					      unsigned int ms, unsigned int *kalkan)
{
	unsigned int yeni = 0, inen;
	int i;

	for (i = 0; i < n && i < KK_NVT_PARMAK; i++) {
		unsigned int s = p[i].id - 1u;

		if (s >= KK_NVT_PARMAK || p[i].x > KK_NVT_EKRAN_X || p[i].y > KK_NVT_EKRAN_Y)
			continue;
		yeni |= 1u << s;
		g->gor[s] = ms;
		g->x[s] = p[i].x;
		g->y[s] = p[i].y;
	}
	inen = yeni & ~g->maske;
	g->maske |= yeni;
	*kalkan = kk_nvt_gdurum_zaman(g, ms);
	return inen;
}

/* G115 B13: the fixed D1 trial of every session (G114 A3, docs/konu/ekran.md D1) */
#define KK_NVT_D1_DIZGE	"ad=D1 rst=yok bekle_us=6700 olc=0 hz=10000000 cs_us=0 ara_us=0 oku=7 swrst_us=15000"

#define KK_NVT_EV_HOST_CMD	0x50
#define KK_NVT_EV_DURUM		0x5a
#define KK_NVT_KOMUT_MS		35
#define KK_NVT_KOMUT_N		3

static const struct {
	unsigned char kod, bit;
	const char *ad;
} kk_nvt_komut_49[KK_NVT_KOMUT_N] = {
	{ 0x72, 1, "eldiven kapali" }, { 0x76, 2, "kilif kapali" }, { 0x7e, 5, "sarj kapali" },
};

/* index of cmd if it is the next allowed one (sira = commands already sent), else -1 */
static inline int kk_nvt_komut_izin(unsigned int sira, unsigned int cmd)
{
	if (sira >= KK_NVT_KOMUT_N || kk_nvt_komut_49[sira].kod != cmd)
		return -1;
	return (int)sira;
}

/* read request of 1 + len bytes: address byte (read: bit 7 clear), then zeros */
static inline void kk_nvt_okuma_istek(unsigned char *b, unsigned int reg, unsigned int len)
{
	unsigned int i;

	b[0] = reg & 0x7f;
	for (i = 1; i <= len; i++)
		b[i] = 0;
}

/* 4.9 buf[i] (i >= 1) from our 1 + len frame */
static inline unsigned int kk_nvt_buf(const unsigned char *rx, unsigned int i)
{
	return rx[1 + i];
}

static inline int kk_nvt_reset_tamam(unsigned int b1)
{
	return b1 >= KK_NVT_RESET_NORMAL && b1 < KK_NVT_RESET_MAX;
}

/* 4.9: (buf[1] + buf[2]) != 0xFF -> broken (int sum, no byte wrap) */
static inline int kk_nvt_fwinfo_gecerli(const unsigned char *rx)
{
	return kk_nvt_buf(rx, 1) + kk_nvt_buf(rx, 2) == 0xff;
}

/* index of the full 4.9 identity in rx[0..n), -1 when absent (4.9 order: index 2) */
static inline int kk_nvt_kimlik_idx(const unsigned char *rx, unsigned int n)
{
	unsigned int i, j;

	for (i = 0; i + KK_NVT_ID_LEN <= n; i++) {
		for (j = 0; j < KK_NVT_ID_LEN && rx[i + j] == kk_nvt_id_49[j]; j++)
			;
		if (j == KK_NVT_ID_LEN)
			return (int)i;
	}
	return -1;
}

/* first index from which the rest of rx (>= 3 bytes) is a prefix of the identity (cut at the end), -1 none */
static inline int kk_nvt_kimlik_kismi(const unsigned char *rx, unsigned int n)
{
	unsigned int i, j;

	for (i = 0; i + 3 <= n; i++) {
		for (j = 0; i + j < n && j < KK_NVT_ID_LEN && rx[i + j] == kk_nvt_id_49[j]; j++)
			;
		if (i + j == n)
			return (int)i;
	}
	return -1;
}

#endif
