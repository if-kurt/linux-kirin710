/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu: pure decision helpers for the key/SIM register dump (kk-tus).
 * Kernel-independent so the user-space unit test compiles the same code.
 */
#ifndef KK_TUS_KARAR_H
#define KK_TUS_KARAR_H

/* SCTRL separated clock gates: status = enable + 8; clock acknowledge in PERSTAT */
#define KK_TUS_SC_EN0_ST	0x168	/* enable 0x160 (+8) */
#define KK_TUS_SC_PERSTAT0	0x16c
#define KK_TUS_SC_EN1_ST	0x1b8	/* enable 0x1b0 (+8) */
#define KK_TUS_SC_PERSTAT1	0x1bc

struct kk_tus_banka_tanim {
	const char *ad;
	unsigned long fiz;	/* PL061 base */
	unsigned int pin;	/* pin of interest */
	unsigned int sc_st;	/* gate status register */
	unsigned int sc_ack;	/* clock acknowledge register */
	unsigned int bit;	/* gate bit */
};

/*
 * A bank is read only when BOTH the gate status and the clock acknowledge
 * bit are set. Reading a PL061 with its clock off raises an SError.
 */
static inline int kk_tus_saat_acik(unsigned int st, unsigned int ack, unsigned int bit)
{
	if (bit > 31)
		return 0;
	return ((st >> bit) & 1) && ((ack >> bit) & 1);
}

/* PL061 data register read through the address mask: only this pin's bit */
static inline unsigned int kk_tus_data_ofs(unsigned int pin)
{
	return (1u << pin) << 2;
}

#endif
