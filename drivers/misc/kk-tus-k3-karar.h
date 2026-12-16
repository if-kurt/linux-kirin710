/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G98 (Ekran-2 K1-K3): pure decision helpers for the key driver
 * kk-tus-k3. Kernel-independent so the user-space unit test compiles the
 * same code.
 */
#ifndef KK_TUS_K3_KARAR_H
#define KK_TUS_K3_KARAR_H

/* SCTRL: separated clock gates (enable / disable / status = +0 / +4 / +8) and final status */
#define KK_K3_SC_EN0		0x160	/* SCPEREN0 (write 1 = enable) */
#define KK_K3_SC_EN0_ST		0x168	/* SCPERCLKEN0 */
#define KK_K3_SC_PERSTAT0	0x16c	/* SCPERSTAT0 (clock acknowledge) */
#define KK_K3_SC_EN1_ST		0x1b8
#define KK_K3_SC_PERSTAT1	0x1bc
#define KK_K3_G28_BIT		25	/* pclk_ao_gpio6 (gpio28 bank) */
#define KK_K3_G18_BIT		9	/* pclk_gpio18 */

/* PL061 */
#define KK_K3_GPIODIR		0x400
#define KK_K3_GPIOIS		0x404
#define KK_K3_GPIOIBE		0x408
#define KK_K3_GPIOIEV		0x40c
#define KK_K3_GPIOIE		0x410
#define KK_K3_GPIORIS		0x414
#define KK_K3_GPIOMIS		0x418
#define KK_K3_GPIOIC		0x41c

#define KK_K3_PIN_VOLUP		0	/* gpio18 */
#define KK_K3_PIN_PMIC		1	/* gpio28: PMIC INT, active low level */
#define KK_K3_PIN_VOLDN		7	/* gpio28 */

/* IOCG pad config (pull-up only) for gpio231 (Vol Down) and gpio144 (Vol Up), as 4.9 pinctrl "default" */
#define KK_K3_IOCG_VOLDN	0x740
#define KK_K3_IOCG_VOLUP	0x744
#define KK_K3_IOCG_BEKLENEN	0x00000001

/* PMIC hi6555v200 (8-bit registers on SPMI sid 0) */
#define KK_K3_PMIC_STATUS0	0x006	/* b7 st_pwron_d20m: 1 = power key pressed (K0, G94) */
#define KK_K3_PMIC_MASK0	0x18c
#define KK_K3_PMIC_MASK1	0x18d
#define KK_K3_PMIC_IRQ0		0x19b	/* write 1 to clear */
#define KK_K3_PMIC_IRQ1		0x19c
#define KK_K3_PMIC_KEY_DOWN	0x80	/* IRQ0 b7 pwronn_d20mf */
#define KK_K3_PMIC_KEY_UP	0x40	/* IRQ0 b6 pwronn_d20mr */
#define KK_K3_PMIC_KEY		(KK_K3_PMIC_KEY_DOWN | KK_K3_PMIC_KEY_UP)

/* A bank is touched only when BOTH the gate status and the clock acknowledge bit are set. */
static inline int kk_k3_saat_acik(unsigned int st, unsigned int ack, unsigned int bit)
{
	if (bit > 31)
		return 0;
	return ((st >> bit) & 1) && ((ack >> bit) & 1);
}

/*
 * gpio28 bank (pclk_ao_gpio6): the 4.9 clock framework treats the gate as on when
 * its bit is set in the register at enable + 0x8 = SCPERCLKEN0 0x168
 * (hi3xxx_clkgate_is_enabled, hisi-clkgate.c); 4.9 never reads 0x16C for it.
 * G99: reading 0x16C under 4.9 was not possible; 0x168 accepted from the 4.9 source.
 */
static inline int kk_k3_g28_acik(unsigned int st)
{
	return (st >> KK_K3_G28_BIT) & 1;
}

/*
 * G101: before the first write to the gpio28 bank its PrimeCell identification is read
 * (PeriphID0-3 0xFE0-0xFEC, PCellID0-3 0xFF0-0xFFC; low byte of each). The bank is used only
 * if it is a PL061 as the AMBA bus matches it (id 0x00041061, mask 0x000fffff) and the
 * PrimeCell id is 0xB105F00D; otherwise no further gpio28 access (K1 fallback).
 */
#define KK_K3_PL061_PID		0x00041061u
#define KK_K3_PL061_PID_MASK	0x000fffffu
#define KK_K3_PRIMECELL_CID	0xb105f00du
#define KK_K3_PID0		0xfe0

static inline unsigned int kk_k3_amba_kelime(const unsigned int r[4])
{
	return (r[0] & 0xff) | ((r[1] & 0xff) << 8) | ((r[2] & 0xff) << 16) | ((r[3] & 0xffu) << 24);
}

static inline int kk_k3_pl061_mi(const unsigned int pid[4], const unsigned int cid[4])
{
	return (kk_k3_amba_kelime(pid) & KK_K3_PL061_PID_MASK) == KK_K3_PL061_PID &&
	       kk_k3_amba_kelime(cid) == KK_K3_PRIMECELL_CID;
}

/* PL061 data register through the address mask: only this pin's bit is read */
static inline unsigned int kk_k3_data_ofs(unsigned int pin)
{
	return (1u << pin) << 2;
}

/* 4.9 pl061_irq_type(IRQ_TYPE_EDGE_BOTH): IS &= ~bit, IBE |= bit (IEV ignored, not written) */
static inline void kk_k3_kenar_iki(unsigned int *is, unsigned int *ibe, unsigned int pin)
{
	*is &= ~(1u << pin) & 0xff;
	*ibe = (*ibe | (1u << pin)) & 0xff;
}

/* 4.9 pl061_irq_type(IRQ_TYPE_LEVEL_LOW): IBE &= ~bit, IS |= bit, IEV &= ~bit */
static inline void kk_k3_seviye_dusuk(unsigned int *is, unsigned int *ibe, unsigned int *iev, unsigned int pin)
{
	*ibe &= ~(1u << pin) & 0xff;
	*is = (*is | (1u << pin)) & 0xff;
	*iev &= ~(1u << pin) & 0xff;
}

/* PMIC mask register 0 after opening ONLY the power key down/up bits (others stay as read: masked) */
static inline unsigned int kk_k3_maske_ac(unsigned int m0)
{
	return m0 & ~KK_K3_PMIC_KEY & 0xff;
}

/*
 * Power key events from one IRQ0 pending byte, in 4.9 order (hisi_irq_handler: when down and up are
 * pending together, down is delivered first, then up). Fills ev[] with 1 (press) / 0 (release),
 * returns the number of events (0..2). Other bits are ignored (masked sources).
 */
static inline int kk_k3_pmic_olay(unsigned int p0, int ev[2])
{
	int n = 0;

	if (p0 & KK_K3_PMIC_KEY_DOWN)
		ev[n++] = 1;
	if (p0 & KK_K3_PMIC_KEY_UP)
		ev[n++] = 0;
	return n;
}

/* Storm guard: more than 'sinir' events inside one 1000 ms window -> 1 (caller disables that source) */
struct kk_k3_firtina {
	unsigned long pencere;	/* window start, ms */
	unsigned int say;
};

static inline int kk_k3_firtina_say(struct kk_k3_firtina *f, unsigned long simdi_ms, unsigned int sinir)
{
	if (simdi_ms - f->pencere >= 1000) {
		f->pencere = simdi_ms;
		f->say = 0;
	}
	f->say++;
	return f->say > sinir;
}

/* Polling (K1) edge: returns 1 when the debounced level changed; *son is the reported state */
static inline int kk_k3_yoklama(unsigned int status0, int *son)
{
	int b = (status0 & 0x80) ? 1 : 0;

	if (b == *son)
		return 0;
	*son = b;
	return 1;
}

#endif
