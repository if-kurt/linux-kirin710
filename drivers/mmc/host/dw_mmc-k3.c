// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (c) 2013 Linaro Ltd.
 * Copyright (c) 2013 HiSilicon Limited.
 */

#include <linux/bitops.h>
#include <linux/bitfield.h>
#include <linux/clk.h>
#include <linux/mfd/syscon.h>
#include <linux/mmc/host.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>

#include "dw_mmc.h"
#include "dw_mmc-pltfm.h"

/*
 * hi6220 sd only support io voltage 1.8v and 3v
 * Also need config AO_SCTRL_SEL18 accordingly
 */
#define AO_SCTRL_SEL18		BIT(10)
#define AO_SCTRL_CTRL3		0x40C

#define DWMMC_SDIO_ID 2

#define SOC_SCTRL_SCPERCTRL5    (0x314)
#define SDCARD_IO_SEL18         BIT(2)

#define SDCARD_RD_THRESHOLD  (512)

#define GENCLK_DIV (7)

#define GPIO_CLK_ENABLE                   BIT(16)
#define GPIO_CLK_DIV_MASK                 GENMASK(11, 8)
#define GPIO_USE_SAMPLE_DLY_MASK          GENMASK(13, 13)
#define UHS_REG_EXT_SAMPLE_PHASE_MASK     GENMASK(20, 16)
#define UHS_REG_EXT_SAMPLE_DRVPHASE_MASK  GENMASK(25, 21)
#define UHS_REG_EXT_SAMPLE_DLY_MASK       GENMASK(30, 26)

#define TIMING_MODE     3
#define TIMING_CFG_NUM 10

#define NUM_PHASES (40)

#define ENABLE_SHIFT_MIN_SMPL (4)
#define ENABLE_SHIFT_MAX_SMPL (12)
#define USE_DLY_MIN_SMPL (11)
#define USE_DLY_MAX_SMPL (14)

struct k3_priv {
	int ctrl_id;
	u32 cur_speed;
	u32 genclk_div;	/* Kara Kutu G62-2: GPIO[11:8]; varsayilan GENCLK_DIV */
	/* Kara Kutu G79 (SDR104): SDIO ciu CRG boleni (kapi CLKDIV6[3:0]; 7 = bugunku 202,752 MHz), SDR104 hedef boleni
	 * (0 = 180 MHz; tuning basarisizsa 1 = 90 MHz), gecerli UHS zamanlamasi ve ayarlanmis faz (-1 = yok) */
	u32 kk_bolen;
	u32 kk_uhs_bolen;
	int kk_timing;
	int kk_faz;
	struct regmap	*reg;
};

static unsigned long dw_mci_hi6220_caps[] = {
	MMC_CAP_CMD23,
	MMC_CAP_CMD23,
	0
};

struct hs_timing {
	u32 drv_phase;
	u32 smpl_dly;
	u32 smpl_phase_max;
	u32 smpl_phase_min;
};

static struct hs_timing hs_timing_cfg[TIMING_MODE][TIMING_CFG_NUM] = {
	{ /* reserved */ },
	{ /* SD */
		{7, 0, 15, 15,},  /* 0: LEGACY 400k */
		{6, 0,  4,  4,},  /* 1: MMC_HS */
		{6, 0,  3,  3,},  /* 2: SD_HS */
		{6, 0, 15, 15,},  /* 3: SDR12 */
		{6, 0,  2,  2,},  /* 4: SDR25 */
		{4, 0, 11,  0,},  /* 5: SDR50 */
		{6, 4, 15,  0,},  /* 6: SDR104 */
		{0},              /* 7: DDR50 */
		{0},              /* 8: DDR52 */
		{0},              /* 9: HS200 */
	},
	{ /* SDIO */
		{7, 0, 15, 15,},  /* 0: LEGACY 400k */
		{0},              /* 1: MMC_HS */
		{6, 0, 15, 15,},  /* 2: SD_HS */
		{6, 0, 15, 15,},  /* 3: SDR12 */
		{6, 0,  0,  0,},  /* 4: SDR25 */
		{4, 0, 13,  0,},  /* 5: SDR50  (Kara Kutu G79: 4.9 libra SDIO satiri, faz 0..13) */
		{5, 4, 17,  0,},  /* 6: SDR104 (Kara Kutu G79: 4.9 libra SDIO satiri, faz 0..17) */
		{0},              /* 7: DDR50 */
		{0},              /* 8: DDR52 */
		{0},              /* 9: HS200 */
	}
};

static void dw_mci_k3_set_ios(struct dw_mci *host, struct mmc_ios *ios)
{
	int ret;

	ret = clk_set_rate(host->ciu_clk, ios->clock);
	if (ret)
		dev_warn(host->dev, "failed to set rate %uHz\n", ios->clock);

	host->bus_hz = clk_get_rate(host->ciu_clk);
}

static const struct dw_mci_drv_data k3_drv_data = {
	.set_ios		= dw_mci_k3_set_ios,
};

static int dw_mci_hi6220_parse_dt(struct dw_mci *host)
{
	struct k3_priv *priv;

	priv = devm_kzalloc(host->dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->reg = syscon_regmap_lookup_by_phandle(host->dev->of_node,
					 "hisilicon,peripheral-syscon");
	if (IS_ERR(priv->reg))
		priv->reg = NULL;

	priv->ctrl_id = of_alias_get_id(host->dev->of_node, "mshc");
	if (priv->ctrl_id < 0)
		priv->ctrl_id = 0;

	if (priv->ctrl_id >= TIMING_MODE)
		return -EINVAL;

	host->priv = priv;
	return 0;
}

static int dw_mci_hi6220_switch_voltage(struct mmc_host *mmc, struct mmc_ios *ios)
{
	struct dw_mci_slot *slot = mmc_priv(mmc);
	struct k3_priv *priv;
	struct dw_mci *host;
	int min_uv, max_uv;
	int ret;

	host = slot->host;
	priv = host->priv;

	if (!priv || !priv->reg)
		return 0;

	if (ios->signal_voltage == MMC_SIGNAL_VOLTAGE_330) {
		ret = regmap_update_bits(priv->reg, AO_SCTRL_CTRL3,
					 AO_SCTRL_SEL18, 0);
		min_uv = 3000000;
		max_uv = 3000000;
	} else if (ios->signal_voltage == MMC_SIGNAL_VOLTAGE_180) {
		ret = regmap_update_bits(priv->reg, AO_SCTRL_CTRL3,
					 AO_SCTRL_SEL18, AO_SCTRL_SEL18);
		min_uv = 1800000;
		max_uv = 1800000;
	} else {
		dev_dbg(host->dev, "voltage not supported\n");
		return -EINVAL;
	}

	if (ret) {
		dev_dbg(host->dev, "switch voltage failed\n");
		return ret;
	}

	if (IS_ERR_OR_NULL(mmc->supply.vqmmc))
		return 0;

	ret = regulator_set_voltage(mmc->supply.vqmmc, min_uv, max_uv);
	if (ret) {
		dev_dbg(host->dev, "Regulator set error %d: %d - %d\n",
				 ret, min_uv, max_uv);
		return ret;
	}

	return 0;
}

static void dw_mci_hi6220_set_ios(struct dw_mci *host, struct mmc_ios *ios)
{
	int ret;
	unsigned int clock;

	clock = (ios->clock <= 25000000) ? 25000000 : ios->clock;

	ret = clk_set_rate(host->biu_clk, clock);
	if (ret)
		dev_warn(host->dev, "failed to set rate %uHz\n", clock);

	host->bus_hz = clk_get_rate(host->biu_clk);
}

static int dw_mci_hi6220_execute_tuning(struct dw_mci_slot *slot, u32 opcode)
{
	return 0;
}

static const struct dw_mci_drv_data hi6220_data = {
	.caps			= dw_mci_hi6220_caps,
	.num_caps		= ARRAY_SIZE(dw_mci_hi6220_caps),
	.switch_voltage		= dw_mci_hi6220_switch_voltage,
	.set_ios		= dw_mci_hi6220_set_ios,
	.parse_dt		= dw_mci_hi6220_parse_dt,
	.execute_tuning		= dw_mci_hi6220_execute_tuning,
};

static void dw_mci_hs_set_timing(struct dw_mci *host, int timing,
				     int smpl_phase)
{
	u32 drv_phase;
	u32 smpl_dly;
	u32 use_smpl_dly = 0;
	u32 enable_shift = 0;
	u32 reg_value;
	int ctrl_id;
	struct k3_priv *priv;

	priv = host->priv;
	ctrl_id = priv->ctrl_id;

	drv_phase = hs_timing_cfg[ctrl_id][timing].drv_phase;
	smpl_dly   = hs_timing_cfg[ctrl_id][timing].smpl_dly;
	if (smpl_phase == -1)
		smpl_phase = (hs_timing_cfg[ctrl_id][timing].smpl_phase_max +
			     hs_timing_cfg[ctrl_id][timing].smpl_phase_min) / 2;

	switch (timing) {
	case MMC_TIMING_UHS_SDR104:
		/* Kara Kutu G79: SDIO'da 4.9 DT use_samdly_range = <12 16> */
		if (ctrl_id == DWMMC_SDIO_ID ? (smpl_phase >= 12 && smpl_phase <= 16) :
		    (smpl_phase >= USE_DLY_MIN_SMPL && smpl_phase <= USE_DLY_MAX_SMPL))
			use_smpl_dly = 1;
		fallthrough;
	case MMC_TIMING_UHS_SDR50:
		if (smpl_phase >= ENABLE_SHIFT_MIN_SMPL &&
				smpl_phase <= ENABLE_SHIFT_MAX_SMPL)
			enable_shift = 1;
		break;
	}

	mci_writel(host, GPIO, 0x0);
	usleep_range(5, 10);

	reg_value = FIELD_PREP(UHS_REG_EXT_SAMPLE_PHASE_MASK, smpl_phase) |
		    FIELD_PREP(UHS_REG_EXT_SAMPLE_DLY_MASK, smpl_dly) |
		    FIELD_PREP(UHS_REG_EXT_SAMPLE_DRVPHASE_MASK, drv_phase);
	mci_writel(host, UHS_REG_EXT, reg_value);

	mci_writel(host, ENABLE_SHIFT, enable_shift);

	reg_value = FIELD_PREP(GPIO_CLK_DIV_MASK, priv->genclk_div) |
			     FIELD_PREP(GPIO_USE_SAMPLE_DLY_MASK, use_smpl_dly);
	mci_writel(host, GPIO, (unsigned int)reg_value | GPIO_CLK_ENABLE);

	/* We should delay 1ms wait for timing setting finished. */
	usleep_range(1000, 2000);
}

static int dw_mci_hi3660_init(struct dw_mci *host)
{
	struct k3_priv *kpriv = host->priv;

	kpriv->genclk_div = GENCLK_DIV;
	kpriv->kk_bolen = 7;
	kpriv->kk_uhs_bolen = 0;
	kpriv->kk_timing = -1;
	kpriv->kk_faz = -1;
	mci_writel(host, CDTHRCTL, SDMMC_SET_THLD(SDCARD_RD_THRESHOLD,
		    SDMMC_CARD_RD_THR_EN));

	dw_mci_hs_set_timing(host, MMC_TIMING_LEGACY, -1);
	host->bus_hz /= (GENCLK_DIV + 1);

	return 0;
}

static int dw_mci_set_sel18(struct dw_mci *host, bool set)
{
	int ret;
	unsigned int val;
	struct k3_priv *priv;

	priv = host->priv;

	val = set ? SDCARD_IO_SEL18 : 0;
	ret = regmap_update_bits(priv->reg, SOC_SCTRL_SCPERCTRL5,
				 SDCARD_IO_SEL18, val);
	if (ret) {
		dev_err(host->dev, "sel18 %u error\n", val);
		return ret;
	}

	return 0;
}

#if IS_ENABLED(CONFIG_KK_SDIO_KAPI_SDIO25)
/*
 * Kara Kutu G79 Wi-Fi-2 (SDR104/SDR50, yalniz SDIO denetcisi; UHS zamanlamasina yalniz mmc_core.kk_sdio_kip=2 ile gelinir).
 * 4.9 libra SDIO tablosu: ciu PPLL0 1 622 016 000 Hz / (CLKDIV6[3:0] + 1), GPIO[11:8] = 8 (/9):
 *   SDR104: bolen 0 -> 180,224 MHz;  SDR50 (ya da SDR104 tuning geri cekilmesi): bolen 1 -> 90,112 MHz.
 * bus_hz istenen saati (208 / 100 MHz) asmaz -> dw_mmc CLKDIV bypass. UHS disi zamanlamaya donuste bolen 7 (bugunku).
 */
#define KK_PPLL0_HZ	1622016000u
#define KK_UHS_GENCLK	8
static int kk_ayar_bayrak = -1, kk_ayar_faz = -1, kk_ayar_sayi, kk_uhs_dusus;
static unsigned int kk_uhs_hz;
module_param_named(kk_ayar_bayrak, kk_ayar_bayrak, int, 0444);
module_param_named(kk_ayar_faz, kk_ayar_faz, int, 0444);
module_param_named(kk_ayar_sayi, kk_ayar_sayi, int, 0444);
module_param_named(kk_uhs_dusus, kk_uhs_dusus, int, 0444);
module_param_named(kk_uhs_hz, kk_uhs_hz, uint, 0444);

static bool kk_k3_uhs(unsigned char timing)
{
	return timing == MMC_TIMING_UHS_SDR50 || timing == MMC_TIMING_UHS_SDR104;
}

/* CRG bolenini degistir (kapi; geri okumali). Basarida bus_hz yeni ciu'ya gore. */
static int kk_k3_bolen(struct dw_mci *host, u32 bolen)
{
	struct k3_priv *priv = host->priv;
	int r;

	if (priv->kk_bolen == bolen)
		return 0;
	r = kk_sdio_kapi_ciu_bolen(host->dev, bolen);
	if (r) {
		dev_err(host->dev, "kk: sdio: ciu bolen %u -> %u BASARISIZ (%d)\n", priv->kk_bolen, bolen, r);
		return r;
	}
	priv->kk_bolen = bolen;
	priv->kk_faz = -1;
	return 0;
}

static void kk_k3_uhs_saat(struct dw_mci *host, struct mmc_ios *ios)
{
	struct k3_priv *priv = host->priv;
	u32 bolen = ios->timing == MMC_TIMING_UHS_SDR104 ? priv->kk_uhs_bolen : 1;

	if (ios->timing == priv->kk_timing && bolen == priv->kk_bolen)
		return;	/* ayni saat/zamanlama: ayarlanmis fazi silme */
	if (kk_k3_bolen(host, bolen))
		return;	/* saat degismedi; tuning basarisiz olur -> kart birakilir */
	priv->kk_timing = ios->timing;
	priv->genclk_div = KK_UHS_GENCLK;
	dw_mci_hs_set_timing(host, ios->timing, priv->kk_faz);
	host->bus_hz = KK_PPLL0_HZ / (bolen + 1) / (KK_UHS_GENCLK + 1);
	host->current_speed = 0;
	priv->cur_speed = host->bus_hz;
	kk_uhs_hz = host->bus_hz;
	dev_info(host->dev, "kk: sdio: UHS %s istek %u Hz -> ciu bolen %u, genclk %u, kart %lu Hz\n",
		 ios->timing == MMC_TIMING_UHS_SDR104 ? "SDR104" : "SDR50", ios->clock, bolen, KK_UHS_GENCLK,
		 (unsigned long)host->bus_hz);
}
#endif

static void dw_mci_hi3660_set_ios(struct dw_mci *host, struct mmc_ios *ios)
{
	int ret;
	unsigned long wanted;
	unsigned long actual;
	struct k3_priv *priv = host->priv;

#if IS_ENABLED(CONFIG_KK_SDIO_KAPI_SDIO25)
	if (priv->ctrl_id == DWMMC_SDIO_ID && ios->clock) {
		if (kk_k3_uhs(ios->timing)) {
			kk_k3_uhs_saat(host, ios);
			return;
		}
		if (priv->kk_bolen != 7) {	/* UHS'ten cikis (yeniden tanima): bugunku ciu'ya don */
			if (kk_k3_bolen(host, 7))
				return;
			priv->kk_timing = -1;
			priv->cur_speed = 0;
		}
	}
#endif
	if (!ios->clock || ios->clock == priv->cur_speed)
		return;

	wanted = ios->clock * (GENCLK_DIV + 1);
	ret = clk_set_rate(host->ciu_clk, wanted);
	if (ret) {
		dev_err(host->dev, "failed to set rate %luHz\n", wanted);
		return;
	}
	actual = clk_get_rate(host->ciu_clk);

	/*
	 * Kara Kutu G62-2: ciu sabit saatse (DT fixed-clock, set_rate degismez) ve istenen
	 * saat wanted'a ulasmiyorsa genclk bolucusu (GPIO[11:8], ayni yazmac ve ayni yazma
	 * sirasi; yalniz alan degeri) ciu/istenen'e dusurulur: 3,2 MHz ciu + 3,2 MHz istek -> 0.
	 * wanted'a ulasan (gercek) saatte davranis eskisiyle ayni (GENCLK_DIV).
	 */
	priv->genclk_div = GENCLK_DIV;
	/*
	 * Kara Kutu G74 W1: ciu wanted'tan BUYUKSE de (sabit 202,752 MHz > 25 MHz * 8 = 200 MHz) bolucu
	 * ciu/istenen'e gore secilir: bus_hz istenen saati ASMAZ. Aksi halde bus_hz = 25,344 MHz > 25 MHz olur,
	 * dw_mmc CLKDIV=1 (cift bolme) uygular ve kart 12,672 MHz'de kalir (dw_mmc.c:1221-1229).
	 * 25 MHz istek -> div 8 -> bus_hz 22,528 MHz (bypass). 50 MHz istek -> div 4 -> 40,55 MHz (div 3 -> 50,69 MHz
	 * 50 MHz'i asar, CLKDIV=1 -> 25,3 MHz'e duser: kullanilmaz). 400 kHz / 3,2 MHz sonuclari ayni (396 kHz / 3,168 MHz).
	 * Alan 4 bit (GPIO[11:8]): tavan 15. Gercek (ayarlanabilir) saatte actual == wanted: davranis eskisiyle ayni.
	 */
	if (actual != wanted && actual >= ios->clock)
		priv->genclk_div = min_t(unsigned long, FIELD_MAX(GPIO_CLK_DIV_MASK),
					 DIV_ROUND_UP(actual, ios->clock) - 1);

	dw_mci_hs_set_timing(host, ios->timing, -1);
	host->bus_hz = actual / (priv->genclk_div + 1);
	host->current_speed = 0;
	priv->cur_speed = host->bus_hz;
}

static int dw_mci_get_best_clksmpl(unsigned int sample_flag)
{
	int i;
	int interval;
	unsigned int v;
	unsigned int len;
	unsigned int range_start = 0;
	unsigned int range_length = 0;
	unsigned int middle_range = 0;

	if (!sample_flag)
		return -EIO;

	if (~sample_flag == 0)
		return 0;

	i = ffs(sample_flag) - 1;

	/*
	* A clock cycle is divided into 32 phases,
	* each of which is represented by a bit,
	* finding the optimal phase.
	*/
	while (i < 32) {
		v = ror32(sample_flag, i);
		len = ffs(~v) - 1;

		if (len > range_length) {
			range_length = len;
			range_start = i;
		}

		interval = ffs(v >> len) - 1;
		if (interval < 0)
			break;

		i += len + interval;
	}

	middle_range = range_start + range_length / 2;
	if (middle_range >= 32)
		middle_range %= 32;

	return middle_range;
}

#if IS_ENABLED(CONFIG_KK_SDIO_KAPI_SDIO25)
/*
 * Kara Kutu G79: SDIO UHS tuning (4.9 libra gibi): faz 0..faz_azami (SDR104 17, SDR50 13), her fazda CMD19; secim en uzun
 * ARDISIK (dairesel degil) gecen pencerenin ortasi (4.9: bayrak 0x3dfff -> faz 6). Pencere < 4 faz = basarisiz.
 * SDR104 180 MHz'te basarisizsa: ciu bolen 1 (90 MHz) ile bir kez daha (kayit kk_uhs_dusus); o da olmazsa -EIO (kart birakilir).
 */
#define KK_AYAR_PENCERE_EN_AZ	4
static int kk_k3_pencere(u32 bayrak, int n)
{
	int i, bas = -1, en_bas = -1, en_uz = 0;

	for (i = 0; i <= n; i++) {
		if (i < n && (bayrak & BIT(i))) {
			if (bas < 0)
				bas = i;
		} else if (bas >= 0) {
			if (i - bas > en_uz) {
				en_uz = i - bas;
				en_bas = bas;
			}
			bas = -1;
		}
	}
	return en_uz >= KK_AYAR_PENCERE_EN_AZ ? en_bas + en_uz / 2 : -1;
}

static int kk_k3_sdio_tuning(struct dw_mci_slot *slot, u32 opcode)
{
	struct dw_mci *host = slot->host;
	struct mmc_host *mmc = slot->mmc;
	struct k3_priv *priv = host->priv;
	int timing = mmc->ios.timing, n, faz, en;
	u32 bayrak;

	if (!kk_k3_uhs(timing))
		return 0;
	n = hs_timing_cfg[DWMMC_SDIO_ID][timing].smpl_phase_max + 1;
	for (;;) {
		bayrak = 0;
		for (faz = 0; faz < n; faz++) {
			mci_writel(host, TMOUT, ~0);
			dw_mci_hs_set_timing(host, timing, faz);
			if (!mmc_send_tuning(mmc, opcode, NULL))
				bayrak |= BIT(faz);
		}
		kk_ayar_sayi++;
		kk_ayar_bayrak = bayrak;
		en = kk_k3_pencere(bayrak, n);
		dev_info(host->dev, "kk: sdio: tuning %s %lu Hz: bayrak 0x%05x (faz 0..%d) -> %s %d\n",
			 timing == MMC_TIMING_UHS_SDR104 ? "SDR104" : "SDR50", (unsigned long)host->bus_hz, bayrak, n - 1,
			 en >= 0 ? "secilen faz" : "BASARISIZ, pencere <", en >= 0 ? en : KK_AYAR_PENCERE_EN_AZ);
		if (en >= 0)
			break;
		if (timing != MMC_TIMING_UHS_SDR104 || priv->kk_uhs_bolen != 0) {
			kk_ayar_faz = -1;
			return -EIO;
		}
		/* SDR104 180 MHz basarisiz: 90 MHz'e cekil (ayni kart kipi), bir kez daha ayarla */
		priv->kk_uhs_bolen = 1;
		kk_uhs_dusus++;
		dev_warn(host->dev, "kk: sdio: SDR104 180 MHz tuning BASARISIZ -> ciu bolen 1 (90 MHz) ile yeniden\n");
		if (kk_k3_bolen(host, 1))
			return -EIO;
		priv->kk_timing = -1;
		kk_k3_uhs_saat(host, &mmc->ios);
	}
	priv->kk_faz = en;
	kk_ayar_faz = en;
	dw_mci_hs_set_timing(host, timing, en);
	return 0;
}
#endif

static int dw_mci_hi3660_execute_tuning(struct dw_mci_slot *slot, u32 opcode)
{
	int i = 0;
	struct dw_mci *host = slot->host;
	struct mmc_host *mmc = slot->mmc;
	int smpl_phase = 0;
	u32 tuning_sample_flag = 0;
	int best_clksmpl = 0;

#if IS_ENABLED(CONFIG_KK_SDIO_KAPI_SDIO25)
	if (((struct k3_priv *)host->priv)->ctrl_id == DWMMC_SDIO_ID)
		return kk_k3_sdio_tuning(slot, opcode);
#endif
	for (i = 0; i < NUM_PHASES; ++i, ++smpl_phase) {
		smpl_phase %= 32;

		mci_writel(host, TMOUT, ~0);
		dw_mci_hs_set_timing(host, mmc->ios.timing, smpl_phase);

		if (!mmc_send_tuning(mmc, opcode, NULL))
			tuning_sample_flag |= (1 << smpl_phase);
		else
			tuning_sample_flag &= ~(1 << smpl_phase);
	}

	best_clksmpl = dw_mci_get_best_clksmpl(tuning_sample_flag);
	if (best_clksmpl < 0) {
		dev_err(host->dev, "All phases bad!\n");
		return -EIO;
	}

	dw_mci_hs_set_timing(host, mmc->ios.timing, best_clksmpl);

	dev_info(host->dev, "tuning ok best_clksmpl %u tuning_sample_flag %x\n",
		 best_clksmpl, tuning_sample_flag);
	return 0;
}

static int dw_mci_hi3660_switch_voltage(struct mmc_host *mmc,
					struct mmc_ios *ios)
{
	int ret = 0;
	struct dw_mci_slot *slot = mmc_priv(mmc);
	struct k3_priv *priv;
	struct dw_mci *host;

	host = slot->host;
	priv = host->priv;

	if (!priv || !priv->reg)
		return 0;

	if (priv->ctrl_id == DWMMC_SDIO_ID)
		return 0;

	if (ios->signal_voltage == MMC_SIGNAL_VOLTAGE_330)
		ret = dw_mci_set_sel18(host, 0);
	else if (ios->signal_voltage == MMC_SIGNAL_VOLTAGE_180)
		ret = dw_mci_set_sel18(host, 1);
	if (ret)
		return ret;

	if (!IS_ERR(mmc->supply.vqmmc)) {
		ret = mmc_regulator_set_vqmmc(mmc, ios);
		if (ret < 0) {
			dev_err(host->dev, "Regulator set error %d\n", ret);
			return ret;
		}
	}

	return 0;
}

static const struct dw_mci_drv_data hi3660_data = {
	.init = dw_mci_hi3660_init,
	.set_ios = dw_mci_hi3660_set_ios,
	.parse_dt = dw_mci_hi6220_parse_dt,
	.execute_tuning = dw_mci_hi3660_execute_tuning,
	.switch_voltage  = dw_mci_hi3660_switch_voltage,
};

static const struct of_device_id dw_mci_k3_match[] = {
	{ .compatible = "hisilicon,hi3660-dw-mshc", .data = &hi3660_data, },
	{ .compatible = "hisilicon,hi4511-dw-mshc", .data = &k3_drv_data, },
	{ .compatible = "hisilicon,hi6220-dw-mshc", .data = &hi6220_data, },
	{},
};
MODULE_DEVICE_TABLE(of, dw_mci_k3_match);

static int dw_mci_k3_probe(struct platform_device *pdev)
{
	const struct dw_mci_drv_data *drv_data;
	const struct of_device_id *match;

	match = of_match_node(dw_mci_k3_match, pdev->dev.of_node);
	drv_data = match->data;

	return dw_mci_pltfm_register(pdev, drv_data);
}

static const struct dev_pm_ops dw_mci_k3_dev_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(pm_runtime_force_suspend,
				pm_runtime_force_resume)
	SET_RUNTIME_PM_OPS(dw_mci_runtime_suspend,
			   dw_mci_runtime_resume,
			   NULL)
};

static struct platform_driver dw_mci_k3_pltfm_driver = {
	.probe		= dw_mci_k3_probe,
	.remove_new	= dw_mci_pltfm_remove,
	.driver		= {
		.name		= "dwmmc_k3",
		.probe_type	= PROBE_PREFER_ASYNCHRONOUS,
		.of_match_table	= dw_mci_k3_match,
		.pm		= &dw_mci_k3_dev_pm_ops,
	},
};

module_platform_driver(dw_mci_k3_pltfm_driver);

MODULE_DESCRIPTION("K3 Specific DW-MSHC Driver Extension");
MODULE_LICENSE("GPL v2");
MODULE_ALIAS("platform:dwmmc_k3");
