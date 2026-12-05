// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G84 E2-1 / G85 E2-1b: ekran devralma durumu - YALNIZ OKUMA döküm (kk-guc-teshis / kk-wifi-m0 deseni).
 *
 * Bootloader'ın bıraktığı canlı ekran durumunu okur: saat/reset/güç durumu, DSS iç blokları, DSI host,
 * panel beslemesi (PMIC ldo4/ldo17), panel GPIO'ları. HİÇBİR YAZMA YOK: writel/regmap_write/oku-değiştir-yaz yok;
 * bölge talep edilmez (CRG başka sürücülerin de). Çıktı "kk: ekran: ..." kmsg satırları; sysfs "durum" son
 * bekçi kararlarını gösterir (önbellek; okuma donanıma gitmez).
 *
 * İki sınıf:
 *  - GÜVENLİ (açılışta ve ikinci_sn sonra otomatik): PERI CRG durum yazmaçları, MEDIA1 CRG (bekçi M), PMIC
 *    (SPMI regmap), panel GPIO bankaları (kapı + reset bekçisi).
 *  - BLOK BLOK (G85; yalnız sysfs blok_<ad> ← "1" ile elle; yazılımsal tetik): glb, mctl, ovl0, rch, dbuf, smmu,
 *    ldi, dsi, dsi_surum. Her tetik bekçi M/D (dsi için S) tazeden okur, "blok X basliyor/bitti" yazar: SError
 *    olursa pstore'daki son "basliyor" satırı bloğu kesin söyler, öteki bloklar ayrı tetikte korunur. Otomatik
 *    değil: erişim hatası (SError → panik → reboot) olursa yeni açılış aynı okumayı kendiliğinden tekrarlamasın.
 *    G84 dersi: yalnız 4.9 v320 modül tablosunda/yolunda VAR olan blok, yalnız 4.9'un eriştiği ofsetler okunur
 *    (OVL1 0x60400 okuması SError verdi). İstisna: DSI VERSION 0x00 (4.9 okumaz) ayrı ve son tetik.
 *
 * Bekçiler (bir koşul tutmazsa o blok "OKUNMADI: neden"):
 *  M (MEDIA1 CRG e87ff000): PERPWRSTAT b5 mediasubsys=1, ISOSTAT b6=0, PERRSTSTAT5 b17 ip_rst_media=0 ve
 *    b18 ip_rst_media_crg=0 (soc_crgperiph_interface.h:5841,5617,4099-4101).
 *  D (DSS e8600000): M + MEDIA1 PERRSTSTAT0 (0x38) & 0xc0 == 0 (4.9 dss-boot-check, hisi_ip_regulator.c:352;
 *    taban = ip-regulator çekirdek düğümü reg e87ff000) + MEDIA1 0x08 b14 pclk_dss, b15 clk_edc0, b16 clk_ldi0,
 *    b19 aclk_dss (4.9 DT hi3xxx-clkgate <0x00 ...>, durum = +0x8, hisi-clkgate.c:318).
 *  S (DSI0 e8601000): D + PERI PERSTAT5 b28 pclk_dsi0=1 + PERRSTSTAT3 b28 ip_prst_dsi0=0.
 *  G4/G5 (gpio4 e8a0f000, gpio5 e8a10000): PERSTAT1 b4/b5 pclk_gpioN=1 + PERRSTSTAT1 b4/b5=0.
 * Okunmayanlar (okuma yan etkili ya da gereksiz): DSI GEN_HDR 0x6c, GEN_PLD_DATA 0x70 (okuma FIFO'dan çeker),
 *  PHY_TST_CTRL0/1 0xb4/0xb8, INT_ST0/1 0xbc/0xc0 (okununca silinir); MCTL mutex kilit yazmaçları; PHY iç
 *  test kodları (erişim yazma ister); LM36274 (kk-lm36274 sysfs'i okunur; 0x0F hiç okunmaz).
 */
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/spmi.h>
#include <linux/workqueue.h>

static unsigned int ikinci_sn = 200;	/* P1 bekçisi ~122. sn'de arka ışığı kapatır; ikinci döküm sonrası */
module_param(ikinci_sn, uint, 0444);

enum { B_CRG, B_MEDIA1, B_DSS, B_GPIO4, B_GPIO5, B_SAYI };
static const char * const kk_blok_ad[B_SAYI] = { "crg", "media1", "dss", "gpio4", "gpio5" };
/* asgari boy = okunan en büyük ofset + 4; azami = blok boyu */
static const u32 kk_blok_min[B_SAYI] = { 0x160, 0x88, 0x80308, 0x404, 0x404 };
static const u32 kk_blok_max[B_SAYI] = { 0x1000, 0x1000, 0xc0000, 0x1000, 0x1000 };

#define B(v, n)		(((v) >> (n)) & 1)

/* DSS alt blok tabanları (soc_dss_interface.h:464-635). G85: her blok yalnız 4.9 v320 yolunda erişilen bloklardan,
 * okunan her ofset 4.9 v320 kodunun okuduğu/yazdığı yazmaçlardan (G84 dersi: başlıkta tanımlı ≠ donanımda var). */
#define DSS_DSI0	0x01000
#define DSS_MCTL_SYS	0x10000
#define DSS_MCTL_CTL(i)	(0x10800 + 0x100 * (i))
#define DSS_GLB		0x12000
#define DSS_OVL0	0x60000		/* v320: yalnız OVL0 (CTL0) ve OVL2; OVL1/OVL3 YOK (G84 SError) */
#define DSS_DBUF0	0x6d000
#define DSS_LDI0	0x7d000
#define DSS_SMMU	0x80000

/* 4.9 g_dss_module_base (hisi_overlay_utils_dssv320.c:17-190): MCTL RCHn ↔ DMA bloğu. RCH2/3 bu DSS'te yok. */
static const struct { u8 rch; u32 dma; const char *ad; } kk_rch[] = {
	{ 0, 0x52000, "D0" }, { 1, 0x53000, "D1" }, { 4, 0x28000, "VG1" },
	{ 5, 0x40000, "G1" }, { 6, 0x50000, "D2" }, { 7, 0x51000, "D3" },
};
/* RDMA: 4.9 hisi_dss_rdma_init okumaları (hisi_overlay_utils.c:1638-1654): OFT_X0 OFT_Y0 STRETCH_SIZE_VRT CTRL
 * DATA_ADDR0 STRIDE0 STRETCH_STRIDE0 DATA_NUM0; DFC (DMA+0x100) hisi_dss_dfc_init (:2740-2742) DISP_SIZE PIX_IN_NUM DISP_FMT */
static const u16 kk_dma_of[] = { 0x00, 0x04, 0x18, 0x1c, 0x60, 0x64, 0x68, 0x6c };
static const u16 kk_dfc_of[] = { 0x100, 0x104, 0x10c };

/* DSI0: 4.9 hisi_mipi_dsi_v3xx.c'nin eriştiği MIPIDSI_*_OFFSET'ler; yan etkili 0x6c/0x70 (FIFO), 0xb4/0xb8 (PHY test),
 * 0xbc/0xc0 (okununca silinir) YOK. VERSION 0x00'ı 4.9 okumaz: ayrı tetik (blok_dsi_surum). */
static const u16 kk_dsi_of[] = {
	0x04, 0x08, 0x0c, 0x10, 0x14, 0x18, 0x2c, 0x34, 0x38, 0x3c, 0x48, 0x4c, 0x50, 0x54, 0x58, 0x5c, 0x60,
	0x64, 0x68, 0x74, 0x78, 0x84, 0x94, 0x98, 0x9c, 0xa0, 0xa4, 0xa8, 0xb0, 0xf0, 0xf4,
};
/* LDI0: 4.9 v320 yolunun eriştiği LDI_* (hisi_dpe_utils_dssv320.c, hisi_dpe.c, hisi_fb_isr.c). VSTATE 0x54 4.9'da
 * kullanılmıyor: okunmaz. 0x248 CPU_ITF_INTS okuma yan etkisiz (yazmayla silinir). */
static const u16 kk_ldi_of[] = {
	0x000, 0x004, 0x008, 0x00c, 0x010, 0x014, 0x018, 0x01c, 0x024, 0x028, 0x030, 0x034, 0x038, 0x03c, 0x040,
	0x044, 0x048, 0x050, 0x060, 0x080, 0x100, 0x118, 0x210, 0x214, 0x218, 0x21c, 0x220, 0x224, 0x248, 0x24c,
};
/* GLB/MCTL/OVL0: G84'te cihazda sorunsuz okunan liste aynen */
static const u16 kk_glb_of[] = { 0x000, 0x004, 0x118, 0x11c, 0x120, 0x124, 0x128, 0x12c, 0x130, 0x138, 0x300,
				 0x304, 0x600, 0x604, 0x608 };
/* DBUF0: 4.9 v320 eriştiği DBUF_* (hisi_dpe_utils_dssv320.c:414,531-660) */
static const u16 kk_dbuf_of[] = { 0x00, 0x04, 0x08, 0x18, 0x1c, 0x20, 0x24, 0x48, 0x4c, 0x54, 0x64, 0x68, 0x6c, 0xa8 };
/* SMMU: 4.9 v320 eriştiği (hisi_overlay_utils_dssv320.c:806-829, hisi_fb_isr.c:147): SCR LP_CTRL INTSTAT_NS CB_TTBR0
 * CB_TTBCR ERR_RDADDR. Güvenli dünya yazmaçları (SCR_S 0x710 vb.) OKUNMAZ. */
static const u16 kk_smmu_of[] = { 0x000, 0x008, 0x018, 0x204, 0x20c, 0x304 };
static const u16 kk_media1_of[] = { 0x08, 0x0c, 0x18, 0x1c, 0x28, 0x2c, 0x38, 0x44, 0x80, 0x84 };
/* PMIC (4.9 DT ldo4@14 / ldo17@1F: hisi-ctrl <reg 0x01 0x10>, hisi-vset <reg 0x07>; hisi_regulator_spmi.c:117,172) */
static const struct { const char *ad; u8 ctrl, vset; u32 tablo[8]; } kk_ldo[] = {
	{ "ldo4 (iovcc)", 0x14, 0x4d, { 1725000, 1750000, 1775000, 1800000, 1825000, 1850000, 1875000, 1900000 } },
	{ "ldo17 (vci)", 0x1f, 0x58, { 2600000, 2700000, 2800000, 2850000, 3000000, 3100000, 3200000, 3300000 } },
};

struct kk_ek {
	struct device *dev;
	void __iomem *b[B_SAYI];
	struct device_node *pmic_np;
	struct delayed_work ikinci;
	struct mutex kilit;
	unsigned int n_dokum;
	char karar[384];	/* son bekçi kararları (sysfs durum) */
};

#define kk_log(e, fmt, ...) dev_info((e)->dev, "kk: ekran: [%u] " fmt "\n", (e)->n_dokum, ##__VA_ARGS__)

static u32 rd(struct kk_ek *e, int b, u32 of)
{
	return readl(e->b[b] + of);
}

/* ofset dizisini "of=değer" satırlarına (satır başına 6) döker */
static void kk_dizi(struct kk_ek *e, const char *ad, u32 taban, const u16 *of, int n)
{
	char t[200];
	int i, o = 0, s = 0;

	for (i = 0; i < n; i++) {
		o += scnprintf(t + o, sizeof(t) - o, " %03x=%08x", of[i], rd(e, B_DSS, taban + of[i]));
		if (++s == 6 || i == n - 1) {
			kk_log(e, "%s%s", ad, t);
			o = 0;
			s = 0;
		}
	}
}

static void kk_pmic(struct kk_ek *e)
{
#if IS_ENABLED(CONFIG_SPMI) && IS_ENABLED(CONFIG_REGMAP)
	struct spmi_device *sd;
	struct regmap *rm;
	unsigned int c, v;
	int i;

	if (!e->pmic_np) {
		kk_log(e, "pmic OKUNMADI: karakutu,pmic-okuma yok");
		return;
	}
	sd = spmi_find_device_by_of_node(e->pmic_np);
	if (!sd) {
		kk_log(e, "pmic OKUNMADI: %pOF SPMI aygiti degil", e->pmic_np);
		return;
	}
	rm = dev_get_regmap(&sd->dev, NULL);
	if (!rm) {
		put_device(&sd->dev);
		kk_log(e, "pmic OKUNMADI: kk-spmi-syscon regmap'i yok");
		return;
	}
	for (i = 0; i < ARRAY_SIZE(kk_ldo); i++) {
		if (regmap_read(rm, kk_ldo[i].ctrl, &c) || regmap_read(rm, kk_ldo[i].vset, &v)) {	/* yalnız okuma */
			kk_log(e, "pmic %s OKUNMADI: regmap_read hata", kk_ldo[i].ad);
			continue;
		}
		kk_log(e, "pmic %s ctrl[0x%02x]=0x%02x acik(b0)=%u eco(b4)=%u vset[0x%02x]=0x%02x -> %u uV",
		       kk_ldo[i].ad, kk_ldo[i].ctrl, c, B(c, 0), B(c, 4), kk_ldo[i].vset, v, kk_ldo[i].tablo[v & 7]);
	}
	put_device(&sd->dev);
#else
	kk_log(e, "pmic OKUNMADI: CONFIG_SPMI/REGMAP yok");
#endif
}

static void kk_gpio(struct kk_ek *e, int b, int bit, u32 st1, u32 rst1, const char *pinler)
{
	u32 dir, dat;

	if (!B(st1, bit) || B(rst1, bit)) {
		kk_log(e, "%s OKUNMADI: pclk=%u reset=%u", kk_blok_ad[b], B(st1, bit), B(rst1, bit));
		return;
	}
	dir = rd(e, b, 0x400);
	dat = rd(e, b, 0x3fc);	/* GPIODATA tüm pinler (adres maskesi 0xff) */
	kk_log(e, "%s DIR=0x%02x DATA=0x%02x (%s)", kk_blok_ad[b], dir & 0xff, dat & 0xff, pinler);
	kk_log(e, "%s %s", kk_blok_ad[b], b == B_GPIO4 ?
	       (B(dat, 3) ? "vsp(pin3)=1" : "vsp(pin3)=0") : (B(dat, 5) ? "vsn(pin5)=1" : "vsn(pin5)=0"));
	if (b == B_GPIO4)
		kk_log(e, "gpio4 lcd-reset(pin7)=%u yon=%s, vsp yon=%s", B(dat, 7), B(dir, 7) ? "cikis" : "giris",
		       B(dir, 3) ? "cikis" : "giris");
	else
		kk_log(e, "gpio5 vsn yon=%s", B(dir, 5) ? "cikis" : "giris");
}

/* ---------------- G85: DSS blok blok (her blok ayrı sysfs tetiği) ---------------- */
enum { K_GLB, K_MCTL, K_OVL0, K_RCH, K_DBUF, K_SMMU, K_LDI, K_DSI, K_DSI_SURUM, K_SAYI };
static const char * const kk_kblok_ad[K_SAYI] = { "glb", "mctl", "ovl0", "rch", "dbuf", "smmu", "ldi", "dsi", "dsi_surum" };

static void kk_k_glb(struct kk_ek *e)
{
	kk_dizi(e, "glb", DSS_GLB, kk_glb_of, ARRAY_SIZE(kk_glb_of));
}

static void kk_k_mctl(struct kk_ek *e)
{
	char t[200];
	int i, j, o = 0;

	for (i = 0; i < 9; i++)
		o += scnprintf(t + o, sizeof(t) - o, " rch%d=%x", i, rd(e, B_DSS, DSS_MCTL_SYS + (i == 8 ? 0x15c : 0x160 + 4 * i)));
	kk_log(e, "mctl_sys OV_OEN%s", t);
	o = 0;
	for (i = 0; i < 7; i++)
		o += scnprintf(t + o, sizeof(t) - o, " %03x=%08x", 0x180 + 4 * i, rd(e, B_DSS, DSS_MCTL_SYS + 0x180 + 4 * i));
	kk_log(e, "mctl_sys RCH_OV_SEL%s clk_sel=%08x clk_en=%08x mod_clk_sel=%08x mod_clk_en=%08x", t,
	       rd(e, B_DSS, DSS_MCTL_SYS + 0x1f0), rd(e, B_DSS, DSS_MCTL_SYS + 0x1f4),
	       rd(e, B_DSS, DSS_MCTL_SYS + 0x1f8), rd(e, B_DSS, DSS_MCTL_SYS + 0x1fc));
	for (i = 0; i < 6; i++) {
		u32 c = DSS_MCTL_CTL(i);

		o = 0;
		for (j = 0; j < 8; j++)
			o += scnprintf(t + o, sizeof(t) - o, "%x", rd(e, B_DSS, c + 0x30 + 4 * j) & 0xf);
		kk_log(e, "mctl_ctl%d en=%x itf=%x dbuf=%x ov=%x rch0-7=%s rch8=%x top=%x status=%x clk_en=%x", i,
		       rd(e, B_DSS, c), rd(e, B_DSS, c + 0x0c), rd(e, B_DSS, c + 0x10), rd(e, B_DSS, c + 0x18), t,
		       rd(e, B_DSS, c + 0x2c), rd(e, B_DSS, c + 0x50), rd(e, B_DSS, c + 0x68), rd(e, B_DSS, c + 0x84));
	}
}

static void kk_k_ovl0(struct kk_ek *e)
{
	u32 l = DSS_OVL0 + 0x14;	/* yalnız OVL0 katman 0 (G84'te okunan) */

	kk_log(e, "ovl0 size=%08x bg=%08x dst_start=%08x dst_end=%08x gcfg=%08x", rd(e, B_DSS, DSS_OVL0),
	       rd(e, B_DSS, DSS_OVL0 + 0x4), rd(e, B_DSS, DSS_OVL0 + 0x8), rd(e, B_DSS, DSS_OVL0 + 0xc),
	       rd(e, B_DSS, DSS_OVL0 + 0x10));
	kk_log(e, "ovl0 katman0 pos=%08x size=%08x alpha=%08x cfg=%08x", rd(e, B_DSS, l), rd(e, B_DSS, l + 4),
	       rd(e, B_DSS, l + 0x1c), rd(e, B_DSS, l + 0x20));
}

/* yalnız MCTL OV_OEN != 0 olan kanal (G84: yalnız RCH6 = D2) */
static void kk_k_rch(struct kk_ek *e)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(kk_rch); i++) {
		u32 d = kk_rch[i].dma, oen = rd(e, B_DSS, DSS_MCTL_SYS + 0x160 + 4 * kk_rch[i].rch);
		char ad[24];

		if (!oen) {
			kk_log(e, "rch%u(%s) OV_OEN=0: kullanilmiyor (okunmadi)", kk_rch[i].rch, kk_rch[i].ad);
			continue;
		}
		scnprintf(ad, sizeof(ad), "rch%u(%s) dma", kk_rch[i].rch, kk_rch[i].ad);
		kk_dizi(e, ad, d, kk_dma_of, ARRAY_SIZE(kk_dma_of));
		scnprintf(ad, sizeof(ad), "rch%u(%s) dfc", kk_rch[i].rch, kk_rch[i].ad);
		kk_dizi(e, ad, d, kk_dfc_of, ARRAY_SIZE(kk_dfc_of));
	}
}

static void kk_k_dbuf(struct kk_ek *e)
{
	kk_dizi(e, "dbuf0", DSS_DBUF0, kk_dbuf_of, ARRAY_SIZE(kk_dbuf_of));
}

static void kk_k_smmu(struct kk_ek *e)
{
	kk_dizi(e, "smmu", DSS_SMMU, kk_smmu_of, ARRAY_SIZE(kk_smmu_of));
}

static void kk_k_ldi(struct kk_ek *e)
{
	u32 h0, h1, h2, v0, v1, v2, f1, f2;

	kk_dizi(e, "ldi0", DSS_LDI0, kk_ldi_of, ARRAY_SIZE(kk_ldi_of));
	h0 = rd(e, B_DSS, DSS_LDI0); h1 = rd(e, B_DSS, DSS_LDI0 + 4); h2 = rd(e, B_DSS, DSS_LDI0 + 8);
	v0 = rd(e, B_DSS, DSS_LDI0 + 0xc); v1 = rd(e, B_DSS, DSS_LDI0 + 0x10); v2 = rd(e, B_DSS, DSS_LDI0 + 0x14);
	/* 4.9 hisi_dpe_utils_dssv320.c:753-766 (MIPI video): HRZ_CTRL0 = hfp | ((hbp + hpw - 1) << 16), HRZ_CTRL1 = 0,
	 * HRZ_CTRL2 = xres - 1; VRT_CTRL0 = vfp | (vbp << 16), VRT_CTRL1 = vpw - 1, VRT_CTRL2 = yres - 1.
	 * DT (FDT:21165-21170) ile beklenen: 0x003d00c4 0 0x437 / 0x0036000a 9 0x907 */
	kk_log(e, "ldi0 cozum: hfp=%u hbp+hpw-1=%u hrz1=%u xres=%u | vfp=%u vbp=%u vpw=%u yres=%u; DT beklenen %s",
	       h0 & 0xfff, (h0 >> 16) & 0xfff, h1, (h2 & 0xfff) + 1, v0 & 0xfff, (v0 >> 16) & 0xfff, (v1 & 0xfff) + 1,
	       (v2 & 0xfff) + 1, (h0 == 0x003d00c4 && h1 == 0 && h2 == 0x437 && v0 == 0x0036000a && v1 == 9 && v2 == 0x907) ?
	       "AYNI" : "FARKLI");
	f1 = rd(e, B_DSS, DSS_LDI0 + 0x118);
	msleep(50);
	f2 = rd(e, B_DSS, DSS_LDI0 + 0x118);
	kk_log(e, "ldi0 FRM_VALID_DBG 50 ms arayla %08x -> %08x; LDI_CTRL b0(ldi_en)=%u", f1, f2,
	       rd(e, B_DSS, DSS_LDI0 + 0x24) & 1);
}

static void kk_k_dsi(struct kk_ek *e)
{
	u32 v, v2;

	kk_dizi(e, "dsi0", DSS_DSI0, kk_dsi_of, ARRAY_SIZE(kk_dsi_of));
	v = rd(e, B_DSS, DSS_DSI0 + 0xb0);
	msleep(20);
	v2 = rd(e, B_DSS, DSS_DSI0 + 0xb0);
	kk_log(e, "dsi0 PHY_STATUS=0x%08x (20 ms sonra 0x%08x) lock(b0)=%u stopstate_clk(b2)=%u stop_l0(b4)=%u l1(b7)=%u l2(b9)=%u; PWR_UP=%u MODE_CFG(cmd=1)=%u LPCLK_CTRL=0x%x PHY_IF_CFG=0x%x",
	       v, v2, B(v, 0), B(v, 2), B(v, 4), B(v, 7), B(v, 9), rd(e, B_DSS, DSS_DSI0 + 4) & 1,
	       rd(e, B_DSS, DSS_DSI0 + 0x34) & 1, rd(e, B_DSS, DSS_DSI0 + 0x94), rd(e, B_DSS, DSS_DSI0 + 0xa4));
}

/* VERSION (0x00): DW MIPI DSI çekirdeğinin sürüm yazmacı; 4.9 okumuyor (blok var: 0x04-0xf4 4.9'da erişiliyor). En son. */
static void kk_k_dsi_surum(struct kk_ek *e)
{
	u32 v = rd(e, B_DSS, DSS_DSI0);

	kk_log(e, "dsi0 VERSION=0x%08x (dw-mipi-dsi 1.3x = 0x3133xxxx: %s)", v, (v & 0xffff0000) == 0x31330000 ? "evet" : "farkli");
}

static void (* const kk_kblok_fn[K_SAYI])(struct kk_ek *e) = {
	kk_k_glb, kk_k_mctl, kk_k_ovl0, kk_k_rch, kk_k_dbuf, kk_k_smmu, kk_k_ldi, kk_k_dsi, kk_k_dsi_surum,
};

/* Bekçi D (+ DSI için S) tazeden okunur; blok başı/sonu satırı: SError olursa pstore'daki son "basliyor" satırı bloğu söyler */
static int kk_blok_oku(struct kk_ek *e, int k)
{
	u32 pwr, iso, rst5, st5, rst3, m08, m38;
	bool bd, dsi = (k == K_DSI || k == K_DSI_SURUM);

	mutex_lock(&e->kilit);
	e->n_dokum++;
	pwr = rd(e, B_CRG, 0x158); iso = rd(e, B_CRG, 0x14c); rst5 = rd(e, B_CRG, 0x0a4);
	st5 = rd(e, B_CRG, 0x05c); rst3 = rd(e, B_CRG, 0x08c);
	if (!(B(pwr, 5) && !B(iso, 6) && !B(rst5, 17) && !B(rst5, 18))) {
		kk_log(e, "blok %s OKUNMADI: bekci M (pwr=%u iso=%u rst=%u/%u)", kk_kblok_ad[k], B(pwr, 5), B(iso, 6),
		       B(rst5, 17), B(rst5, 18));
		goto son;
	}
	m08 = rd(e, B_MEDIA1, 0x08);
	m38 = rd(e, B_MEDIA1, 0x38);
	bd = !(m38 & 0xc0) && B(m08, 14) && B(m08, 15) && B(m08, 16) && B(m08, 19);
	if (!bd) {
		kk_log(e, "blok %s OKUNMADI: bekci D (m38&0xc0=0x%x pclk_dss=%u edc0=%u ldi0=%u aclk_dss=%u)", kk_kblok_ad[k],
		       m38 & 0xc0, B(m08, 14), B(m08, 15), B(m08, 16), B(m08, 19));
		goto son;
	}
	if (dsi && (!B(st5, 28) || B(rst3, 28))) {
		kk_log(e, "blok %s OKUNMADI: bekci S pclk_dsi0=%u ip_prst_dsi0=%u", kk_kblok_ad[k], B(st5, 28), B(rst3, 28));
		goto son;
	}
	kk_log(e, "blok %s basliyor (bekci M/D%s tuttu; yazma yok)", kk_kblok_ad[k], dsi ? "/S" : "");
	kk_kblok_fn[k](e);
	kk_log(e, "blok %s bitti", kk_kblok_ad[k]);
son:
	mutex_unlock(&e->kilit);
	return 0;
}

static void kk_dokum(struct kk_ek *e, const char *ne)
{
	u32 st1, st3, st5, en1, en3, en5, rst1, rst3, rst5, iso, pwr, ack, m[ARRAY_SIZE(kk_media1_of)] = { 0 };
	bool bm, bd;
	int i, o = 0;
	char t[200];

	mutex_lock(&e->kilit);
	e->n_dokum++;
	kk_log(e, "dokum (%s, guvenli) basladi; yazma yok", ne);
	en1 = rd(e, B_CRG, 0x018); st1 = rd(e, B_CRG, 0x01c);
	en3 = rd(e, B_CRG, 0x038); st3 = rd(e, B_CRG, 0x03c);
	en5 = rd(e, B_CRG, 0x058); st5 = rd(e, B_CRG, 0x05c);
	rst1 = rd(e, B_CRG, 0x074); rst3 = rd(e, B_CRG, 0x08c); rst5 = rd(e, B_CRG, 0x0a4);
	iso = rd(e, B_CRG, 0x14c); pwr = rd(e, B_CRG, 0x158); ack = rd(e, B_CRG, 0x15c);
	kk_log(e, "crg PERCLKEN1/PERSTAT1=%08x/%08x PERCLKEN3/PERSTAT3=%08x/%08x PERCLKEN5/PERSTAT5=%08x/%08x",
	       en1, st1, en3, st3, en5, st5);
	kk_log(e, "crg PERRSTSTAT1=%08x PERRSTSTAT3=%08x PERRSTSTAT5=%08x ISOSTAT=%08x PERPWRSTAT=%08x PERPWRACK=%08x",
	       rst1, rst3, rst5, iso, pwr, ack);
	kk_log(e, "crg ozet: media pwr(b5)=%u iso(b6)=%u rst_media(b17)=%u rst_media_crg(b18)=%u; pclk_dsi0=%u prst_dsi0=%u; txdphy0 cfg(b28)=%u ref(b29)=%u; pclk_gpio4=%u gpio5=%u",
	       B(pwr, 5), B(iso, 6), B(rst5, 17), B(rst5, 18), B(st5, 28), B(rst3, 28), B(st3, 28), B(st3, 29),
	       B(st1, 4), B(st1, 5));

	bm = B(pwr, 5) && !B(iso, 6) && !B(rst5, 17) && !B(rst5, 18);
	bd = false;
	if (!bm) {
		kk_log(e, "media1 OKUNMADI: bekci M tutmadi");
	} else {
		for (i = 0; i < ARRAY_SIZE(kk_media1_of); i++) {
			m[i] = rd(e, B_MEDIA1, kk_media1_of[i]);
			o += scnprintf(t + o, sizeof(t) - o, " %02x=%08x", kk_media1_of[i], m[i]);
		}
		kk_log(e, "media1%s", t);
		/* m[0]=0x08 (banka 0 durum), m[6]=0x38 (PERRSTSTAT0) */
		kk_log(e, "media1 ozet: dss-boot-check (0x38 & 0xc0)=0x%02x -> %s; pclk_dss(b14)=%u edc0(b15)=%u ldi0(b16)=%u aclk_dss(b19)=%u; mmbuf/axi (0x28) pclk(b1)=%u aclk(b2)=%u axi_mm(b4)=%u",
		       m[6] & 0xc0, (m[6] & 0xc0) ? "RESET'TE (4.9 SMC yolu)" : "reset disi (4.9 SMC'yi atlar)",
		       B(m[0], 14), B(m[0], 15), B(m[0], 16), B(m[0], 19), B(m[4], 1), B(m[4], 2), B(m[4], 4));
		bd = !(m[6] & 0xc0) && B(m[0], 14) && B(m[0], 15) && B(m[0], 16) && B(m[0], 19);
	}
	scnprintf(e->karar, sizeof(e->karar), "dokum=%u bekci_M=%u bekci_D=%u bekci_S=%u gpio4=%u gpio5=%u\n",
		  e->n_dokum, bm, bd, bd && B(st5, 28) && !B(rst3, 28), B(st1, 4) && !B(rst1, 4), B(st1, 5) && !B(rst1, 5));
	kk_pmic(e);
	kk_gpio(e, B_GPIO4, 4, st1, rst1, "pin3 vsp=gpio35, pin7 lcd-reset=gpio39");
	kk_gpio(e, B_GPIO5, 5, st1, rst1, "pin5 vsn=gpio45");
	kk_log(e, "DSS/DSI otomatik okunmaz (yalniz sysfs blok_<ad> <- 1, blok blok)");
	kk_log(e, "dokum %u bitti (yazma yok)", e->n_dokum);
	mutex_unlock(&e->kilit);
}

static void kk_ikinci(struct work_struct *w)
{
	kk_dokum(container_of(to_delayed_work(w), struct kk_ek, ikinci), "ikinci_sn");
}

static ssize_t durum_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct kk_ek *e = dev_get_drvdata(dev);
	ssize_t n;

	mutex_lock(&e->kilit);	/* yalnız önbellek */
	n = sysfs_emit(buf, "%s", e->karar);
	mutex_unlock(&e->kilit);
	return n;
}
static DEVICE_ATTR_RO(durum);

/* yazılımsal tetik "guvenli": güvenli dökümü yineler; donanıma yazma değildir */
static ssize_t oku_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t n)
{
	if (!sysfs_streq(buf, "guvenli"))
		return -EINVAL;
	kk_dokum(dev_get_drvdata(dev), "elle");
	return n;
}
static DEVICE_ATTR_WO(oku);

/* blok tetikleri: blok_<ad> <- "1" (yazılımsal tetik; donanıma yazma değildir) */
#define KK_BLOK_ATTR(ad, k)									\
static ssize_t blok_##ad##_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t n)	\
{												\
	if (!sysfs_streq(buf, "1"))								\
		return -EINVAL;									\
	kk_blok_oku(dev_get_drvdata(dev), k);							\
	return n;										\
}												\
static DEVICE_ATTR_WO(blok_##ad)
KK_BLOK_ATTR(glb, K_GLB);
KK_BLOK_ATTR(mctl, K_MCTL);
KK_BLOK_ATTR(ovl0, K_OVL0);
KK_BLOK_ATTR(rch, K_RCH);
KK_BLOK_ATTR(dbuf, K_DBUF);
KK_BLOK_ATTR(smmu, K_SMMU);
KK_BLOK_ATTR(ldi, K_LDI);
KK_BLOK_ATTR(dsi, K_DSI);
KK_BLOK_ATTR(dsi_surum, K_DSI_SURUM);

static struct attribute *kk_ek_attrs[] = {
	&dev_attr_durum.attr, &dev_attr_oku.attr, &dev_attr_blok_glb.attr, &dev_attr_blok_mctl.attr,
	&dev_attr_blok_ovl0.attr, &dev_attr_blok_rch.attr, &dev_attr_blok_dbuf.attr, &dev_attr_blok_smmu.attr,
	&dev_attr_blok_ldi.attr, &dev_attr_blok_dsi.attr, &dev_attr_blok_dsi_surum.attr, NULL
};
ATTRIBUTE_GROUPS(kk_ek);

static int kk_ek_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct kk_ek *e;
	int i, ret;

	e = devm_kzalloc(dev, sizeof(*e), GFP_KERNEL);
	if (!e)
		return -ENOMEM;
	e->dev = dev;
	mutex_init(&e->kilit);
	platform_set_drvdata(pdev, e);
	for (i = 0; i < B_SAYI; i++) {
		struct resource r;
		int idx = of_property_match_string(np, "reg-names", kk_blok_ad[i]);

		if (idx < 0 || of_address_to_resource(np, idx, &r))
			return dev_err_probe(dev, -EINVAL, "kk: ekran: reg '%s' yok\n", kk_blok_ad[i]);
		if (resource_size(&r) < kk_blok_min[i] || resource_size(&r) > kk_blok_max[i])
			return dev_err_probe(dev, -EINVAL, "kk: ekran: reg '%s' boyutu 0x%llx (0x%x..0x%x olmali)\n",
					     kk_blok_ad[i], (u64)resource_size(&r), kk_blok_min[i], kk_blok_max[i]);
		e->b[i] = devm_ioremap(dev, r.start, resource_size(&r));	/* talep yok */
		if (!e->b[i])
			return -ENOMEM;
	}
	e->pmic_np = of_parse_phandle(np, "karakutu,pmic-okuma", 0);
	kk_log(e, "basladi (yalniz okuma; yazma yolu yok); ikinci guvenli dokum %u sn sonra; DSS/DSI yalniz elle, blok blok", ikinci_sn);
	kk_dokum(e, "acilis");
	ret = devm_delayed_work_autocancel(dev, &e->ikinci, kk_ikinci);
	if (ret)
		return ret;
	schedule_delayed_work(&e->ikinci, max(ikinci_sn, 5U) * HZ);
	return 0;
}

static void kk_ek_remove(struct platform_device *pdev)
{
	struct kk_ek *e = platform_get_drvdata(pdev);

	of_node_put(e->pmic_np);
}

static const struct of_device_id kk_ek_of_match[] = {
	{ .compatible = "karakutu,ekran-teshis" },
	{ }
};
MODULE_DEVICE_TABLE(of, kk_ek_of_match);

static struct platform_driver kk_ek_driver = {
	.probe = kk_ek_probe,
	.remove = kk_ek_remove,
	.driver = {
		.name = "kk-ekran-teshis",
		.of_match_table = kk_ek_of_match,
		.dev_groups = kk_ek_groups,
	},
};
module_platform_driver(kk_ek_driver);

MODULE_DESCRIPTION("Kara Kutu: ekran devralma durumu salt okuma dokumu (E2-1)");
MODULE_LICENSE("GPL");
