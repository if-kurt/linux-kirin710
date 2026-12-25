/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G160-A: Kirin 710 IOMCU (Sensorhub) AO-IPC protokol yardimcilari.
 * - 4.9 inputhub/kirin710 (protocol.h, contexthub_route.c, sensor_config.c) ile birebir.
 * - Yalniz TAG_ACCEL (0x01), TAG_I2C (0x83) salt okuma ve TAG_SYS (0x8A) desteklenir;
 *   diger sensorler, PMIC ve iomcu_crgctrl yazmalari yoktur.
 */
#ifndef KK_IOMCU_ACCEL_PROT_H
#define KK_IOMCU_ACCEL_PROT_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/string.h>
#else
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;
#endif

#define KK_SH_STARTUP_CMD	0x00070001u
#define KK_SH_MAX_SEND_LEN	32u
#define KK_SH_LINK_BUF_MAX	512u

#define KK_SH_TAG_ACCEL		0x01u
#define KK_SH_TAG_I2C		0x83u
#define KK_SH_TAG_SYS		0x8Au
#define KK_SH_TAG_END		0xFFu

#define KK_SH_CMD_OPEN_REQ	0x01u
#define KK_SH_CMD_CLOSE_REQ	0x03u
#define KK_SH_CMD_INTERVAL_REQ	0x05u
#define KK_SH_CMD_CONFIG_REQ	0x07u
#define KK_SH_CMD_DATA_REQ	0x1Fu
#define KK_SH_CMD_I2C_TRANS_REQ	0x29u
#define KK_SH_CMD_I2C_TRANS_RSP	0x2Au
#define KK_SH_CMD_SYS_STAT_REQ	0x2Bu
#define KK_SH_CMD_SYS_DYNL_REQ	0x2Du
#define KK_SH_CMD_SYS_DYNL_RSP	0x2Eu

#define KK_SH_SUBCMD_SET_PARAM	0x02u

#define KK_SH_ST_MINSYSREADY	2u
#define KK_SH_ST_MCUREADY	4u

#define KK_SH_FILE_BASIC_APP	0u
#define KK_SH_FILE_BMI160_ACC	33u
#define KK_SH_FILE_LSM6DS3_ACC	34u

struct kk_sh_pkt_hdr {
	u8 tag;
	u8 cmd;
	u8 resp;
	u8 partial_order;
	u16 tranid;
	u16 length;
} __attribute__((packed));

struct kk_sh_part_hdr {
	u8 tag;
	u8 partial_order;
} __attribute__((packed));

struct kk_sh_pkt_resp {
	struct kk_sh_pkt_hdr hd;
	u32 err_no;
} __attribute__((packed));

struct kk_sh_sys_stat {
	struct kk_sh_pkt_hdr hd;
	u16 status;
	u16 version;
} __attribute__((packed));

struct kk_sh_i2c_req {
	struct kk_sh_pkt_hdr hd;
	u8 busid;
	u32 i2c_addr;
	u16 rx_len;
	u16 tx_len;
	u8 tx[4];
} __attribute__((packed));

struct kk_sh_dynload_req {
	struct kk_sh_pkt_hdr hd;
	u8 end;
	u8 file_count;
	u16 file_list[4];
} __attribute__((packed));

struct kk_sh_interval_req {
	struct kk_sh_pkt_hdr hd;
	u32 period;
	u32 batch_count;
	u8 mode;
	u8 reserved[3];
} __attribute__((packed));

/* 4.9 g_sensor_platform_data (sensor_detect.h) birebir duzen (82 B) */
struct kk_sh_acc_cfg {
	u8 bus_type;
	u8 bus_num;
	u8 disable_sample_thread;
	u8 rsv0;
	u32 i2c_addr;
	u8 axis_map_x;
	u8 axis_map_y;
	u8 axis_map_z;
	u8 negate_x;
	u8 negate_y;
	u8 negate_z;
	u8 used_int_pin;
	u8 gpio_int1;
	u8 gpio_int2;
	u8 gpio_int2_sh;
	u16 poll_interval;
	s32 offset_x;
	s32 offset_y;
	s32 offset_z;
	s32 sensitivity_x;
	s32 sensitivity_y;
	s32 sensitivity_z;
	u8 device_type;
	u8 calibrate_style;
	u8 calibrate_way;
	u8 rsv1;
	u16 x_cal_thr;
	u16 y_cal_thr;
	u16 z_cal_thr;
	u8 wakeup_dur;
	u8 extend_data[32];
} __attribute__((packed));

struct kk_sh_common_data {
	struct kk_sh_pkt_hdr hd;
	u16 data_flag;
	u16 cnt;
	u16 len_element;
	u16 sample_rate;
	u64 timestamp;
} __attribute__((packed));

struct kk_sh_xyz {
	s32 x;
	s32 y;
	s32 z;
	u32 accuracy;
} __attribute__((packed));

struct kk_sh_linker {
	int partial_order;
	unsigned int total_len;
	unsigned int offset;
	u32 err_cnt;
	u8 buf[KK_SH_LINK_BUF_MAX];
};

static inline void kk_sh_linker_sifirla(struct kk_sh_linker *lk)
{
	lk->partial_order = -1;
	lk->total_len = 0;
	lk->offset = 0;
}

/* 4.9 normalpack() birebir: tam paket geldiginde paket adresini, yarim/hatada NULL doner */
static inline const struct kk_sh_pkt_hdr *kk_sh_birles(struct kk_sh_linker *lk,
						       const u8 *chunk, unsigned int clen)
{
	const struct kk_sh_pkt_hdr *hd = (const struct kk_sh_pkt_hdr *)chunk;

	if (!lk || !chunk || clen < sizeof(struct kk_sh_part_hdr))
		return NULL;
	if (hd->tag >= 1u && hd->tag < KK_SH_TAG_END && clen >= sizeof(*hd) &&
	    hd->length <= (KK_SH_LINK_BUF_MAX - sizeof(*hd))) {
		unsigned int tot = (unsigned int)hd->length + (unsigned int)sizeof(*hd);

		if (tot > clen) {
			if (clen > sizeof(lk->buf))
				goto hata;
			lk->total_len = tot;
			lk->partial_order = hd->partial_order;
			memcpy(lk->buf, chunk, clen);
			lk->offset = clen;
			return NULL;
		}
		memcpy(lk->buf, chunk, tot);
		lk->partial_order = -1;
		lk->total_len = tot;
		lk->offset = tot;
		return (const struct kk_sh_pkt_hdr *)lk->buf;
	}
	if (hd->tag == KK_SH_TAG_END && lk->partial_order >= 0) {
		const struct kk_sh_part_hdr *ph = (const struct kk_sh_part_hdr *)chunk;
		unsigned int dlen = clen - (unsigned int)sizeof(*ph);

		if (ph->partial_order == (u8)(lk->partial_order + 1) &&
		    lk->offset + dlen <= sizeof(lk->buf)) {
			lk->partial_order++;
			memcpy(lk->buf + lk->offset, chunk + sizeof(*ph), dlen);
			lk->offset += dlen;
			if (lk->offset >= lk->total_len) {
				lk->partial_order = -1;
				return (const struct kk_sh_pkt_hdr *)lk->buf;
			}
			return NULL;
		}
	}
hata:
	lk->err_cnt++;
	kk_sh_linker_sifirla(lk);
	return NULL;
}

/* 4.9 unpack() birebir: paketi <= 32 B parcalara bolup cb() ile gonderir */
typedef int (*kk_sh_chunk_tx_cb)(const u8 *chunk, unsigned int len, void *ctx);

static inline int kk_sh_parcala_gonder(void *pkt_buf, unsigned int total_len,
				       u8 *partial_order, kk_sh_chunk_tx_cb cb, void *ctx)
{
	struct kk_sh_pkt_hdr *hd = (struct kk_sh_pkt_hdr *)pkt_buf;
	u8 part[KK_SH_MAX_SEND_LEN];
	unsigned int off;
	int r;

	if (!pkt_buf || total_len < sizeof(*hd) || !partial_order || !cb)
		return -22;
	hd->partial_order = (*partial_order)++;
	if (total_len <= KK_SH_MAX_SEND_LEN)
		return cb((const u8 *)pkt_buf, total_len, ctx);

	r = cb((const u8 *)pkt_buf, KK_SH_MAX_SEND_LEN, ctx);
	if (r)
		return r;
	for (off = KK_SH_MAX_SEND_LEN; off < total_len;
	     off += (KK_SH_MAX_SEND_LEN - sizeof(struct kk_sh_part_hdr))) {
		unsigned int k = total_len - off;

		if (k > KK_SH_MAX_SEND_LEN - sizeof(struct kk_sh_part_hdr))
			k = KK_SH_MAX_SEND_LEN - sizeof(struct kk_sh_part_hdr);
		memset(part, 0, sizeof(part));
		part[0] = KK_SH_TAG_END;
		part[1] = (*partial_order)++;
		memcpy(part + sizeof(struct kk_sh_part_hdr), (const u8 *)pkt_buf + off, k);
		r = cb(part, KK_SH_MAX_SEND_LEN, ctx);
		if (r)
			return r;
	}
	return 0;
}

static inline unsigned int kk_sh_i2c_oku_paket(struct kk_sh_i2c_req *req, u16 tranid,
					       u8 bus, u8 addr, u8 reg_off)
{
	memset(req, 0, sizeof(*req));
	req->hd.tag = KK_SH_TAG_I2C;
	req->hd.cmd = KK_SH_CMD_I2C_TRANS_REQ;
	req->hd.resp = 1u;
	req->hd.tranid = tranid;
	req->busid = bus;
	req->i2c_addr = addr;
	req->rx_len = 1u;
	req->tx_len = 1u;
	req->tx[0] = reg_off;
	req->hd.length = (u16)(1u + 4u + 2u + 2u + 1u); /* busid+addr+rx_len+tx_len+tx[0] = 10 B */
	return (unsigned int)sizeof(req->hd) + req->hd.length;
}

static inline unsigned int kk_sh_dynload_paket(struct kk_sh_dynload_req *req, u16 tranid,
					       u16 accel_file_id)
{
	memset(req, 0, sizeof(*req));
	req->hd.tag = KK_SH_TAG_SYS;
	req->hd.cmd = KK_SH_CMD_SYS_DYNL_REQ;
	req->hd.resp = 1u;
	req->hd.tranid = tranid;
	req->end = 1u;
	req->file_count = 2u;
	req->file_list[0] = KK_SH_FILE_BASIC_APP;
	req->file_list[1] = accel_file_id;
	req->hd.length = (u16)(2u + 2u * sizeof(u16)); /* 6 B */
	return (unsigned int)sizeof(req->hd) + req->hd.length;
}

static inline int kk_sh_accel_veri_coz(const struct kk_sh_pkt_hdr *hd, s32 *x, s32 *y, s32 *z)
{
	const struct kk_sh_common_data *cd;
	const struct kk_sh_xyz *xyz;

	if (!hd || hd->tag != KK_SH_TAG_ACCEL || hd->cmd != KK_SH_CMD_DATA_REQ)
		return 0;
	if (hd->length + sizeof(*hd) < sizeof(*cd) + sizeof(*xyz))
		return 0;
	cd = (const struct kk_sh_common_data *)hd;
	if (cd->cnt == 0)
		return 0;
	xyz = (const struct kk_sh_xyz *)((const u8 *)hd + sizeof(*cd));
	if (x) *x = xyz->x;
	if (y) *y = xyz->y;
	if (z) *z = xyz->z;
	return 1;
}

#endif /* KK_IOMCU_ACCEL_PROT_H */
