/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G111 M-A4a: pure decisions for the AP side of three ICC channels (DRV, RFILE, GUOM4), shared by the
 * kernel (kk-tz-icc.c) and the host unit test. No I/O here.
 *
 * 4.9 sources (drivers/hisi/modem/drv): fifo struct bsp_icc.h:360-367 (magic, size, write, read, data[4]; data area at
 * header + 0x14 = sizeof); packet struct icc_channel_packet bsp_icc.h:338-350 (32 B); fifo_put_with_header
 * icc_core.c:58-112; fifo_get icc_core.c:114-160; space icc_core.c:202-235; send packet fields data_send
 * icc_core.c:331-372 (channel_id, src_cpu_id = ICC_CPU_APP 0, seq 0, flags 0, len, data 0); RFILE cnf structs
 * rfile_balong.h:285-470 (opType, pstlist copied from the request, errorno never set by 4.9, ret/handle/size = -1 on
 * failure), RFILE send rfile_balong.c:786-800 bsp_icc_send(ICC_CPU_MODEM, (ICC_CHN_RFILE << 16) | 0, cnf, len).
 */
#ifndef KK_TZ_ICC_KARAR_H
#define KK_TZ_ICC_KARAR_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/string.h>
#else
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef int32_t s32;
#endif

#define KK_ICC_SIGN		0x87651234u
#define KK_ICC_UNSIGN		0xabcd8765u
#define KK_ICC_BASLIK		0x14u	/* sizeof(struct icc_channel_fifo) */
#define KK_ICC_PAKET		32u	/* sizeof(struct icc_channel_packet) */
#define KK_ICC_RFILE_CNF	16u
#define KK_ICC_RFILE_MAX_PAY	(0x1000u - KK_ICC_PAKET)
#define KK_ICC_RFILE_STAT_CNF	120u	/* 16 B hdr + 104 B struct rfile_stat_stru */
#define KK_ICC_KANAL_RFILE	1u
#define KK_ICC_CPU_APP		0u

/* the three channels: id, receive / send FIFO header (physical, 4.9 layout, G109 table), DT size */
struct kk_icc_kanal {
	const char *ad;
	u32 id, al, gon, boy;
};
#define KK_ICC_N 3
static const struct kk_icc_kanal kk_icc_kanallar[KK_ICC_N] = {
	{ "DRV", 0, 0x1070f020u, 0x10710034u, 0x1000u },
	{ "RFILE", 1, 0x10711048u, 0x1071205cu, 0x1000u },
	{ "GUOM4", 7, 0x1071d138u, 0x1073d14cu, 0x20000u },
};
#define KK_ICC_IPC_RAW_CCORE	0xff011410u	/* IPC RAW_INT(CCORE = 1), ipc_balong.c:249 */
#define KK_ICC_IPC_DEGER	0x80000000u	/* 1 << DT tx_ipc 0x1f */

/* write classes (allow list, plan G111) */
enum { KK_ICC_W4 = 1, KK_ICC_W5, KK_ICC_OKUMA, KK_ICC_VERI, KK_ICC_YAZMA, KK_ICC_DARBE };

/*
 * Allowed write? phys must be 4-aligned and fall in exactly one class:
 *   W4: send header words 0..4 of the 3 channels; W5: receive header word 0 (magic);
 *   OKUMA: receive header word 3 (read index); VERI: RFILE send data area; YAZMA: RFILE send header word 2;
 *   DARBE: IPC RAW CCORE with the single allowed value.
 * Returns the class, 0 = refused.
 */
static inline int kk_icc_izin(u32 phys, u32 deger, int sinif)
{
	unsigned int i;

	if (phys & 3)
		return 0;
	if (sinif == KK_ICC_DARBE)
		return (phys == KK_ICC_IPC_RAW_CCORE && deger == KK_ICC_IPC_DEGER) ? KK_ICC_DARBE : 0;
	for (i = 0; i < KK_ICC_N; i++) {
		const struct kk_icc_kanal *k = &kk_icc_kanallar[i];

		if (sinif == KK_ICC_W4 && phys >= k->gon && phys < k->gon + KK_ICC_BASLIK)
			return KK_ICC_W4;
		if (sinif == KK_ICC_W5 && phys == k->al && deger == KK_ICC_UNSIGN)
			return KK_ICC_W5;
		if (sinif == KK_ICC_OKUMA && phys == k->al + 12 && deger < k->boy)
			return KK_ICC_OKUMA;
		/* G112: send data / write index for all three channels (DRV ONOFF reply, GUOM4 VOS queries) */
		if (sinif == KK_ICC_VERI && phys >= k->gon + KK_ICC_BASLIK && phys < k->gon + KK_ICC_BASLIK + k->boy)
			return KK_ICC_VERI;
		if (sinif == KK_ICC_YAZMA && phys == k->gon + 8 && deger < k->boy)
			return KK_ICC_YAZMA;
	}
	return 0;
}

/* 4.9 fifo_read_space_get / fifo_write_space_get */
static inline u32 kk_icc_okunacak(u32 size, u32 write, u32 read)
{
	return read > write ? size + write - read : write - read;
}

static inline u32 kk_icc_bos(u32 size, u32 write, u32 read)
{
	return read > write ? read - write : size - write + read;
}

/* copy n bytes out of a ring (fifo_get semantics), from read; returns the new read index */
static inline u32 kk_icc_halka_al(const u8 *halka, u32 size, u32 read, u8 *out, u32 n)
{
	u32 i;

	for (i = 0; i < n; i++) {
		out[i] = halka[read];
		read = read + 1 == size ? 0 : read + 1;
	}
	return read;
}

/*
 * One received packet at read: header (32 B) + payload. 0 ok (payload copied, up to cap; *yeni = read after it),
 * -1 not enough data, -2 bad header (channel or length).
 */
static inline int kk_icc_paket_al(const u8 *halka, u32 size, u32 write, u32 read, u32 kanal, u32 *baslik,
				  u8 *yuk, u32 cap, u32 *yuk_n, u32 *yeni)
{
	u8 h[KK_ICC_PAKET];
	u32 r, i, len;

	if (kk_icc_okunacak(size, write, read) < KK_ICC_PAKET)
		return -1;
	r = kk_icc_halka_al(halka, size, read, h, KK_ICC_PAKET);
	for (i = 0; i < 8; i++)
		baslik[i] = (u32)h[4 * i] | ((u32)h[4 * i + 1] << 8) | ((u32)h[4 * i + 2] << 16) | ((u32)h[4 * i + 3] << 24);
	len = baslik[1];
	if ((baslik[0] >> 16) != kanal || len > size)
		return -2;
	if (kk_icc_okunacak(size, write, read) < KK_ICC_PAKET + len)
		return -1;
	*yuk_n = len < cap ? len : cap;
	kk_icc_halka_al(halka, size, r, yuk, *yuk_n);
	r += len;
	if (r >= size)
		r -= size;
	*yeni = r;
	return 0;
}

/*
 * RFILE refusal: cnf for the request op, 4.9 layout {opType, pstlist, errorno = 0, ret = -1} (16 B). OPENDIR's 4th
 * field is dirhandle, READ/READDIR's is Size: -1 too. No reply (0): STAT (cnf carries struct rfile_stat_stru whose
 * CCPU-side size is not confirmed), MASSRD/MASSWR (4.9 itself returns BSP_ERROR without a cnf, rfile_balong.c:1459-1472),
 * unknown ops. Returns cnf length or 0.
 */
static inline u32 kk_icc_rfile_cnf(const u8 *istek, u32 n, u8 *cnf)
{
	u32 op, w[4];
	unsigned int i;

	if (n < 8)
		return 0;
	op = (u32)istek[0] | ((u32)istek[1] << 8) | ((u32)istek[2] << 16) | ((u32)istek[3] << 24);
	if (op > 17 || op == 13 || op == 15 || op == 16)
		return 0;
	w[0] = op;
	w[1] = (u32)istek[4] | ((u32)istek[5] << 8) | ((u32)istek[6] << 16) | ((u32)istek[7] << 24);
	w[2] = 0;
	w[3] = 0xffffffffu;
	for (i = 0; i < 16; i++)
		cnf[i] = (u8)(w[i / 4] >> (8 * (i % 4)));
	return KK_ICC_RFILE_CNF;
}

/*
 * G176 RAM-RFILE: validate a userspace-generated RFILE cnf payload before the kernel writes it to the RFILE send FIFO.
 * Rejects MASSRD (15), MASSWR (16), unknown ops, and invalid lengths. Pure decision, shared with host unit test.
 */
static inline int kk_icc_rfile_cnf_gecerli(const u8 *d, u32 n)
{
	u32 op;

	if (!d || n < KK_ICC_RFILE_CNF || n > KK_ICC_RFILE_MAX_PAY)
		return 0;
	op = (u32)d[0] | ((u32)d[1] << 8) | ((u32)d[2] << 16) | ((u32)d[3] << 24);
	if (op > 17 || op == 15 || op == 16)
		return 0;
	if (op == 4 || op == 11)	/* READ / READDIR: 16 + payload */
		return 1;
	if (op == 13)			/* STAT: 16 + sizeof(rfile_stat_stru) */
		return n == KK_ICC_RFILE_STAT_CNF;
	return n == KK_ICC_RFILE_CNF;
}

/*
 * Compute 4-byte-aligned flush range [w_bas, w_bas + w_len) covering [sw, sw + top) modulo size (size 4-aligned).
 * Allows arbitrary byte-length RFILE replies through 4-byte-aligned kk_icc_yaz() without relaxing kk_icc_izin().
 */
static inline void kk_icc_hizali_aralik(u32 sw, u32 top, u32 size, u32 *w_bas, u32 *w_len)
{
	u32 bas = sw & ~3u;
	u32 span = (sw - bas) + top;
	u32 len = (span + 3u) & ~3u;

	if (len > size)
		len = size;
	*w_bas = bas;
	*w_len = len;
}

/* send packet header for (channel, func 0), data_send fields */
static inline void kk_icc_gon_baslik(u8 *h, u32 kanal, u32 len)
{
	u32 w[8] = { kanal << 16, len, KK_ICC_CPU_APP, 0, 0, 0, 0, 0 };
	unsigned int i;

	for (i = 0; i < KK_ICC_PAKET; i++)
		h[i] = (u8)(w[i / 4] >> (8 * (i % 4)));
}

/*
 * 4.9 fifo_put_with_header on a shadow of the data area: writes head + data at write, returns the new write index
 * (byte for byte the 4.9 wrap rules, including "write = 0 when the tail fills exactly"). Caller checked space
 * (4.9: head + data < free space).
 */
static inline u32 kk_icc_koy(u8 *alan, u32 size, u32 write, u32 read, const u8 *head, u32 hl, const u8 *data, u32 dl)
{
	s32 tail = read > write ? (s32)(read - write) : (s32)(size - write);

	if (tail < (s32)hl) {
		memcpy(alan + write, head, (u32)tail);
		memcpy(alan, head + tail, hl - (u32)tail);
		write = hl - (u32)tail;
		tail = 0;
	} else {
		memcpy(alan + write, head, hl);
		tail -= (s32)hl;
		write = tail == 0 ? 0 : write + hl;
	}
	if (tail == 0 || tail > (s32)dl) {
		memcpy(alan + write, data, dl);
		write += dl;
	} else {
		memcpy(alan + write, data, (u32)tail);
		memcpy(alan, data + tail, dl - (u32)tail);
		write = dl - (u32)tail;
	}
	return write == size ? 0 : write;
}

/* identity mask for logs: digit runs >= 8 become 'X' (kural 22) */
static inline void kk_icc_maskele(char *s)
{
	unsigned int i, j, n = 0;

	for (i = 0;; i++) {
		if (s[i] >= '0' && s[i] <= '9') {
			n++;
			continue;
		}
		if (n >= 8)
			for (j = i - n; j < i; j++)
				s[j] = 'X';
		n = 0;
		if (!s[i])
			break;
	}
}

/*
 * G112 b aşaması (plan onaylı beyaz liste; 4.9 birebir):
 *  - DRV (ICC_CHN_IFC 0, bsp_icc.h:124) func 1 IFC_RECV_FUNC_ONOFF: 4 B int DRV_START_MODE_NORMAL = 1
 *    (power_com.h:177-183; power_on.c:84-110 bsp_power_icc_send_state). Only after the CCPU asked
 *    (stCtrlMsg {E_POWER_ON_MODE_GET 0, ...}, bsp_onoff.h:60-70).
 *  - GUOM4 func 0: VOS message as V_SendMsgByICC sends it (v_msg.c:1147-1170: the message from VOS_MSG_HEADER on,
 *    ulLength + 20 bytes). DRV_AGENT_VERSION_QRY_REQ: MN_APP_REQ_MSG_STRU (AtMnInterface.h:299-311) 32 B,
 *    sender WUEPS_PID_AT 65549 (VosPidDef.h:757), receiver I0_WUEPS_PID_DRV_AGENT 194 (:594), cpu ids 0
 *    (ATSndMsg.c:69-89), ulLength 12, usMsgName 0x0048 (TafDrvAgent.h:507), clientId 0, opId 0.
 *  - TAF_MMA_PHONE_MODE_QRY_REQ (optional): 32 B (TafAppMma.h:4827-4832), sender WUEPS_PID_TAF 152 as
 *    TAF_MMA_QryPhoneModeReq does (TafMmaApi.c:620-665), receiver I0_WUEPS_PID_MMA 157 (VosPidDef.h:557),
 *    ulLength 12, ulMsgName 0x102F (TafAppMma.h:251, 329), stCtrl {ulModuleId 65549, clientId 0, opId 0}.
 * Nothing that changes the phone mode or the radio is in this list.
 */
#define KK_ICC_PID_AT		65549u
#define KK_ICC_PID_DRV_AGENT	194u
#define KK_ICC_PID_TAF		152u
#define KK_ICC_PID_MMA		157u
#define KK_ICC_SURUM_REQ	0x0048u
#define KK_ICC_SURUM_CNF	0x0047u
#define KK_ICC_MOD_REQ		0x102fu
#define KK_ICC_MOD_CNF		0x1030u
#define KK_ICC_ONOFF_FUNC	1u
#define KK_ICC_VOS_BOY		32u

static inline void kk_icc_u32(u8 *b, u32 v)
{
	b[0] = (u8)v;
	b[1] = (u8)(v >> 8);
	b[2] = (u8)(v >> 16);
	b[3] = (u8)(v >> 24);
}

static inline u32 kk_icc_oku32(const u8 *b)
{
	return (u32)b[0] | ((u32)b[1] << 8) | ((u32)b[2] << 16) | ((u32)b[3] << 24);
}

/* ONOFF reply payload: int DRV_START_MODE_NORMAL */
static inline u32 kk_icc_onoff_yanit(u8 *d)
{
	kk_icc_u32(d, 1);
	return 4;
}

/* DRV ONOFF question? payload of a DRV func 1 packet: stCtrlMsg {pwr_type 0 = E_POWER_ON_MODE_GET, mode, reason} */
static inline int kk_icc_onoff_soru(u32 func, const u8 *p, u32 n)
{
	return func == KK_ICC_ONOFF_FUNC && n == 12 && kk_icc_oku32(p) == 0;
}

static inline u32 kk_icc_vos_surum(u8 *m)
{
	memset(m, 0, KK_ICC_VOS_BOY);
	kk_icc_u32(m + 4, KK_ICC_PID_AT);
	kk_icc_u32(m + 12, KK_ICC_PID_DRV_AGENT);
	kk_icc_u32(m + 16, KK_ICC_VOS_BOY - 20);
	kk_icc_u32(m + 20, KK_ICC_SURUM_REQ);	/* usMsgName (u16) + aucReserve1[2] = 0 */
	return KK_ICC_VOS_BOY;
}

static inline u32 kk_icc_vos_mod(u8 *m)
{
	memset(m, 0, KK_ICC_VOS_BOY);
	kk_icc_u32(m + 4, KK_ICC_PID_TAF);
	kk_icc_u32(m + 12, KK_ICC_PID_MMA);
	kk_icc_u32(m + 16, KK_ICC_VOS_BOY - 20);
	kk_icc_u32(m + 20, KK_ICC_MOD_REQ);
	kk_icc_u32(m + 24, KK_ICC_PID_AT);	/* stCtrl.ulModuleId; clientId 0, opId 0 */
	return KK_ICC_VOS_BOY;
}

/*
 * G113 c aşaması (plan onaylı; yalnız salt sorgular; g112/modem/C-ASAMA.md, 4.9 birebir):
 *  - CERSSI_QRY_REQ 0x1049 (TafAppMma.h:365) 32 B: MMA tipi, 152 -> 157, stCtrl.ulModuleId 65549.
 *  - ATTACH_STATUS_QRY_REQ 0x109A (:471) 36 B, enDomainType @32 = CS_PS (2).
 *  - PIN durumu: MN_APP_REQ usMsgName 3 (TAF_MSG_MMA_OP_PIN_REQ), 65549 -> 157, 48 B, CmdType @28 = 0x30
 *    (QUERY), PinType @29 = 0xFF; whole 48 bytes compared (same message carries VERIFY/CHANGE otherwise).
 *  REG_STATE_QRY and every SET message stay out.
 */
#define KK_ICC_SINYAL_REQ	0x1049u
#define KK_ICC_KAYIT_REQ	0x109au
#define KK_ICC_BOY_KAYIT	36u
#define KK_ICC_BOY_PIN		48u
#ifdef CONFIG_KK_MODEM_M5B
#define KK_ICC_VOS_MAX		372u
#else
#define KK_ICC_VOS_MAX		48u
#endif

#ifdef CONFIG_KK_MODEM_M5A
/*
 * G172 M-5a (zero-TX antenna/PA telemetry gate; 4.9 byte-exact):
 *  - PHONE_MODE_SET TXOFF (PhMode=2) / MINI (PhMode=0) ONLY: 36 B, 152 -> 157, 0x1004.
 *    FULL (1), RXOFF (3), RFOFF (4), PhReset!=0 are NOT allow-listed -> -EPERM.
 *  - ID_TAFAGENT_MTA_GET_ANT_STATE_REQ 0x1006: 24 B, 65554 (TAFAGENT) -> 209 (MTA).
 *  - DRV_AGENT_CHIPTEMP_QRY_REQ 0x0098: 32 B, 65549 (AT) -> 194 (DRV_AGENT).
 */
#define KK_ICC_PID_TAFAGENT	65554u
#define KK_ICC_PID_MTA		209u
#define KK_ICC_PHMODE_SET_REQ	0x1004u
#define KK_ICC_PHMODE_MINI	0u
#ifdef CONFIG_KK_MODEM_M5A2
#define KK_ICC_PHMODE_FULL	1u
#define KK_ICC_SYSINFO_REQ	0x106bu
#endif
#define KK_ICC_PHMODE_TXOFF	2u
#define KK_ICC_ANTSTATE_REQ	0x1006u
#define KK_ICC_CHIPTEMP_REQ	0x0098u
#define KK_ICC_BOY_ANTSTATE	24u
#define KK_ICC_BOY_PHMODE	36u
#endif

#ifdef CONFIG_KK_MODEM_M5B
/*
 * G177 M-5b (SIM 4G LTE + DSM PDP data call; 4.9 byte-exact):
 *  - SYSCFGEX LTE-only (0x1006, 84 B, 152 -> 157): RAM-only RAT=LTE (2).
 *  - PS ATTACH (0x1098, 36 B, 152 -> 157): TAF_MMA_ATTACH_TYPE_GPRS (1).
 *  - DSM CALL_ORIG (0x0051, 372 B, 152 -> 308 DSM): cid=1, pdp=IPv4(1)/IPv4v6(3),
 *    initial(1), emergency=0, rmnetId=PS_IFACE_ID_RMNET0(2), safe APN only.
 *  - DSM CALL_END (0x0052, 36 B, 152 -> 308 DSM): cid=1, normal(0).
 * Voice, SMS TX, USSD, PIN write, and emergency calls are NOT allow-listed.
 */
#define KK_ICC_PID_DSM		308u
#define KK_ICC_SYSCFG_SET_REQ	0x1006u
#define KK_ICC_ATTACH_REQ	0x1098u
#define KK_ICC_CALL_ORIG_REQ	0x0051u
#define KK_ICC_CALL_END_REQ	0x0052u
#define KK_ICC_BOY_SYSCFG	84u
#define KK_ICC_BOY_ATTACH	36u
#define KK_ICC_BOY_CALL_ORIG	372u
#define KK_ICC_BOY_CALL_END	36u
#define KK_ICC_RMNET0_IFACE	2u	/* PS_IFACE_ID_RMNET0 = 2 */
#define KK_ICC_APN_MAX		63u
#endif

static inline u32 kk_icc_vos_mma(u8 *m, u32 boy, u32 ad)
{
	memset(m, 0, boy);
	kk_icc_u32(m + 4, KK_ICC_PID_TAF);
	kk_icc_u32(m + 12, KK_ICC_PID_MMA);
	kk_icc_u32(m + 16, boy - 20);
	kk_icc_u32(m + 20, ad);
	kk_icc_u32(m + 24, KK_ICC_PID_AT);
	return boy;
}

static inline u32 kk_icc_vos_sinyal(u8 *m)
{
	return kk_icc_vos_mma(m, KK_ICC_VOS_BOY, KK_ICC_SINYAL_REQ);
}

static inline u32 kk_icc_vos_kayit(u8 *m)
{
	kk_icc_vos_mma(m, KK_ICC_BOY_KAYIT, KK_ICC_KAYIT_REQ);
	m[32] = 2;				/* CS_PS */
	return KK_ICC_BOY_KAYIT;
}

static inline u32 kk_icc_vos_pin(u8 *m)
{
	memset(m, 0, KK_ICC_BOY_PIN);
	kk_icc_u32(m + 4, KK_ICC_PID_AT);
	kk_icc_u32(m + 12, KK_ICC_PID_MMA);
	kk_icc_u32(m + 16, KK_ICC_BOY_PIN - 20);
	m[20] = 3;				/* usMsgName TAF_MSG_MMA_OP_PIN_REQ */
	m[28] = 0x30;				/* TAF_PIN_QUERY */
	m[29] = 0xff;				/* TAF_SIM_NON */
	return KK_ICC_BOY_PIN;
}

#ifdef CONFIG_KK_MODEM_M5A
static inline u32 kk_icc_vos_txoff(u8 *m)
{
	kk_icc_vos_mma(m, KK_ICC_BOY_PHMODE, KK_ICC_PHMODE_SET_REQ);
	m[32] = KK_ICC_PHMODE_TXOFF;		/* TAF_PH_MODE_TXOFF = 2 (RX only, TX RF off) */
	m[33] = 0;				/* PhReset = 0 */
	return KK_ICC_BOY_PHMODE;
}

static inline u32 kk_icc_vos_mini(u8 *m)
{
	kk_icc_vos_mma(m, KK_ICC_BOY_PHMODE, KK_ICC_PHMODE_SET_REQ);
	m[32] = KK_ICC_PHMODE_MINI;		/* TAF_PH_MODE_MINI = 0 */
	m[33] = 0;				/* PhReset = 0 */
	return KK_ICC_BOY_PHMODE;
}

#ifdef CONFIG_KK_MODEM_M5A2
/* G175 M-5a2: SIM-less FULL (PhMode=1, PhReset=0) + SYSINFOEX_QRY_REQ (0x106B, ulSysInfoExFlag=1) */
static inline u32 kk_icc_vos_full(u8 *m)
{
	kk_icc_vos_mma(m, KK_ICC_BOY_PHMODE, KK_ICC_PHMODE_SET_REQ);
	m[32] = KK_ICC_PHMODE_FULL;		/* TAF_PH_MODE_FULL = 1 */
	m[33] = 0;				/* PhReset = 0 */
	return KK_ICC_BOY_PHMODE;
}

static inline u32 kk_icc_vos_sysinfoex(u8 *m)
{
	kk_icc_vos_mma(m, KK_ICC_BOY_KAYIT, KK_ICC_SYSINFO_REQ);
	kk_icc_u32(m + 32, 1u);			/* ulSysInfoExFlag = 1 (^SYSINFOEX) */
	return KK_ICC_BOY_KAYIT;
}
#endif

static inline u32 kk_icc_vos_antstate(u8 *m)
{
	memset(m, 0, KK_ICC_BOY_ANTSTATE);
	kk_icc_u32(m + 4, KK_ICC_PID_TAFAGENT);
	kk_icc_u32(m + 12, KK_ICC_PID_MTA);
	kk_icc_u32(m + 16, KK_ICC_BOY_ANTSTATE - 20);
	kk_icc_u32(m + 20, KK_ICC_ANTSTATE_REQ);
	return KK_ICC_BOY_ANTSTATE;
}

static inline u32 kk_icc_vos_chiptemp(u8 *m)
{
	memset(m, 0, KK_ICC_VOS_BOY);
	kk_icc_u32(m + 4, KK_ICC_PID_AT);
	kk_icc_u32(m + 12, KK_ICC_PID_DRV_AGENT);
	kk_icc_u32(m + 16, KK_ICC_VOS_BOY - 20);
	kk_icc_u32(m + 20, KK_ICC_CHIPTEMP_REQ);
	return KK_ICC_VOS_BOY;
}
#endif

#ifdef CONFIG_KK_MODEM_M5B
static inline int kk_icc_apn_gecerli(const char *apn, u32 *out_len)
{
	u32 i = 0;

	if (!apn) {
		if (out_len)
			*out_len = 0;
		return 1;
	}
	for (i = 0; apn[i]; i++) {
		char c = apn[i];

		if (i >= KK_ICC_APN_MAX)
			return 0;
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		      (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_'))
			return 0;
	}
	if (out_len)
		*out_len = i;
	return 1;
}

static inline u32 kk_icc_vos_syscfg_lte(u8 *m)
{
	kk_icc_vos_mma(m, KK_ICC_BOY_SYSCFG, KK_ICC_SYSCFG_SET_REQ);
	m[32] = 4;				/* TAF_MMA_ROAM_UNCHANGE */
	m[33] = 2;				/* TAF_MMA_SERVICE_DOMAIN_CS_PS */
	m[34] = 0;				/* TAF_MMA_USER_SET_PRIO_AUTO */
	m[35] = 0;				/* enRatCfgNoChangeType = 0 */
	m[36] = 1;				/* stMultiModeRatCfg.ucRatNum = 1 */
	m[37] = 2;				/* TAF_MMA_RAT_LTE = 2 */
	kk_icc_u32(m + 44, 0x40000000u);	/* stGuBand.ulBandLow = NO_CHANGE */
	kk_icc_u32(m + 52, 0x40000000u);	/* stLBand.aulBandInfo[0] = NO_CHANGE */
	return KK_ICC_BOY_SYSCFG;
}

static inline u32 kk_icc_vos_attach(u8 *m)
{
	kk_icc_vos_mma(m, KK_ICC_BOY_ATTACH, KK_ICC_ATTACH_REQ);
	m[32] = 1;				/* TAF_MMA_ATTACH_TYPE_GPRS (PS) */
	return KK_ICC_BOY_ATTACH;
}

static inline u32 kk_icc_vos_call_orig(u8 *m, const char *apn, u8 pdp_type)
{
	u32 alen = 0, bitop = (1u << 0) | (1u << 5);	/* bitOpAuthType | bitOpReqType */

	if (pdp_type != 1u && pdp_type != 3u)
		return 0;
	if (!kk_icc_apn_gecerli(apn, &alen))
		return 0;
	memset(m, 0, KK_ICC_BOY_CALL_ORIG);
	kk_icc_u32(m + 4, KK_ICC_PID_TAF);
	kk_icc_u32(m + 12, KK_ICC_PID_DSM);
	kk_icc_u32(m + 16, KK_ICC_BOY_CALL_ORIG - 20);
	kk_icc_u32(m + 20, KK_ICC_CALL_ORIG_REQ);
	kk_icc_u32(m + 24, KK_ICC_PID_AT);	/* stCtrl.ulModuleId; clientId=0, opId=0 */
	if (alen > 0) {
		bitop |= (1u << 1);		/* bitOpApn */
		memcpy(m + 40, apn, alen);
	}
	kk_icc_u32(m + 32, bitop);
	m[36] = 1;				/* ucCid = 1 */
	m[37] = 0;				/* enAuthType = NONE */
	m[38] = pdp_type;			/* 1=IPv4, 3=IPv4v6 */
	m[39] = 1;				/* enPdpRequestType = initial */
	m[364 + 7] = KK_ICC_RMNET0_IFACE;	/* offset 32+339=371: ucRmnetId = PS_IFACE_ID_RMNET0 (2) */
	return KK_ICC_BOY_CALL_ORIG;
}

static inline u32 kk_icc_vos_call_end(u8 *m)
{
	memset(m, 0, KK_ICC_BOY_CALL_END);
	kk_icc_u32(m + 4, KK_ICC_PID_TAF);
	kk_icc_u32(m + 12, KK_ICC_PID_DSM);
	kk_icc_u32(m + 16, KK_ICC_BOY_CALL_END - 20);
	kk_icc_u32(m + 20, KK_ICC_CALL_END_REQ);
	kk_icc_u32(m + 24, KK_ICC_PID_AT);
	m[32] = 1;				/* ucCid = 1 */
	m[33] = 0;				/* TAF_PS_CALL_END_CAUSE_NORMAL */
	return KK_ICC_BOY_CALL_END;
}
#endif

/* byte-exact allow list for anything sent on DRV / GUOM4 (kanal = ICC channel id, func) */
static inline int kk_icc_gonder_izin(u32 kanal, u32 func, const u8 *d, u32 n)
{
	u8 b[KK_ICC_VOS_MAX];

	if (kanal == 0 && func == KK_ICC_ONOFF_FUNC && n == 4)
		return kk_icc_onoff_yanit(b) == 4 && !memcmp(b, d, 4);
#ifdef CONFIG_KK_MODEM_M5A
	if (kanal == 7 && func == 0 && n == KK_ICC_BOY_ANTSTATE)
		return kk_icc_vos_antstate(b) == n && !memcmp(b, d, n);
#endif
	if (kanal == 7 && func == 0 && n == KK_ICC_VOS_BOY) {
		kk_icc_vos_surum(b);
		if (!memcmp(b, d, n))
			return 1;
		kk_icc_vos_mod(b);
		if (!memcmp(b, d, n))
			return 1;
		kk_icc_vos_sinyal(b);
		if (!memcmp(b, d, n))
			return 1;
#ifdef CONFIG_KK_MODEM_M5A
		kk_icc_vos_chiptemp(b);
		if (!memcmp(b, d, n))
			return 1;
#endif
		return 0;
	}
	if (kanal == 7 && func == 0 && n == KK_ICC_BOY_KAYIT) {
		if (kk_icc_vos_kayit(b) == n && !memcmp(b, d, n))
			return 1;
#ifdef CONFIG_KK_MODEM_M5A
		if (kk_icc_vos_txoff(b) == n && !memcmp(b, d, n))
			return 1;
		if (kk_icc_vos_mini(b) == n && !memcmp(b, d, n))
			return 1;
#endif
#ifdef CONFIG_KK_MODEM_M5A2
		if (kk_icc_vos_full(b) == n && !memcmp(b, d, n))
			return 1;
		if (kk_icc_vos_sysinfoex(b) == n && !memcmp(b, d, n))
			return 1;
#endif
#ifdef CONFIG_KK_MODEM_M5B
		if (kk_icc_vos_attach(b) == n && !memcmp(b, d, n))
			return 1;
		if (kk_icc_vos_call_end(b) == n && !memcmp(b, d, n))
			return 1;
#endif
		return 0;
	}
	if (kanal == 7 && func == 0 && n == KK_ICC_BOY_PIN)
		return kk_icc_vos_pin(b) == n && !memcmp(b, d, n);
#ifdef CONFIG_KK_MODEM_M5B
	if (kanal == 7 && func == 0 && n == KK_ICC_BOY_SYSCFG)
		return kk_icc_vos_syscfg_lte(b) == n && !memcmp(b, d, n);
	if (kanal == 7 && func == 0 && n == KK_ICC_BOY_CALL_ORIG) {
		char apn[KK_ICC_APN_MAX + 1];
		u32 j;

		for (j = 0; j < KK_ICC_APN_MAX && d[40 + j]; j++)
			apn[j] = (char)d[40 + j];
		apn[j] = 0;
		if (d[40 + j] != 0)
			return 0;
		return kk_icc_vos_call_orig(b, apn, d[38]) == n && !memcmp(b, d, n);
	}
#endif
	return 0;
}

/* send packet header for (channel, func) */
static inline void kk_icc_gon_baslik_f(u8 *h, u32 kanal, u32 func, u32 len)
{
	u32 w[8] = { (kanal << 16) | func, len, KK_ICC_CPU_APP, 0, 0, 0, 0, 0 };
	unsigned int i;

	for (i = 0; i < KK_ICC_PAKET; i++)
		h[i] = (u8)(w[i / 4] >> (8 * (i % 4)));
}

#endif
