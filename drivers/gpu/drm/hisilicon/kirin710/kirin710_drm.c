// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G87 E2-3: Kirin 710 ekran sürücüsü (DSS v320 + DW MIPI DSI 1.31a + BOE NT36682A + LM36274).
 * G87 masa + onay paketi (work/g87/E2-3-ONAY-PAKETI.md); G88 cihazda ilk ışık; G89 günlük imaj adayı.
 *
 * Hat: RCH6/D2 -> OV0 katman 0 -> CTL0 -> DBUF0 -> LDI0 -> DSI0 (DW köprüsü, platform phy_ops) -> panel.
 * MCTL/OVL/RCH yapılandırması önyükleyicinin bıraktığı gibi (devralınır); plane yalnız adres/biçim yazar.
 * Açılışta bir kez kısa sönme (G87 kararı): ilk atomic commit 4.9 açma sırasını baştan koşar.
 *
 * Sıra (4.9 dpe_on -> mipi_dsi_on -> overlay_on; kapamada tersi):
 *   CRTC atomic_enable : DBUF + LDI zamanlaması (init_dbuf/init_ldi), CRG DSI reseti bırak, panel gücü (ldo4, vsp, vsn,
 *                        reset 1/0/1) — DW'den ÖNCE
 *   DW pre_enable      : host + PHY (phy_ops.init = 4.9 test kodları), komut kipi
 *   panel prepare      : ff 10, 0x11, 0x29 (komut kipi, LP)
 *   DW enable          : video kipi; phy power_on = PHY mask kaldır (4.9 mipi_phy_mask_ctrl(false))
 *   panel enable       : 100 ms (dis-on margin), sonra arka ışık (drm_panel)
 *   CRTC atomic_flush  : plane adresi/biçimi (mutex + RCH6 flush), LDI_CTRL b0 <- 1 (single_frame_update)
 *   kapama             : arka ışık 0 -> panel disable 0x28/0x10 -> DW post_disable -> CRTC atomic_disable: panel
 *                        gücü kapat, CRG DSI reseti, LDI_CTRL b0 <- 0. DSS güç SMC'si (0xC500FFF0) ÇAĞRILMAZ.
 *
 * TEK YAZMA İŞLEVİ: k7d_yaz() — DSS (DW dahil: plat_data io_write kancası), CRG, GPIO4/5 (PL061 maskeli adres),
 * LM36274 (I2C), PMIC (ldo4). Beyaz liste kirin710-e23-karar.h. "karakutu,sahte" DT özelliğiyle donanım yerine
 * bellekteki yazmaç dosyası kullanılır (QEMU kuru koşusu; yazma izi dmesg'de "kk: iz").
 */
#include <linux/backlight.h>
#include <linux/clk.h>
#include <linux/pm_runtime.h>
#include <linux/delay.h>
#include <linux/hrtimer.h>
#include <linux/interrupt.h>
#include <linux/dma-mapping.h>
#include <linux/i2c.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/vmalloc.h>

#include <drm/bridge/dw_mipi_dsi.h>
#include <drm/drm_aperture.h>
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_atomic_uapi.h>
#include <drm/drm_crtc.h>
#include <drm/drm_drv.h>
#include <drm/drm_fb_dma_helper.h>
#include <drm/drm_fb_helper.h>
#include <linux/fb.h>
#include <drm/drm_fbdev_dma.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_atomic_helper.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include <drm/drm_vblank.h>
#include <video/mipi_display.h>

#include "kirin710-e23-karar.h"

static bool iz;	/* G89: günlük imajda kapalı (seri konsolu yavaşlatır); test: kirin710_drm.iz=1 */
module_param(iz, bool, 0644);
MODULE_PARM_DESC(iz, "log every hardware write (kk: iz)");
static bool birebir49;
module_param(birebir49, bool, 0644);
/* G90: vblank kaynağı. 1 = LDI vsync kesmesi (fırtına/hata -> 2), 2 = hrtimer benzetimi (kare süresi moddan) */
static uint vblank_kip = 1;
module_param(vblank_kip, uint, 0444);
MODULE_PARM_DESC(vblank_kip, "vblank source: 1 LDI vsync interrupt (falls back to 2), 2 hrtimer emulation");
/* G91: sahte kipte D2_ADDR0'ın gecikmeli etkinleşmesi (gölge -> etkin, N vblank sonra); yalnız kuru koşu */
static uint sahte_latch = 1;
module_param(sahte_latch, uint, 0444);
MODULE_PARM_DESC(sahte_latch, "dry run only: vblanks until a written D2 address becomes effective (1..4)");

MODULE_PARM_DESC(birebir49, "translate DW host constants to the vendor 4.9 values (F1-F9)");

#define K7D_DSS_BOY	0x81000
#define K7D_KUCUK	0x1000

struct k7d {
	struct drm_device drm;
	struct drm_plane plane;
	struct drm_crtc crtc;
	struct drm_encoder enc;
	struct device *dev;
	void __iomem *hw[K7C_HEDEF_SAYI];	/* DSS, CRG, GPIO4, GPIO5 MMIO */
	u32 *sahte[K7C_HEDEF_SAYI];		/* sahte kip yazmaç dosyaları */
	bool sahte_kip;
	struct i2c_client *lm;
	struct regmap *pmic;
	struct backlight_device *bl;
	int bl_dogrusal;
	u32 lm04_son, lm05_son;		/* G149: LM36274 0x04/0x05 durum onbellegi (0xdeadbeef = yok) */
	struct dw_mipi_dsi *dsi;
	struct dw_mipi_dsi_plat_data pd;
	bool dsi_bagli;
	bool izin;		/* G88: modeset yalnız sysfs tetiği sırasında */
	bool devralindi;	/* açılışta önyükleyici hattı "açık" okundu */
	struct drm_atomic_state *askida;	/* dpms 0 ile saklanan durum */
	struct mutex tetik_kilit;
	phys_addr_t havuz, havuz_boy;
	struct mutex yaz_kilit;
	unsigned int n_iz, n_red;
	bool ldi_acik;
	/* G90: vblank */
	int irq;
	uint vkip;			/* etkin kaynak: 1 kesme, 2 benzetim */
	bool vbl_acik;
	struct hrtimer vbl_zaman;
	struct work_struct vbl_is;
	ktime_t vbl_periyot;
	u64 n_vbl, n_kesme, n_kesme_bos;
	unsigned long firtina_jiffies;
	uint firtina_say;
	bool firtina;
	/* G91: bekleyen çevirme olayı (event_lock altında) */
	struct drm_pending_vblank_event *bekleyen;
	u32 bekleyen_adr, son_adr;
	u32 bek_erteleme;
	u64 n_olay, n_erteleme, n_zorla;
	u32 sahte_golge, sahte_golge_n;
	/* G90: uyanma parlaklığı (DPMS açışında uygulanır; /var/lib/kk-kok/ekran-parlaklik -> bekçi yazar) */
	uint uyanma;
	/* G90: ekran görüntüsü (taranan tamponun RAM kopyası; yalnız okuma) */
	struct mutex kare_kilit;
	void *kare;
	size_t kare_boy;
};

static const u32 k7d_boy[K7C_HEDEF_SAYI] = { K7D_DSS_BOY, K7D_KUCUK, K7D_KUCUK, K7D_KUCUK, 0x20, 0x100 };

/* ---------------- tek okuma / TEK YAZMA ---------------- */
static u32 k7d_oku(void *ctx, int h, u32 of)
{
	struct k7d *k = ctx;
	int v;

	if (h < 0 || h >= K7C_HEDEF_SAYI || of + 4 > k7d_boy[h] + (h >= K7C_LM ? 3 : 0))
		return 0xdeadbeef;
	if (k->sahte_kip) {
		u32 x = k->sahte[h][h >= K7C_LM ? of : of / 4];

		/* sahte: tek atımlık flush 0 okunur; DSI durumları hazır */
		if (h == K7C_DSS && (of == K7_RCH6_FLUSH_EN || of == 0x10128u))
			return 0;
		return x;
	}
	switch (h) {
	case K7C_LM:
		v = k->lm ? i2c_smbus_read_byte_data(k->lm, of) : -ENODEV;
		return v < 0 ? 0xdeadbeef : (u32)v;
	case K7C_PMIC: {
		unsigned int r;

		return (k->pmic && !regmap_read(k->pmic, of, &r)) ? r : 0xdeadbeef;
	}
	default:
		return k->hw[h] ? readl(k->hw[h] + of) : 0xdeadbeef;
	}
}

static noinline int k7d_yaz(void *ctx, int h, u32 of, u32 val)
{
	struct k7d *k = ctx;
	int r = 0;

	if (h < 0 || h >= K7C_HEDEF_SAYI || !k7c_yazma_izinli(h, of, val) ||
	    ((h == K7C_GPIO4 || h == K7C_GPIO5) && of == K7C_GPIODIR && !k7c_gpio_dir_izinli(h, k7d_oku(k, h, of), val))) {
		k->n_red++;
		dev_err(k->dev, "kk: iz RED %s 0x%05x <- 0x%08x (beyaz liste disi)\n",
			(h >= 0 && h < K7C_HEDEF_SAYI) ? k7c_hedef_ad[h] : "?", of, val);
		return -EPERM;
	}
	mutex_lock(&k->yaz_kilit);
	k->n_iz++;
	if (iz)
		dev_info(k->dev, "kk: iz %05u %s %05x %08x\n", k->n_iz, k7c_hedef_ad[h], of, val);
	if (k->sahte_kip) {
		if (h == K7C_DSS && of == K7C_VBL_MSK)	/* G90: cihazdaki uygulanmış genişlik */
			val &= K7C_VBL_MSK_GENIS;
		else if (h == K7C_DSS && of == K7C_VBL_GLB_MSK)
			val &= K7C_VBL_GLB_MSK_GENIS;
		if (h == K7C_DSS && of == K7_D2_ADDR0 && sahte_latch) {	/* G91: gölge; vblank'te etkinleşir */
			k->sahte_golge = val;
			k->sahte_golge_n = min_t(uint, sahte_latch, 4);
		} else {
			k->sahte[h][h >= K7C_LM ? of : of / 4] = val;
		}
		if (h == K7C_DSS && of == K7C_RSTZ)	/* sahte PHY: kilit + ULPS değil + 4 veri şeridi durağan (LP-11) */
			k->sahte[h][(K7C_DSI + 0xb0) / 4] = (val & 1) ? (0x1529 | K7C_PHY_DURAGAN4) : 0;
	} else {
		switch (h) {
		case K7C_LM:
			r = k->lm ? i2c_smbus_write_byte_data(k->lm, of, val) : -ENODEV;
			break;
		case K7C_PMIC:
			r = -EOPNOTSUPP;	/* G87: PMIC yazma yolu bu turda YOK (onay paketi §PMIC) */
			dev_warn(k->dev, "kk: iz PMIC yazmasi YAPILMADI (yol kapali): 0x%02x <- 0x%02x\n", of, val);
			break;
		default:
			writel(val, k->hw[h] + of);
		}
	}
	if (h == K7C_LM && (of == 0x04 || of == 0x05)) {
		u32 onb = (r == 0) ? (val & 0xff) : 0xdeadbeef;

		if (of == 0x04)
			WRITE_ONCE(k->lm04_son, onb);
		else
			WRITE_ONCE(k->lm05_son, onb);
	}
	mutex_unlock(&k->yaz_kilit);
	return r == -EOPNOTSUPP ? 0 : r;
}

static void k7d_bekle_us(void *ctx, unsigned int us)
{
	struct k7d *k = ctx;

	if (iz)
		dev_info(k->dev, "kk: iz bekle %u us\n", us);
	if (us >= 10000)
		msleep(us / 1000);
	else if (us >= 20)
		usleep_range(us, us + us / 10);
	else
		udelay(us);
}

static void k7d_log(void *ctx, const char *s)
{
	struct k7d *k = ctx;

	dev_info(k->dev, "kk: drm: %s\n", s);
}

static struct k7c_io k7d_io(struct k7d *k)
{
	return (struct k7c_io){ .ctx = k, .rd = k7d_oku, .wr = k7d_yaz, .bekle_us = k7d_bekle_us, .log = k7d_log };
}

/* ---------------- DW MIPI DSI yapıştırıcısı ---------------- */
static void k7d_dsi_yaz(void *priv, u32 reg, u32 val)
{
	int atla = 0;

	if (birebir49) {	/* G88: 4.9-birebir anahtarı (F1-F9) */
		u32 v49 = k7c_birebir49(reg, val, &atla);

		if (atla || v49 != val)
			dev_info(((struct k7d *)priv)->dev, "kk: iz birebir49 DSI+0x%02x: DW 0x%08x -> %s 0x%08x\n", reg, val,
				 atla ? "ATLA" : "4.9", v49);
		val = v49;
	}
	if (!atla)
		k7d_yaz(priv, K7C_DSS, K7C_DSI + reg, val);
}

static u32 k7d_dsi_oku(void *priv, u32 reg)
{
	return k7d_oku(priv, K7C_DSS, K7C_DSI + reg);
}

static int k7d_phy_init(void *priv)
{
	struct k7c_io io = k7d_io(priv);

	return k7c_phy_init(&io) ? -EIO : 0;
}

static void k7d_phy_power_on(void *priv)
{
	struct k7c_io io = k7d_io(priv);

	k7c_phy_mask_kaldir(&io);
}

static int k7d_lane_mbps(void *priv, const struct drm_display_mode *mode, unsigned long flags, u32 lanes, u32 format,
			 unsigned int *mbps)
{
	struct k7c_pll p;

	if (lanes != 4 || format != MIPI_DSI_FMT_RGB888 || mode->clock != (int)k7c_boe.khz)
		return -EINVAL;
	k7c_pll_hesap(K7C_DSI_BIT_MHZ, &p);
	*mbps = p.serit_khz / 1000;	/* 1123 */
	return 0;
}

static int k7d_timing(void *priv, unsigned int mbps, struct dw_mipi_dsi_dphy_timing *t)
{
	t->clk_hs2lp = K7C_CLK_HS2LP;
	t->clk_lp2hs = K7C_CLK_LP2HS;
	t->data_hs2lp = K7C_DATA_HS2LP;
	t->data_lp2hs = K7C_DATA_LP2HS;
	return 0;
}

static int k7d_esc(void *priv, unsigned int *esc)
{
	*esc = K7C_ESC_MHZ;
	return 0;
}

static const struct dw_mipi_dsi_phy_ops k7d_phy_ops = {
	.init = k7d_phy_init,
	.power_on = k7d_phy_power_on,
	.get_lane_mbps = k7d_lane_mbps,
	.get_timing = k7d_timing,
	.get_esc_clk_rate = k7d_esc,
};

static struct k7d *k7d_tek;	/* panel sürücüsünün PLL denetimi için (tek örnek) */

static int k7d_host_attach(void *priv, struct mipi_dsi_device *d)
{
	struct k7d *k = priv;

	k->dsi_bagli = true;
	dev_info(k->dev, "kk: drm: panel DSI'ye baglandi (%u serit, bayrak 0x%lx)\n", d->lanes, d->mode_flags);
	return 0;
}

static const struct dw_mipi_dsi_host_ops k7d_host_ops = { .attach = k7d_host_attach };

/* ---------------- arka ışık (LM36274; 4.9 ölçeği 0..7020) ---------------- */
static int k7d_bl_update(struct backlight_device *bd)
{
	struct k7d *k = bl_get_data(bd);
	struct k7c_io io = k7d_io(k);
	u32 seviye = backlight_get_brightness(bd);
	u32 kod = k7c_bl_kod(seviye, k->bl_dogrusal);

	dev_info(k->dev, "kk: drm: parlaklik seviye %u -> kod %u (%s kip)\n", seviye, kod,
		 k->bl_dogrusal ? "dogrusal, tavan 1433" : "ustel, tavan 1930");
	return k7c_bl_yaz(&io, kod) ? -EIO : 0;
}

static const struct backlight_ops k7d_bl_ops = { .update_status = k7d_bl_update, .options = BL_CORE_SUSPENDRESUME };

/* ---------------- G90: vblank (LDI vsync kesmesi; yedek hrtimer benzetimi) ---------------- */
static void k7d_sahte_latch(struct k7d *k)
{
	if (k->sahte_kip && k->sahte_golge_n && --k->sahte_golge_n == 0)
		k->sahte[K7C_DSS][K7_D2_ADDR0 / 4] = k->sahte_golge;
}

/* bekleyen olayı gönder (event_lock altında çağrılır); vblank referansı çağıran bırakır */
static bool k7d_olay_gonder(struct k7d *k, bool zorla)
{
	if (!k->bekleyen)
		return false;
	drm_crtc_send_vblank_event(&k->crtc, k->bekleyen);
	k->bekleyen = NULL;
	k->n_olay++;
	if (zorla)
		k->n_zorla++;
	return true;
}

static void k7d_vbl_olay(struct k7d *k)
{
	unsigned long fl;
	bool put = false;

	k->n_vbl++;
	k7d_sahte_latch(k);
	drm_crtc_handle_vblank(&k->crtc);
	spin_lock_irqsave(&k->drm.event_lock, fl);
	if (k->bekleyen) {
		switch (k7c_cevirme_karar(k7d_oku(k, K7C_DSS, K7_D2_ADDR0), k->bekleyen_adr, k->bek_erteleme)) {
		case K7C_CEVIR_GONDER:
			put = k7d_olay_gonder(k, false);
			break;
		case K7C_CEVIR_ZORLA:
			put = k7d_olay_gonder(k, true);
			break;
		default:
			k->bek_erteleme++;
			k->n_erteleme++;
		}
	}
	spin_unlock_irqrestore(&k->drm.event_lock, fl);
	if (put)
		drm_crtc_vblank_put(&k->crtc);
}

static enum hrtimer_restart k7d_vbl_zaman(struct hrtimer *t)
{
	struct k7d *k = container_of(t, struct k7d, vbl_zaman);

	if (!READ_ONCE(k->vbl_acik) || READ_ONCE(k->vkip) != 2)
		return HRTIMER_NORESTART;
	k7d_vbl_olay(k);
	hrtimer_forward_now(t, k->vbl_periyot);
	return HRTIMER_RESTART;
}

static void k7d_benzetim_baslat(struct k7d *k)
{
	if (!hrtimer_active(&k->vbl_zaman))
		hrtimer_start(&k->vbl_zaman, k->vbl_periyot, HRTIMER_MODE_REL);
}

/* kesme kaynağı (K7C_VBL_*: 4.9 hisi_fb_isr yolu, kirin710-e23-karar.h); yazmalar tek yazma işlevinden, geri okumalı.
 * aç (4.9 dpe_interrupt_clear -> unmask sırası): LDI INTS <- VSYNC, GLB INTS <- ITF0 (W1C), LDI MSK, GLB MSK.
 * kapa: yalnız LDI MSK <- ~0. ilk (probe): LDI MSK + GLB MSK <- ~0 (önyükleyicinin açık bıraktığı kaynaklar susar). */
enum { K7D_KESME_KAPA, K7D_KESME_AC, K7D_KESME_ILK };

static int k7d_kesme_maske(struct k7d *k, int ne)
{
	u32 lm = ne == K7D_KESME_AC ? K7C_VBL_MSK_ACIK : K7C_VBL_MSK_KAPALI;
	u32 gm = ne == K7D_KESME_AC ? K7C_VBL_GLB_MSK_ACIK : K7C_VBL_MSK_KAPALI;
	u32 g1, g2;
	int r = 0;

	if (ne == K7D_KESME_ILK)
		dev_info(k->dev, "kk: drm: vblank kesme: onyukleyici maskeleri LDI 0x%08x GLB 0x%08x, INTS LDI 0x%08x GLB 0x%08x\n",
			 k7d_oku(k, K7C_DSS, K7C_VBL_MSK), k7d_oku(k, K7C_DSS, K7C_VBL_GLB_MSK),
			 k7d_oku(k, K7C_DSS, K7C_VBL_INTS), k7d_oku(k, K7C_DSS, K7C_VBL_GLB_INTS));
	if (ne == K7D_KESME_AC) {
		r |= k7d_yaz(k, K7C_DSS, K7C_VBL_INTS, K7C_VBL_VSYNC);
		r |= k7d_yaz(k, K7C_DSS, K7C_VBL_GLB_INTS, K7C_VBL_GLB_ITF0);
	}
	r |= k7d_yaz(k, K7C_DSS, K7C_VBL_MSK, lm);
	if (ne != K7D_KESME_KAPA)
		r |= k7d_yaz(k, K7C_DSS, K7C_VBL_GLB_MSK, gm);
	g1 = k7d_oku(k, K7C_DSS, K7C_VBL_MSK);
	g2 = k7d_oku(k, K7C_DSS, K7C_VBL_GLB_MSK);
	if (r || !k7c_vbl_msk_tuttu(g1, lm, K7C_VBL_MSK_GENIS) ||
	    (ne != K7D_KESME_KAPA && !k7c_vbl_msk_tuttu(g2, gm, K7C_VBL_GLB_MSK_GENIS))) {
		dev_err(k->dev, "kk: drm: vblank maske %d: rc %d, geri okuma LDI 0x%08x (beklenen 0x%08x) GLB 0x%08x (0x%08x) TUTMADI\n",
			ne, r, g1, lm, g2, gm);
		return r ? r : -EIO;
	}
	return 0;
}

static void k7d_firtina(struct k7d *k, const char *neden)
{
	k->firtina = true;
	WRITE_ONCE(k->vkip, 2);
	disable_irq_nosync(k->irq);
	dev_warn(k->dev, "kk: drm: vblank kesmesi KAPATILDI (%s; kesme %llu, bos %llu) -> hrtimer benzetimi\n", neden,
		 k->n_kesme, k->n_kesme_bos);
	if (READ_ONCE(k->vbl_acik))
		k7d_benzetim_baslat(k);
}

/* iş parçacıklı kesme (tek yazma işlevi uyuyabilir: mutex). Okunan: LDI_CPU_ITF_INTS; yazılan: aynı bitlerle temizleme */
static irqreturn_t k7d_kesme(int irq, void *v)
{
	struct k7d *k = v;
	u32 ints = k7d_oku(k, K7C_DSS, K7C_VBL_INTS);

	k->n_kesme++;
	if (time_after(jiffies, k->firtina_jiffies + HZ)) {
		k->firtina_jiffies = jiffies;
		k->firtina_say = 0;
	}
	if (++k->firtina_say > K7C_VBL_FIRTINA) {
		k7d_kesme_maske(k, K7D_KESME_KAPA);
		k7d_firtina(k, "firtina");
		return IRQ_HANDLED;
	}
	if (ints == 0xdeadbeef || !(ints & K7C_VBL_BITLER)) {
		k->n_kesme_bos++;
		return IRQ_NONE;
	}
	/* W1C (4.9 gibi önce LDI, sonra GLB); yalnız VSYNC/ITF0 */
	if (k7d_yaz(k, K7C_DSS, K7C_VBL_INTS, K7C_VBL_VSYNC) || k7d_yaz(k, K7C_DSS, K7C_VBL_GLB_INTS, K7C_VBL_GLB_ITF0)) {
		k7d_kesme_maske(k, K7D_KESME_KAPA);
		k7d_firtina(k, "temizleme reddedildi");
		return IRQ_HANDLED;
	}
	if ((ints & K7C_VBL_VSYNC) && READ_ONCE(k->vkip) == 1 && READ_ONCE(k->vbl_acik))
		k7d_vbl_olay(k);
	return IRQ_HANDLED;
}

static int k7d_vbl_ac(struct drm_crtc *crtc)
{
	struct k7d *k = container_of(crtc, struct k7d, crtc);

	WRITE_ONCE(k->vbl_acik, true);
	if (READ_ONCE(k->vkip) == 1)
		schedule_work(&k->vbl_is);	/* maske yazması uyuyabilir (I2C değil ama tek yazma işlevi mutex alır) */
	else
		k7d_benzetim_baslat(k);
	return 0;
}

static void k7d_vbl_kapa(struct drm_crtc *crtc)
{
	struct k7d *k = container_of(crtc, struct k7d, crtc);

	WRITE_ONCE(k->vbl_acik, false);
	if (READ_ONCE(k->vkip) == 1)
		schedule_work(&k->vbl_is);
	else
		hrtimer_try_to_cancel(&k->vbl_zaman);	/* geri çağrı vbl_acik=0 görünce durur */
}

static void k7d_vbl_is_fn(struct work_struct *w)
{
	struct k7d *k = container_of(w, struct k7d, vbl_is);
	bool ac = READ_ONCE(k->vbl_acik);

	if (READ_ONCE(k->vkip) != 1)
		return;
	if (k7d_kesme_maske(k, ac ? K7D_KESME_AC : K7D_KESME_KAPA)) {
		k7d_kesme_maske(k, K7D_KESME_KAPA);
		k7d_firtina(k, "maske geri okumasi tutmadi");
	}
}

/* ---------------- CRTC ---------------- */
static void k7d_crtc_enable(struct drm_crtc *crtc, struct drm_atomic_state *st)
{
	struct k7d *k = container_of(crtc, struct k7d, crtc);
	struct k7c_io io = k7d_io(k);

	dev_info(k->dev, "kk: drm: ACMA: DBUF + LDI zamanlamasi, CRG DSI reset birak, panel gucu\n");
	if (k7d_oku(k, K7C_DSS, K7C_LDI_CTRL) & 1) {
		/* devralma: önyükleyicinin LDI'si akıyor; 4.9 açma sırasında LDI kapalıdır (deinit_ldi) */
		dev_info(k->dev, "kk: drm: onyukleyici LDI acik -> once kapatilir (tek seferlik sonme)\n");
		k7c_ldi_en(&io, 0);
	}
	k7c_ldi_kur(&io, &k7c_boe);
	k7d_yaz(k, K7C_CRG, K7C_PERRSTDIS3, K7C_PRST_DSI0);
	k7d_bekle_us(k, 1000);
	k7c_panel_guc_ac(&io);
	if (!crtc->state->adjusted_mode.crtc_clock)
		drm_mode_set_crtcinfo(&crtc->state->adjusted_mode, 0);
	drm_calc_timestamping_constants(crtc, &crtc->state->adjusted_mode);
	drm_crtc_vblank_on(crtc);
}

static void k7d_crtc_disable(struct drm_crtc *crtc, struct drm_atomic_state *st)
{
	struct k7d *k = container_of(crtc, struct k7d, crtc);
	struct k7c_io io = k7d_io(k);

	dev_info(k->dev, "kk: drm: KAPAMA: panel gucu, CRG DSI reset, LDI kapat (DSS gucu acik kalir)\n");
	{	/* G91: bekleyen çevirme olayı varsa kapanmadan gönder (sayılır: zorla) */
		bool put;

		spin_lock_irq(&crtc->dev->event_lock);
		put = k7d_olay_gonder(k, true);
		spin_unlock_irq(&crtc->dev->event_lock);
		if (put)
			drm_crtc_vblank_put(crtc);
	}
	drm_crtc_vblank_off(crtc);
	k7c_panel_guc_kapat(&io);
	k7d_yaz(k, K7C_CRG, K7C_PERRSTEN3, K7C_PRST_DSI0);
	k7c_ldi_en(&io, 0);
	k->ldi_acik = false;
	if (crtc->state->event && !crtc->state->active) {
		spin_lock_irq(&crtc->dev->event_lock);
		drm_crtc_send_vblank_event(crtc, crtc->state->event);
		crtc->state->event = NULL;
		spin_unlock_irq(&crtc->dev->event_lock);
	}
}

static void k7d_crtc_flush(struct drm_crtc *crtc, struct drm_atomic_state *st)
{
	struct k7d *k = container_of(crtc, struct k7d, crtc);
	struct k7c_io io = k7d_io(k);

	if (crtc->state->active && !k->ldi_acik) {
		k7c_ldi_en(&io, 1);	/* 4.9 overlay_on sonu: single_frame_update */
		k->ldi_acik = true;
	}
	if (crtc->state->event) {
		/* G90: olay bir sonraki vblank'te (gölge yazmaçlar kare başında alınır); vblank yoksa hemen */
		/* G91: olay yalnız donanım yeni adresi aldığında (k7d_vbl_olay) */
		bool put = false;

		spin_lock_irq(&crtc->dev->event_lock);
		if (crtc->state->active && drm_crtc_vblank_get(crtc) == 0) {
			put = k7d_olay_gonder(k, true);	/* olmamalı: önceki çevirme bitmeden yenisi */
			k->bekleyen = crtc->state->event;
			k->bekleyen_adr = k->son_adr;
			k->bek_erteleme = 0;
		} else {
			drm_crtc_send_vblank_event(crtc, crtc->state->event);
		}
		crtc->state->event = NULL;
		spin_unlock_irq(&crtc->dev->event_lock);
		if (put)
			drm_crtc_vblank_put(crtc);
	}
}

/* G88: modeset (tam kurulum / DPMS) yalnız sysfs tetiği sırasında; açılışta yalnız devralma + plane */
static int k7d_crtc_check(struct drm_crtc *crtc, struct drm_atomic_state *st)
{
	struct k7d *k = container_of(crtc, struct k7d, crtc);
	struct drm_crtc_state *cs = drm_atomic_get_new_crtc_state(st, crtc);

	if (drm_atomic_crtc_needs_modeset(cs) && !READ_ONCE(k->izin)) {
		dev_warn(k->dev, "kk: drm: modeset REDDEDILDI (yalniz sysfs kur/dpms tetigiyle; active %d mode %d conn %d)\n",
			 cs->active, cs->mode_changed, cs->connectors_changed);
		return -EBUSY;
	}
	return 0;
}

static enum drm_mode_status k7d_crtc_mode_valid(struct drm_crtc *crtc, const struct drm_display_mode *m)
{
	return (m->hdisplay == k7c_boe.hact && m->vdisplay == k7c_boe.vact && m->clock == (int)k7c_boe.khz) ?
		MODE_OK : MODE_BAD;
}

static const struct drm_crtc_helper_funcs k7d_crtc_helper = {
	.mode_valid = k7d_crtc_mode_valid,
	.atomic_check = k7d_crtc_check,
	.atomic_enable = k7d_crtc_enable,
	.atomic_disable = k7d_crtc_disable,
	.atomic_flush = k7d_crtc_flush,
};

static const struct drm_crtc_funcs k7d_crtc_funcs = {
	.reset = drm_atomic_helper_crtc_reset,
	.destroy = drm_crtc_cleanup,
	.set_config = drm_atomic_helper_set_config,
	.page_flip = drm_atomic_helper_page_flip,
	.atomic_duplicate_state = drm_atomic_helper_crtc_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_crtc_destroy_state,
	.enable_vblank = k7d_vbl_ac,
	.disable_vblank = k7d_vbl_kapa,
};

/* ---------------- primary plane (D2 / RCH6): XRGB8888 ya da RGB565, tam ekran ---------------- */
static const u32 k7d_bicim[] = { DRM_FORMAT_XRGB8888, DRM_FORMAT_RGB565 };

static int k7d_plane_check(struct drm_plane *p, struct drm_atomic_state *st)
{
	struct drm_plane_state *ns = drm_atomic_get_new_plane_state(st, p);
	struct drm_crtc_state *cs;
	int r;

	if (!ns->crtc)
		return 0;
	cs = drm_atomic_get_new_crtc_state(st, ns->crtc);
	r = drm_atomic_helper_check_plane_state(ns, cs, DRM_PLANE_NO_SCALING, DRM_PLANE_NO_SCALING, false, false);
	if (r || !ns->visible)
		return r;
	/* D2 yalnız tam ekran; satır aralığı 16 baytın katı (D2_STRIDE0 16 B birimli), G90: 64 B hizalı tamponlar
	 * (Panfrost dış düzen hizası) için genişlik*cpp'den en çok 256 B fazla */
	if (ns->fb->width != k7c_boe.hact || ns->fb->height != k7c_boe.vact || ns->crtc_x || ns->crtc_y ||
	    ns->fb->offsets[0] || ns->fb->pitches[0] % 16 || ns->fb->pitches[0] < k7c_boe.hact * ns->fb->format->cpp[0] ||
	    ns->fb->pitches[0] > k7c_boe.hact * ns->fb->format->cpp[0] + 256)
		return -EINVAL;
	return 0;
}

static void k7d_plane_update(struct drm_plane *p, struct drm_atomic_state *st)
{
	struct k7d *k = container_of(p, struct k7d, plane);
	struct drm_plane_state *ns = drm_atomic_get_new_plane_state(st, p);
	struct k7c_io io = k7d_io(k);
	dma_addr_t a;
	bool b565;

	if (!ns->fb || !ns->visible)
		return;
	a = drm_fb_dma_get_gem_addr(ns->fb, ns, 0);
	b565 = ns->fb->format->format == DRM_FORMAT_RGB565;
	if (a < k->havuz || a + (dma_addr_t)ns->fb->pitches[0] * k7c_boe.vact > k->havuz + k->havuz_boy || a > 0xffffffffull) {
		dev_err(k->dev, "kk: drm: tampon 0x%llx ekran havuzu disinda; yazma yok\n", (u64)a);
		return;
	}
	/* E2-2 dizisi (4.9 mutex yolu) + biçim yazmaçları (x1 tablosu, b) */
	k7d_yaz(k, K7C_DSS, K7_CTL0_MUTEX, 1);
	k7d_yaz(k, K7C_DSS, 0x50008u, b565 ? 0x86 : 0x10d);
	k7d_yaz(k, K7C_DSS, K7_D2_CTRL, b565 ? 0x00 : 0x28);
	k7d_yaz(k, K7C_DSS, K7_D2_ADDR0, (u32)a);
	k->son_adr = (u32)a;
	k7d_yaz(k, K7C_DSS, K7_D2_STRIDE0, ns->fb->pitches[0] / 16);
	k7d_yaz(k, K7C_DSS, 0x50104u, b565 ? 1 : 0);
	k7d_yaz(k, K7C_DSS, K7_D2_DFC_FMT, b565 ? 0x0 : 0xc);
	k7d_yaz(k, K7C_DSS, K7_RCH6_FLUSH_EN, 1);
	k7d_yaz(k, K7C_DSS, K7_CTL0_MUTEX, 0);
	(void)io;
}

static const struct drm_plane_helper_funcs k7d_plane_helper = {
	.atomic_check = k7d_plane_check,
	.atomic_update = k7d_plane_update,
};

static const struct drm_plane_funcs k7d_plane_funcs = {
	.update_plane = drm_atomic_helper_update_plane,
	.disable_plane = drm_atomic_helper_disable_plane,
	.destroy = drm_plane_cleanup,
	.reset = drm_atomic_helper_plane_reset,
	.atomic_duplicate_state = drm_atomic_helper_plane_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_plane_destroy_state,
};

/* commit sırası: kapamalar -> açmalar -> plane'ler (LDI açma flush'ta, DSI video kipinden SONRA: 4.9 overlay_on) */
static void k7d_commit_tail(struct drm_atomic_state *st)
{
	struct drm_device *dev = st->dev;

	drm_atomic_helper_commit_modeset_disables(dev, st);
	drm_atomic_helper_commit_modeset_enables(dev, st);
	drm_atomic_helper_commit_planes(dev, st, DRM_PLANE_COMMIT_ACTIVE_ONLY);
	drm_atomic_helper_commit_hw_done(st);
	drm_atomic_helper_wait_for_flip_done(dev, st);	/* G90: eski tampon taranırken bırakılmaz */
	drm_atomic_helper_cleanup_planes(dev, st);
}

static const struct drm_mode_config_helper_funcs k7d_mc_helper = { .atomic_commit_tail = k7d_commit_tail };

static const struct drm_mode_config_funcs k7d_mc_funcs = {
	.fb_create = drm_gem_fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

DEFINE_DRM_GEM_DMA_FOPS(k7d_fops);

/* G90: dumb tamponların satır aralığı 64 B hizalı (Mesa kmsro -> Panfrost dış düzen içe aktarımı) */
static int k7d_dumb_create(struct drm_file *f, struct drm_device *d, struct drm_mode_create_dumb *a)
{
	a->pitch = ALIGN(DIV_ROUND_UP(a->width * a->bpp, 8), 64);
	return drm_gem_dma_dumb_create_internal(f, d, a);
}

/* G90: ad "kirin": Mesa'nın kmsro listesinde (kirin_dri.so) -> GBM/EGL, çizimi Panfrost'a (renderD128) verir,
 * tarama tamponunu bu sürücüden dumb olarak alır (PRIME). Ana hattın drivers/gpu/drm/hisilicon/kirin sürücüsü
 * (Kirin 960/970) bu imajda derlenmez; ad çakışması yok. Platform sürücü adı (sysfs yolu) değişmez: kirin710-drm. */
static const struct drm_driver k7d_drv = {
	.driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
	DRM_GEM_DMA_DRIVER_OPS_WITH_DUMB_CREATE(k7d_dumb_create),
	.fops = &k7d_fops,
	.name = "kirin",
	.desc = "Kirin 710 DSS",
	.major = 1,
	.minor = 0,
};

/* ---------------- G88: devralma okuması + elle tetikler ---------------- */
static const struct drm_display_mode k7p_mod;

/* Önyükleyici hattı açıksa DRM durumu "açık, panel modunda, bağlayıcı bağlı" başlar: fbdev'in ilk commit'i modeset
 * değildir, yalnız plane (E2-2 adres çevirme dizisi). DW/panel/LDI/GPIO'ya açılışta yazma yok. */
static void k7d_devral(struct k7d *k)
{
	struct drm_crtc_state *cs = k->crtc.state;
	struct drm_connector *conn = NULL, *c;
	struct drm_connector_list_iter it;
	u32 ldi = k7d_oku(k, K7C_DSS, K7C_LDI_CTRL);

	if (!(ldi & 1)) {
		dev_warn(k->dev, "kk: drm: LDI kapali (0x%x): devralma yok; modeset izinsiz reddedilir\n", ldi);
		return;
	}
	drm_connector_list_iter_begin(&k->drm, &it);
	drm_for_each_connector_iter(c, &it)
		if (!conn)
			conn = c;
	drm_connector_list_iter_end(&it);
	if (!conn || !cs || !conn->state || drm_atomic_set_mode_for_crtc(cs, &k7p_mod)) {
		dev_warn(k->dev, "kk: drm: devralma durumu kurulamadi\n");
		return;
	}
	drm_mode_copy(&cs->adjusted_mode, &k7p_mod);
	drm_mode_set_crtcinfo(&cs->adjusted_mode, 0);
	drm_calc_timestamping_constants(&k->crtc, &cs->adjusted_mode);
	cs->active = cs->enable = true;
	cs->connector_mask = drm_connector_mask(conn);
	cs->encoder_mask = drm_encoder_mask(&k->enc);
	conn->state->crtc = &k->crtc;
	conn->state->best_encoder = &k->enc;
	k->devralindi = true;
	k->ldi_acik = true;
	k->son_adr = k7d_oku(k, K7C_DSS, K7_D2_ADDR0);	/* G91: önyükleyicinin taradığı adres (etkin) */
	/* G89: panel önyükleyicide açık — drm_panel durumu da "hazır + açık" olsun; yoksa ilk DPMS kapatmada
	 * panel disable (arka ışık 0 + DCS 0x28/0x10) atlanır ve arka ışık yanık kalır. */
	{
		struct device_node *pn = of_get_child_by_name(k->dev->of_node, "panel");
		struct drm_panel *p = pn ? of_drm_find_panel(pn) : ERR_PTR(-ENODEV);

		of_node_put(pn);
		if (!IS_ERR(p)) {
			p->prepared = true;
			p->enabled = true;
		} else {
			dev_warn(k->dev, "kk: drm: panel bulunamadi (%ld): ilk DPMS kapatmada panel disable atlanir\n", PTR_ERR(p));
		}
	}
	/* DW köprüsü "açık" sayılır: ilk kapamadaki pclk kapatma ve pm_runtime_put dengeli olsun (pclk = sahte fixed-clock) */
	{
		struct clk *pc = devm_clk_get(k->dev, "pclk");

		if (!IS_ERR(pc) && !clk_prepare_enable(pc))
			pm_runtime_get_sync(k->dev);
	}
	dev_info(k->dev, "kk: drm: DEVRALMA: onyukleyici hatti acik okundu (LDI_CTRL 0x%x); acilista yalniz plane adresi\n", ldi);
}

static int k7d_askiya(struct k7d *k)
{
	struct drm_atomic_state *st;

	if (k->askida)
		return 0;
	WRITE_ONCE(k->izin, true);
	st = drm_atomic_helper_suspend(&k->drm);
	WRITE_ONCE(k->izin, false);
	if (IS_ERR(st))
		return PTR_ERR(st);
	k->askida = st;
	return 0;
}

static int k7d_uyandir(struct k7d *k)
{
	int r;

	if (!k->askida)
		return 0;
	if (k->uyanma) {	/* G90: DPMS açışında uyanma parlaklığı (panel enable -> backlight_enable bu değeri yazar) */
		mutex_lock(&k->bl->ops_lock);
		k->bl->props.brightness = k->uyanma;
		mutex_unlock(&k->bl->ops_lock);
	}
	WRITE_ONCE(k->izin, true);
	r = drm_atomic_helper_resume(&k->drm, k->askida);
	WRITE_ONCE(k->izin, false);
	if (!r)
		k->askida = NULL;
	return r;
}

/* kur <- 1: tam kurulum = DPMS kapat (4.9 kapama sırası) + DPMS aç (4.9 açma sırası, PLL denetimi, DCS) */
static ssize_t kur_store(struct device *dev, struct device_attribute *a, const char *buf, size_t n)
{
	struct k7d *k = dev_get_drvdata(dev);
	int r;

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&k->tetik_kilit);
	dev_info(dev, "kk: drm: TAM KURULUM basladi (birebir49=%d)\n", birebir49);
	r = k->askida ? -EBUSY : k7d_askiya(k);
	if (!r)
		r = k7d_uyandir(k);
	dev_info(dev, "kk: drm: TAM KURULUM bitti: %d (yazma %u, red %u)\n", r, k->n_iz, k->n_red);
	mutex_unlock(&k->tetik_kilit);
	return r ? r : n;
}
static DEVICE_ATTR_WO(kur);

static ssize_t dpms_store(struct device *dev, struct device_attribute *a, const char *buf, size_t n)
{
	struct k7d *k = dev_get_drvdata(dev);
	int r;

	if (!sysfs_streq(buf, "0") && !sysfs_streq(buf, "1"))
		return -EINVAL;
	mutex_lock(&k->tetik_kilit);
	r = sysfs_streq(buf, "0") ? k7d_askiya(k) : k7d_uyandir(k);
	dev_info(dev, "kk: drm: DPMS %s: %d (yazma %u, red %u)\n", sysfs_streq(buf, "0") ? "KAPAT" : "AC", r, k->n_iz,
		 k->n_red);
	if (r && sysfs_streq(buf, "0")) {
		/* G89: DPMS kapat başarısız -> yalnız arka ışığı kapatmayı dene (A0'ın eski işi); hata yine döner */
		int b;

		k->bl->props.brightness = 0;
		b = backlight_update_status(k->bl);
		dev_warn(dev, "kk: drm: DPMS KAPAT basarisiz (%d) -> yalniz arka isik 0: %d\n", r, b);
	}
	mutex_unlock(&k->tetik_kilit);
	return r ? r : n;
}
static DEVICE_ATTR_WO(dpms);

/* desen <- 1: fbdev tamponuna soldan sağa kırmızı, yeşil, mavi, beyaz dikey çubuklar (XRGB8888; yalnız RAM) */
static ssize_t desen_store(struct device *dev, struct device_attribute *a, const char *buf, size_t n)
{
	static const u32 renk[4] = { 0x00ff0000, 0x0000ff00, 0x000000ff, 0x00ffffff };
	struct k7d *k = dev_get_drvdata(dev);
	struct fb_info *fi = k->drm.fb_helper ? k->drm.fb_helper->info : NULL;
	u32 *satir;
	unsigned int x, y;

	if (!sysfs_streq(buf, "1"))
		return -EINVAL;
	if (!fi || !fi->screen_buffer || fi->var.bits_per_pixel != 32)
		return -ENODEV;
	satir = kmalloc_array(fi->var.xres, 4, GFP_KERNEL);
	if (!satir)
		return -ENOMEM;
	for (x = 0; x < fi->var.xres; x++)
		satir[x] = renk[x * 4 / fi->var.xres];
	for (y = 0; y < fi->var.yres; y++)
		memcpy((u8 *)fi->screen_buffer + (size_t)y * fi->fix.line_length, satir, fi->var.xres * 4);
	kfree(satir);
	wmb();
	dev_info(dev, "kk: drm: DESEN: soldan saga kirmizi 0x00ff0000, yesil 0x0000ff00, mavi 0x000000ff, beyaz (XRGB8888)\n");
	return n;
}
static DEVICE_ATTR_WO(desen);

/* G90: uyanma_parlaklik: DPMS açışında uygulanan seviye (0..7020; kod tavanı k7c_bl_kod'da). 0 = son seviye kalır. */
static ssize_t uyanma_parlaklik_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%u\n", ((struct k7d *)dev_get_drvdata(dev))->uyanma);
}

static ssize_t uyanma_parlaklik_store(struct device *dev, struct device_attribute *a, const char *buf, size_t n)
{
	struct k7d *k = dev_get_drvdata(dev);
	uint v;

	if (kstrtouint(buf, 10, &v) || v > K7C_BL_PANEL_AZAMI)
		return -EINVAL;
	k->uyanma = v;
	dev_info(dev, "kk: drm: uyanma parlakligi seviye %u -> kod %u\n", v, k7c_bl_kod(v, k->bl_dogrusal));
	return n;
}
static DEVICE_ATTR_RW(uyanma_parlaklik);

/* G90: kare_al <- 1: D2'nin taradığı çerçeve tamponunun (birincil plane fb) RAM kopyası alınır; kare (bin) okunur.
 * Yalnız bellek okuması (yazmaç yazması yok). dumb/fbdev tamponları WC eşlemeli: CPU okuması DSS'in gördüğü DRAM'dır. */
static ssize_t kare_al_store(struct device *dev, struct device_attribute *a, const char *buf, size_t n)
{
	struct k7d *k = dev_get_drvdata(dev);
	struct drm_framebuffer *fb = NULL;
	struct drm_gem_dma_object *g;
	size_t boy;
	void *yeni;
	int r = 0;

	if (!sysfs_streq(buf, "1") && !sysfs_streq(buf, "0"))
		return -EINVAL;
	mutex_lock(&k->kare_kilit);
	if (sysfs_streq(buf, "0"))
		goto bosalt;
	drm_modeset_lock(&k->plane.mutex, NULL);
	fb = k->plane.state ? k->plane.state->fb : NULL;
	if (fb)
		drm_framebuffer_get(fb);
	drm_modeset_unlock(&k->plane.mutex);
	if (!fb) {
		r = -ENODEV;
		goto son;
	}
	g = drm_fb_dma_get_gem_obj(fb, 0);
	boy = (size_t)fb->pitches[0] * fb->height;
	if (!g || !g->vaddr || boy > g->base.size) {
		r = -ENODEV;
		goto son;
	}
	yeni = kvmalloc(boy, GFP_KERNEL);
	if (!yeni) {
		r = -ENOMEM;
		goto son;
	}
	memcpy(yeni, g->vaddr, boy);
	kvfree(k->kare);
	k->kare = yeni;
	k->kare_boy = boy;
	dev_info(dev, "kk: drm: KARE: %ux%u %p4cc satir %u adres 0x%llx (%zu bayt)\n", fb->width, fb->height,
		 &fb->format->format, fb->pitches[0], (u64)g->dma_addr, boy);
	goto son;
bosalt:
	kvfree(k->kare);
	k->kare = NULL;
	k->kare_boy = 0;
son:
	if (fb)
		drm_framebuffer_put(fb);
	mutex_unlock(&k->kare_kilit);
	return r ? r : n;
}
static DEVICE_ATTR_WO(kare_al);

static ssize_t kare_read(struct file *f, struct kobject *ko, struct bin_attribute *a, char *buf, loff_t of, size_t n)
{
	struct k7d *k = dev_get_drvdata(kobj_to_dev(ko));
	ssize_t r = 0;

	mutex_lock(&k->kare_kilit);
	if (k->kare && of < k->kare_boy) {
		r = min_t(size_t, n, k->kare_boy - of);
		memcpy(buf, (u8 *)k->kare + of, r);
	}
	mutex_unlock(&k->kare_kilit);
	return r;
}
static BIN_ATTR(kare, 0400, kare_read, NULL, 0);

/* G149: LM36274 0x04/0x05 onbellegi — durum okumasi her seferinde i2c3'e cikmasin; yazma k7d_yaz'da gunceller */
static u32 k7d_lm_onb_oku(struct k7d *k, u32 of)
{
	u32 v = (of == 0x04) ? READ_ONCE(k->lm04_son) : READ_ONCE(k->lm05_son);

	if (v != 0xdeadbeef)
		return v;
	v = k7d_oku(k, K7C_LM, of);
	if (v != 0xdeadbeef) {
		if (of == 0x04)
			WRITE_ONCE(k->lm04_son, v);
		else
			WRITE_ONCE(k->lm05_son, v);
	}
	return v;
}

/* durum: yalnız okuma. DSI INT_ST0/1 okununca silinir: "son okumadan beri" (4.9 da hata logunda okur). */
static ssize_t durum_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct k7d *k = dev_get_drvdata(dev);

	return sysfs_emit(buf, "devralindi=%d askida=%d birebir49=%d PHY_STATUS=0x%04x PWR_UP=%u MODE_CFG=%u LPCLK=%u VID_MODE=0x%x LDI_CTRL=0x%x LDI_INTS=0x%08x(unflow %u) CTL0_STATUS=0x%x D2_ADDR0=0x%08x DSI_INT_ST0=0x%x INT_ST1=0x%x LM04=0x%x LM05=0x%x yazma=%u red=%u olay=%llu erteleme=%llu zorla=%llu\n",
			  k->devralindi, !!k->askida, birebir49, k7d_oku(k, K7C_DSS, K7C_PHY_ST),
			  k7d_oku(k, K7C_DSS, K7C_DSI + 0x04), k7d_oku(k, K7C_DSS, K7C_DSI + 0x34),
			  k7d_oku(k, K7C_DSS, K7C_DSI + 0x94), k7d_oku(k, K7C_DSS, K7C_DSI + 0x38),
			  k7d_oku(k, K7C_DSS, K7C_LDI_CTRL), k7d_oku(k, K7C_DSS, K7_LDI0_INTS),
			  !!(k7d_oku(k, K7C_DSS, K7_LDI0_INTS) & K7_BIT_UNFLOW), k7d_oku(k, K7C_DSS, K7_CTL0_STATUS),
			  k7d_oku(k, K7C_DSS, K7_D2_ADDR0), k7d_oku(k, K7C_DSS, K7C_DSI + 0xbc),
			  k7d_oku(k, K7C_DSS, K7C_DSI + 0xc0), k7d_lm_onb_oku(k, 0x04), k7d_lm_onb_oku(k, 0x05),
			  k->n_iz, k->n_red, k->n_olay, k->n_erteleme, k->n_zorla);
}
static DEVICE_ATTR_RO(durum);

/* G119: panel güç kipi okuması (MIPI DCS 0x0A get_power_mode): istek paketi + BTA + yanıt, ana hat DW MIPI DSI
 * okuma yolu (mipi_dsi_dcs_get_power_mode). Panel kurulum sırasına dokunmaz; YALNIZ panel açıkken (DPMS 1 ya da
 * devralınmış hat) ve DPMS geçişleriyle aynı kilit altında. Zaman aşımı DSI köprüsünde; hata sayılır.
 * Bitler: 7 booster, 4 sleep out, 3 normal mode, 2 display on (MIPI DCS). */
static unsigned int k7p_dcs_oku_n, k7p_dcs_hata_n;
static int k7p_guc_kipi(u8 *m);	/* k7p tanımından sonra */
static ssize_t panel_kip_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct k7d *k = dev_get_drvdata(dev);
	u8 m = 0;
	int r = -ENODEV;

	mutex_lock(&k->tetik_kilit);
	if (!k->askida) {
		r = k7p_guc_kipi(&m);
		if (r && r != -ENODEV)
			k7p_dcs_hata_n++;
		else if (!r)
			k7p_dcs_oku_n++;
	}
	mutex_unlock(&k->tetik_kilit);
	if (r == -ENODEV)
		return sysfs_emit(buf, "okunmadi (panel kapali ya da yok) oku=%u hata=%u\n", k7p_dcs_oku_n, k7p_dcs_hata_n);
	if (r)
		return sysfs_emit(buf, "hata=%d oku=%u hata_say=%u\n", r, k7p_dcs_oku_n, k7p_dcs_hata_n);
	return sysfs_emit(buf, "kip=0x%02x booster=%d uyku_cikis=%d normal=%d ekran_acik=%d oku=%u hata=%u\n", m,
			  !!(m & 0x80), !!(m & 0x10), !!(m & 0x08), !!(m & 0x04), k7p_dcs_oku_n, k7p_dcs_hata_n);
}
static DEVICE_ATTR_RO(panel_kip);

/* G90: vblank durumu (yalnız sayaçlar; yazmaç okuması yok) */
static ssize_t vblank_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct k7d *k = dev_get_drvdata(dev);

	return sysfs_emit(buf, "kip=%u acik=%d irq=%d vbl=%llu kesme=%llu bos=%llu firtina=%d sayac=%llu olay=%llu erteleme=%llu zorla=%llu\n",
			  READ_ONCE(k->vkip), READ_ONCE(k->vbl_acik), k->irq, k->n_vbl, k->n_kesme, k->n_kesme_bos, k->firtina,
			  drm_crtc_vblank_count(&k->crtc), k->n_olay, k->n_erteleme, k->n_zorla);
}
static DEVICE_ATTR_RO(vblank);

static struct attribute *k7d_attrs[] = { &dev_attr_kur.attr, &dev_attr_dpms.attr, &dev_attr_desen.attr,
					 &dev_attr_durum.attr, &dev_attr_uyanma_parlaklik.attr, &dev_attr_kare_al.attr,
					 &dev_attr_vblank.attr, &dev_attr_panel_kip.attr, NULL };
static struct bin_attribute *k7d_bin_attrs[] = { &bin_attr_kare, NULL };
static const struct attribute_group k7d_group = { .attrs = k7d_attrs, .bin_attrs = k7d_bin_attrs };
__ATTRIBUTE_GROUPS(k7d);

/* ---------------- sahte kip (QEMU kuru koşusu) başlangıç değerleri = cihaz okumaları (G84-G86) ---------------- */
static void k7d_sahte_tohum(struct k7d *k)
{
	u32 *d = k->sahte[K7C_DSS];

	d[K7_LDI0_CTRL / 4] = 0xec1;
	d[K7C_RSTZ / 4] = 0xf;
	d[(K7C_DSI + 0xb0) / 4] = 0x1529;
	d[(K7C_DSI + 0x74) / 4] = 0x15;	/* CMD_PKT_STATUS: cmd/pld_w/pld_r boş */
	d[(K7C_DSI + 0x00) / 4] = 0x3133312a;
	d[K7_CTL0_EN / 4] = 1;
	d[K7_D2_ADDR0 / 4] = K7_FB_ADRES;
	d[K7C_VBL_MSK / 4] = 0x00007fff;	/* G90 cihaz okuması (önyükleyici) */
	d[K7C_VBL_GLB_MSK / 4] = 0x7fffffff;
	d[K7C_VBL_INTS / 4] = 0x000041fb;
	k->sahte[K7C_GPIO4][K7C_GPIODIR / 4] = 0xc9;
	k->sahte[K7C_GPIO5][K7C_GPIODIR / 4] = 0x31;
	k->sahte[K7C_LM][0x02] = 0x68;
	k->sahte[K7C_LM][0x04] = 0x04;	/* önyükleyici 1252/2047 */
	k->sahte[K7C_LM][0x05] = 0x9c;
	k->sahte[K7C_PMIC][K7C_PMIC_LDO4_CTRL] = 3;
	k->sahte[K7C_PMIC][K7C_PMIC_LDO4_VSET] = 5;
}

static void k7d_sahte_birak(void *v)
{
	struct k7d *k = v;
	int i;

	for (i = 0; i < K7C_HEDEF_SAYI; i++)
		vfree(k->sahte[i]);
}

static int k7d_kaynak(struct platform_device *pdev, struct k7d *k)
{
	static const char * const ad[] = { "dss", "crg", "gpio4", "gpio5" };
	struct device_node *n;
	int i;

	k->sahte_kip = of_property_read_bool(pdev->dev.of_node, "karakutu,sahte");
	if (k->sahte_kip) {
		for (i = 0; i < K7C_HEDEF_SAYI; i++) {
			k->sahte[i] = vzalloc((k7d_boy[i] + 4) * (i >= K7C_LM ? 4 : 1));	/* LM/PMIC bayt adresli */
			if (!k->sahte[i])
				return -ENOMEM;
		}
		k7d_sahte_tohum(k);
		dev_warn(&pdev->dev, "kk: drm: SAHTE KIP: donanima erisim yok (kuru kosu)\n");
		return devm_add_action_or_reset(&pdev->dev, k7d_sahte_birak, k);
	}
	for (i = 0; i < 4; i++) {
		struct resource *r = platform_get_resource_byname(pdev, IORESOURCE_MEM, ad[i]);

		if (!r || resource_size(r) < k7d_boy[i])
			return dev_err_probe(&pdev->dev, -EINVAL, "kk: drm: reg %s eksik\n", ad[i]);
		k->hw[i] = devm_ioremap(&pdev->dev, r->start, resource_size(r));
		if (!k->hw[i])
			return -ENOMEM;
	}
	n = of_parse_phandle(pdev->dev.of_node, "karakutu,lm36274", 0);
	if (n) {
		k->lm = of_find_i2c_device_by_node(n);
		of_node_put(n);
	}
	if (!k->lm)
		return dev_err_probe(&pdev->dev, -EPROBE_DEFER, "kk: drm: LM36274 i2c aygiti yok\n");
	return 0;
}

static int k7d_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct backlight_properties bp = { .type = BACKLIGHT_RAW, .max_brightness = K7C_BL_PANEL_AZAMI };
	struct reserved_mem *rm;
	struct device_node *rn;
	struct k7d *k;
	int r;

	k = devm_drm_dev_alloc(dev, &k7d_drv, struct k7d, drm);
	if (IS_ERR(k))
		return PTR_ERR(k);
	k->dev = dev;
	mutex_init(&k->yaz_kilit);
	mutex_init(&k->tetik_kilit);
	mutex_init(&k->kare_kilit);
	INIT_WORK(&k->vbl_is, k7d_vbl_is_fn);
	hrtimer_init(&k->vbl_zaman, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	k->vbl_zaman.function = k7d_vbl_zaman;
	k->uyanma = K7C_BL_UYANMA;
	k->lm04_son = 0xdeadbeef;
	k->lm05_son = 0xdeadbeef;
	platform_set_drvdata(pdev, k);
	r = k7d_kaynak(pdev, k);
	if (r)
		return r;

	rn = of_parse_phandle(dev->of_node, "memory-region", 0);
	rm = rn ? of_reserved_mem_lookup(rn) : NULL;
	of_node_put(rn);
	if (!rm)
		return dev_err_probe(dev, -EINVAL, "kk: drm: ekran havuzu (memory-region) yok\n");
	k->havuz = rm->base;
	k->havuz_boy = rm->size;
	r = of_reserved_mem_device_init(dev);
	if (r)
		return dev_err_probe(dev, r, "kk: drm: havuz baglanamadi\n");
	/* G90: DSS adresleri 32 bit (D2_ADDR0); havuz (CMA, 4 GB altı) dışına düşen ayırma da 32 bit kalır */
	r = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (r)
		return dev_err_probe(dev, r, "kk: drm: 32 bit DMA maskesi\n");

	/* arka ışık kipi: LM36274 0x02 bit3 (1 doğrusal; önyükleyici 0x68). Yalnız okuma; 0x02 YAZILMAZ (E2-4). */
	r = k7d_oku(k, K7C_LM, 0x02);
	k->bl_dogrusal = (r == (int)0xdeadbeef) ? 1 : !!(r & 0x08);
	k->lm04_son = k7d_oku(k, K7C_LM, 0x04);
	k->lm05_son = k7d_oku(k, K7C_LM, 0x05);
	bp.brightness = 881;	/* G88: önyükleyici kodu 1252'ye denk seviye (bl_lvl_map(881) = 1252) */
	k->bl = devm_backlight_device_register(dev, "kirin710-bl", dev, k, &k7d_bl_ops, &bp);
	if (IS_ERR(k->bl))
		return PTR_ERR(k->bl);

	k->pd.base = k->sahte_kip ? (void __iomem *)k->sahte[K7C_DSS] + K7C_DSI : k->hw[K7C_DSS] + K7C_DSI;
	k->pd.max_data_lanes = 4;
	k->pd.phy_ops = &k7d_phy_ops;
	k->pd.host_ops = &k7d_host_ops;
	k->pd.io_write = k7d_dsi_yaz;
	k->pd.io_read = k7d_dsi_oku;
	k->pd.priv_data = k;
	k->dsi = dw_mipi_dsi_probe(pdev, &k->pd);
	if (IS_ERR(k->dsi))
		return dev_err_probe(dev, PTR_ERR(k->dsi), "kk: drm: DW DSI\n");
	if (!k->dsi_bagli) {
		dw_mipi_dsi_remove(k->dsi);
		return dev_err_probe(dev, -EPROBE_DEFER, "kk: drm: panel henuz baglanmadi\n");
	}

	r = drmm_mode_config_init(&k->drm);
	if (r)
		goto dsi;
	k->drm.mode_config.min_width = k->drm.mode_config.max_width = k7c_boe.hact;
	k->drm.mode_config.min_height = k->drm.mode_config.max_height = k7c_boe.vact;
	k->drm.mode_config.funcs = &k7d_mc_funcs;
	k->drm.mode_config.helper_private = &k7d_mc_helper;
	r = drm_universal_plane_init(&k->drm, &k->plane, 0, &k7d_plane_funcs, k7d_bicim, ARRAY_SIZE(k7d_bicim), NULL,
				     DRM_PLANE_TYPE_PRIMARY, "D2");
	if (r)
		goto dsi;
	drm_plane_helper_add(&k->plane, &k7d_plane_helper);
	r = drm_crtc_init_with_planes(&k->drm, &k->crtc, &k->plane, NULL, &k7d_crtc_funcs, "OV0");
	if (r)
		goto dsi;
	drm_crtc_helper_add(&k->crtc, &k7d_crtc_helper);
	r = drm_simple_encoder_init(&k->drm, &k->enc, DRM_MODE_ENCODER_DSI);
	if (r)
		goto dsi;
	k->enc.possible_crtcs = drm_crtc_mask(&k->crtc);
	r = dw_mipi_dsi_bind(k->dsi, &k->enc);
	if (r)
		goto dsi;
	drm_mode_config_reset(&k->drm);
	/* G90: vblank (1 CRTC). Kaynak: LDI vsync kesmesi; sahte kipte ya da kesme yoksa hrtimer benzetimi */
	r = drm_vblank_init(&k->drm, 1);
	if (r)
		goto bind;
	k->vbl_periyot = ns_to_ktime(div_u64((u64)k7p_mod.htotal * k7p_mod.vtotal * 1000000ull, k7p_mod.clock));
	if (k->sahte_kip && vblank_kip == 1) {
		/* kuru koşu: maske dizisinin yazma izi (ilk, aç, kapa) sahte yazmaç dosyasında; sonra benzetim */
		r = k7d_kesme_maske(k, K7D_KESME_ILK);
		r |= k7d_kesme_maske(k, K7D_KESME_AC);
		r |= k7d_kesme_maske(k, K7D_KESME_KAPA);
		dev_info(dev, "kk: drm: SAHTE vblank maske dizisi: %d\n", r);
	}
	k->vkip = (vblank_kip == 1 && !k->sahte_kip) ? 1 : 2;
	k->irq = k->vkip == 1 ? platform_get_irq_optional(pdev, 0) : -ENXIO;
	if (k->vkip == 1 && k->irq > 0) {
		/* önce bütün kaynakları maskele (4.9 dpe_interrupt_mask), sonra hattı iste */
		r = k7d_kesme_maske(k, K7D_KESME_ILK);
		if (!r)
			r = devm_request_threaded_irq(dev, k->irq, NULL, k7d_kesme, IRQF_ONESHOT, "kirin710-ldi", k);
		if (r) {
			dev_warn(dev, "kk: drm: LDI kesmesi alinamadi (%d) -> hrtimer benzetimi\n", r);
			k->vkip = 2;
		}
	} else {
		k->vkip = 2;
	}
	dev_info(dev, "kk: drm: vblank kaynagi %s (irq %d, kare %lld us)\n", k->vkip == 1 ? "LDI vsync kesmesi" :
		 "hrtimer benzetimi", k->irq, ktime_to_us(k->vbl_periyot));
	k7d_devral(k);
	if (k->devralindi)
		drm_crtc_vblank_on(&k->crtc);
	if (!k->sahte_kip)
		drm_aperture_remove_framebuffers(&k7d_drv);	/* simplefb devri */
	WRITE_ONCE(k7d_tek, k);
	r = drm_dev_register(&k->drm, 0);
	if (r)
		goto bind;
	drm_fbdev_dma_setup(&k->drm, 32);
	dev_info(dev, "kk: drm: hazir (%s; havuz %pa + 0x%llx; arka isik %s; yazma %u, red %u)\n",
		 k->sahte_kip ? "SAHTE" : "donanim", &k->havuz, (u64)k->havuz_boy, k->bl_dogrusal ? "dogrusal" : "ustel",
		 k->n_iz, k->n_red);
	return 0;
bind:
	dw_mipi_dsi_unbind(k->dsi);
dsi:
	dw_mipi_dsi_remove(k->dsi);
	return r;
}

static void k7d_remove(struct platform_device *pdev)
{
	struct k7d *k = platform_get_drvdata(pdev);

	drm_dev_unregister(&k->drm);
	drm_atomic_helper_shutdown(&k->drm);
	WRITE_ONCE(k->vbl_acik, false);
	hrtimer_cancel(&k->vbl_zaman);
	cancel_work_sync(&k->vbl_is);
	if (k->vkip == 1 && k->irq > 0)
		k7d_kesme_maske(k, K7D_KESME_KAPA);
	kvfree(k->kare);
	dw_mipi_dsi_unbind(k->dsi);
	dw_mipi_dsi_remove(k->dsi);
	of_reserved_mem_device_release(&pdev->dev);
}

static void k7d_shutdown(struct platform_device *pdev)
{
	drm_atomic_helper_shutdown(&((struct k7d *)platform_get_drvdata(pdev))->drm);
}

static const struct of_device_id k7d_of[] = { { .compatible = "karakutu,kirin710-drm" }, { } };
MODULE_DEVICE_TABLE(of, k7d_of);

static struct platform_driver k7d_pdrv = {
	.probe = k7d_probe,
	.remove = k7d_remove,
	.shutdown = k7d_shutdown,
	.driver = { .name = "kirin710-drm", .of_match_table = k7d_of, .dev_groups = k7d_groups },
};

/* ---------------- panel: BOE NT36682A (DCS yalnız 4.9 DT komutları) ---------------- */
struct k7p {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
};
static struct k7p *k7p_tek;	/* G119: DCS durum okuması (tek örnek) */
static int k7p_guc_kipi(u8 *m)
{
	struct k7p *p = READ_ONCE(k7p_tek);

	return p ? mipi_dsi_dcs_get_power_mode(p->dsi, m) : -ENODEV;
}

static const struct drm_display_mode k7p_mod = {
	.clock = 192000,
	.hdisplay = 1080, .hsync_start = 1080 + 196, .hsync_end = 1080 + 196 + 16, .htotal = 1338,
	.vdisplay = 2312, .vsync_start = 2312 + 10, .vsync_end = 2312 + 10 + 10, .vtotal = 2386,
	.width_mm = 68, .height_mm = 145,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

/* 4.9 "29 01 00 00 0a 00 02 ff 10": GENERIC LONG WRITE (0x29), 2 bayt. Ana hat mipi_dsi_generic_write 2 baytı
 * kısa pakete (0x23) çevirirdi; 4.9 ile aynı paket türü için ileti doğrudan kurulur. */
static int k7p_ff10(struct mipi_dsi_device *d)
{
	static const u8 b[2] = { 0xff, 0x10 };
	struct mipi_dsi_msg m = { .channel = d->channel, .type = MIPI_DSI_GENERIC_LONG_WRITE, .tx_buf = b, .tx_len = 2,
				  .flags = MIPI_DSI_MSG_USE_LPM };

	return d->host->ops->transfer(d->host, &m) < 0 ? -EIO : 0;
}

static int k7p_prepare(struct drm_panel *p)
{
	struct k7p *k = container_of(p, struct k7p, panel);
	struct k7d *c = READ_ONCE(k7d_tek);
	struct k7c_io io;
	u32 st = 0;
	int r;

	/* F12: PLL kilidi + 4 şerit durağan (4.9 mipi_init yalnız okuma kısmı); yoksa DCS GÖNDERİLMEZ */
	if (!c)
		return -ENODEV;
	io = k7d_io(c);
	r = k7c_pll_denetle(&io, 50, &st);
	dev_info(&k->dsi->dev, "kk: panel: PLL denetimi PHY_STATUS 0x%04x -> %s\n", st,
		 r ? "KILIT YOK: DCS GONDERILMEDI (DUR)" : "kilit + 4 serit duragan");
	if (r)
		return -EIO;
	r = k7p_ff10(k->dsi);
	udelay(10);
	if (!r)
		r = mipi_dsi_dcs_exit_sleep_mode(k->dsi);
	msleep(10);
	if (!r)
		r = mipi_dsi_dcs_set_display_on(k->dsi);
	udelay(10);
	dev_info(&k->dsi->dev, "kk: panel: acma komutlari (ff 10, 0x11, 0x29) %s\n", r ? "HATA" : "tamam");
	return r;
}

static int k7p_enable(struct drm_panel *p)
{
	msleep(100);	/* dis-on-cmds-delay-margin 100 ms: ilk parlaklık yazmasından önce */
	return 0;
}

static int k7p_disable(struct drm_panel *p)
{
	struct k7p *k = container_of(p, struct k7p, panel);
	int r = mipi_dsi_dcs_set_display_off(k->dsi);

	msleep(20);
	r |= mipi_dsi_dcs_enter_sleep_mode(k->dsi);
	msleep(70);
	dev_info(&k->dsi->dev, "kk: panel: kapama komutlari (0x28, 0x10) %s\n", r ? "HATA" : "tamam");
	return r;
}

static int k7p_get_modes(struct drm_panel *p, struct drm_connector *c)
{
	struct drm_display_mode *m = drm_mode_duplicate(c->dev, &k7p_mod);

	if (!m)
		return -ENOMEM;
	drm_mode_set_name(m);
	drm_mode_probed_add(c, m);
	c->display_info.width_mm = m->width_mm;
	c->display_info.height_mm = m->height_mm;
	return 1;
}

static const struct drm_panel_funcs k7p_funcs = {
	.prepare = k7p_prepare,
	.enable = k7p_enable,
	.disable = k7p_disable,
	.get_modes = k7p_get_modes,
};

static int k7p_probe(struct mipi_dsi_device *d)
{
	struct k7p *k = devm_kzalloc(&d->dev, sizeof(*k), GFP_KERNEL);
	int r;

	if (!k)
		return -ENOMEM;
	k->dsi = d;
	mipi_dsi_set_drvdata(d, k);
	WRITE_ONCE(k7p_tek, k);
	d->lanes = 4;
	d->format = MIPI_DSI_FMT_RGB888;
	d->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST | MIPI_DSI_MODE_LPM;	/* EOT açık, sürekli saat */
	drm_panel_init(&k->panel, &d->dev, &k7p_funcs, DRM_MODE_CONNECTOR_DSI);
	r = drm_panel_of_backlight(&k->panel);
	if (r)
		return r;
	drm_panel_add(&k->panel);
	r = mipi_dsi_attach(d);
	if (r)
		drm_panel_remove(&k->panel);
	return r;
}

static void k7p_remove(struct mipi_dsi_device *d)
{
	struct k7p *k = mipi_dsi_get_drvdata(d);

	mipi_dsi_detach(d);
	drm_panel_remove(&k->panel);
}

static const struct of_device_id k7p_of[] = { { .compatible = "karakutu,boe-nt36682a" }, { } };
MODULE_DEVICE_TABLE(of, k7p_of);

static struct mipi_dsi_driver k7p_drv = {
	.probe = k7p_probe,
	.remove = k7p_remove,
	.driver = { .name = "kirin710-boe-nt36682a", .of_match_table = k7p_of },
};

static int __init k7d_init(void)
{
	int r = mipi_dsi_driver_register(&k7p_drv);

	if (r)
		return r;
	r = platform_driver_register(&k7d_pdrv);
	if (r)
		mipi_dsi_driver_unregister(&k7p_drv);
	return r;
}
module_init(k7d_init);

static void __exit k7d_exit(void)
{
	platform_driver_unregister(&k7d_pdrv);
	mipi_dsi_driver_unregister(&k7p_drv);
}
module_exit(k7d_exit);

MODULE_DESCRIPTION("Kirin 710 display (Kara Kutu E2-3): DSS + DW MIPI DSI glue + BOE NT36682A + LM36274");
MODULE_LICENSE("GPL");
