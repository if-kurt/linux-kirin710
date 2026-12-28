/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G172 Modem M-5a: LPM3 HKADC ch4 (pa_0 NTC) & ch8 (antenna_board_adc)
 * pure decision/conversion helpers (shared by kernel and host unit tests).
 * Source: 4.9 drivers/hisi/adc/hisi_adc.c (HKADC_VREF=1800, HKADC_ACCURACY=0xFFF),
 *         4.9 drivers/thermal/hisi/hisi_ntc_tm_table.c (austin_pa_volt_temp_table),
 *         work/g17/dt/canli.dts:17429 (pa_0=ch4), :19628 (ant_board=ch8, [825..975] mV).
 */
#ifndef KK_M5A_HKADC_H
#define KK_M5A_HKADC_H

#define KK_M5A_HKADC_CH_PA0		4u
#define KK_M5A_HKADC_CH_CHARGER		5u
#define KK_M5A_HKADC_CH_ANT_BOARD	8u
#define KK_M5A_HKADC_VREF_MV		1800
#define KK_M5A_HKADC_MAX_RAW		4095
#define KK_M5A_ANT_MV_MIN		825
#define KK_M5A_ANT_MV_MAX		975
#define KK_M5A_PA_LIMIT_MC		55000

static inline int kk_m5a_hkadc_kanal_izin(unsigned int ch)
{
	return ch == KK_M5A_HKADC_CH_PA0 || ch == KK_M5A_HKADC_CH_CHARGER ||
	       ch == KK_M5A_HKADC_CH_ANT_BOARD;
}

static inline int kk_m5a_hkadc_raw_to_mv(int raw)
{
	if (raw < 0 || raw > KK_M5A_HKADC_MAX_RAW)
		return -1;
	return (raw * KK_M5A_HKADC_VREF_MV) / KK_M5A_HKADC_MAX_RAW;
}

static inline int kk_m5a_ant_mv_eslesti(int mv)
{
	return mv >= KK_M5A_ANT_MV_MIN && mv <= KK_M5A_ANT_MV_MAX;
}

/* 4.9 hisi_ntc_tm_table.c: austin_pa_volt_temp_table (key points every 5 C + bounds) */
static const int kk_m5a_pa_mv_c[][2] = {
	{ 44, 125}, { 51, 120}, { 59, 115}, { 68, 110}, { 79, 105},
	{ 92, 100}, {107,  95}, {125,  90}, {146,  85}, {172,  80},
	{201,  75}, {237,  70}, {278,  65}, {327,  60}, {383,  55},
	{448,  50}, {522,  45}, {605,  40}, {696,  35}, {795,  30},
	{900,  25}, {1007, 20}, {1114, 15}, {1218, 10}, {1315,  5},
	{1404,  0}, {1483, -5}, {1551,-10}, {1608,-15}, {1654,-20},
	{1691,-25}, {1719,-30}, {1742,-35}, {1758,-40},
};

/* Returns PA temperature in millidegrees C, or -999000 on invalid mv. */
static inline int kk_m5a_pa_mv_to_mc(int mv)
{
	unsigned int i, n = (unsigned int)(sizeof(kk_m5a_pa_mv_c) / sizeof(kk_m5a_pa_mv_c[0]));

	if (mv < 0 || mv > KK_M5A_HKADC_VREF_MV)
		return -999000;
	if (mv <= kk_m5a_pa_mv_c[0][0])
		return kk_m5a_pa_mv_c[0][1] * 1000;
	if (mv >= kk_m5a_pa_mv_c[n - 1][0])
		return kk_m5a_pa_mv_c[n - 1][1] * 1000;
	for (i = 0; i + 1 < n; i++) {
		int v0 = kk_m5a_pa_mv_c[i][0], t0 = kk_m5a_pa_mv_c[i][1];
		int v1 = kk_m5a_pa_mv_c[i + 1][0], t1 = kk_m5a_pa_mv_c[i + 1][1];

		if (mv >= v0 && mv <= v1) {
			if (v1 == v0)
				return t0 * 1000;
			return t0 * 1000 + ((mv - v0) * (t1 - t0) * 1000) / (v1 - v0);
		}
	}
	return -999000;
}

static inline int kk_m5a_pa_sicak_kes(int pa_mc)
{
	return pa_mc >= KK_M5A_PA_LIMIT_MC;
}

#endif
