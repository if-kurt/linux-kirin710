// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G84 E2-1: ekran devralma durumu - YALNIZ OKUMA döküm (kk-guc-teshis / kk-wifi-m0 deseni).
 *
 * Bootloader'ın bıraktığı canlı ekran durumunu okur: saat/reset/güç durumu, DSS iç blokları, DSI host,
 * panel beslemesi (PMIC ldo4/ldo17), panel GPIO'ları. HİÇBİR YAZMA YOK: writel/regmap_write/oku-değiştir-yaz yok;
 * bölge talep edilmez (CRG başka sürücülerin de). Çıktı "kk: ekran: ..." kmsg satırları; sysfs "durum" son
 * bekçi kararlarını gösterir (önbellek; okuma donanıma gitmez).
 *
 * İki sınıf:
 *  - GÜVENLİ (açılışta ve ikinci_sn sonra otomatik): PERI CRG durum yazmaçları, MEDIA1 CRG (bekçi M), PMIC
 *    (SPMI regmap), panel GPIO bankaları (kapı + reset bekçisi).
 *  - TAM (yalnız sysfs "oku" ← "tam" ile elle; yazma değil, yazılımsal tetik): + DSS iç blokları (bekçi D) ve
 *    DSI host (bekçi S). Otomatik değil: bekçiye rağmen erişim hatası (SError → panik → reboot) olursa yeni açılış
 *    aynı okumayı kendiliğinden tekrarlamasın.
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
static const u32 kk_blok_min[B_SAYI] = { 0x160, 0x88, 0x80208, 0x404, 0x404 };
static const u32 kk_blok_max[B_SAYI] = { 0x1000, 0x1000, 0xc0000, 0x1000, 0x1000 };

#define B(v, n)		(((v) >> (n)) & 1)

/* DSS alt blok tabanları (soc_dss_interface.h:464-476, 595-635) */
#define DSS_DSI0	0x01000
#define DSS_MCTL_SYS	0x10000
#define DSS_MCTL_CTL(i)	(0x10800 + 0x100 * (i))
#define DSS_GLB		0x12000
#define DSS_OVL(i)	(0x60000 + 0x400 * (i))
#define DSS_DBUF0	0x6d000
#define DSS_LDI0	0x7d000
#define DSS_SMMU	0x80000

/* 4.9 g_dss_module_base (hisi_overlay_utils_dssv320.c:17-190): MCTL RCHn ↔ DMA bloğu. RCH2/3 bu DSS'te yok. */
static const struct { u8 rch; u32 dma; const char *ad; } kk_rch[] = {
	{ 0, 0x52000, "D0" }, { 1, 0x53000, "D1" }, { 4, 0x28000, "VG1" },
	{ 5, 0x40000, "G1" }, { 6, 0x50000, "D2" }, { 7, 0x51000, "D3" },
};

/* DSI0 okunan ofsetler (DW MIPI DSI; 4.9 MIPIDSI_*_OFFSET). 0x6c/0x70/0xb4/0xb8/0xbc/0xc0 YOK. */
static const u16 kk_dsi_of[] = {
	0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x18, 0x2c, 0x30, 0x34, 0x38, 0x3c, 0x40, 0x44, 0x48, 0x4c, 0x50,
	0x54, 0x58, 0x5c, 0x60, 0x64, 0x68, 0x74, 0x78, 0x7c, 0x80, 0x84, 0x88, 0x8c, 0x90, 0x94, 0x98, 0x9c,
	0xa0, 0xa4, 0xa8, 0xac, 0xb0, 0xc4, 0xc8, 0xf0, 0xf4,
};
/* LDI0 (soc_dss_interface.h:2941-2991) */
static const u16 kk_ldi_of[] = {
	0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c, 0x40,
	0x44, 0x54, 0x58, 0x60, 0x64, 0x80, 0x100, 0x104, 0x108, 0x10c, 0x110, 0x210, 0x214, 0x218, 0x21c,
	0x220, 0x228, 0x244, 0x248, 0x24c, 0x258, 0x25c,
};
static const u16 kk_glb_of[] = { 0x000, 0x004, 0x118, 0x11c, 0x120, 0x124, 0x128, 0x12c, 0x130, 0x138, 0x300,
				 0x304, 0x600, 0x604, 0x608 };
static const u16 kk_dbuf_of[] = { 0x00, 0x04, 0x08, 0x0c, 0x3c, 0x44, 0x54, 0x58, 0x5c, 0x60 };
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

static void kk_dss(struct kk_ek *e, u32 m08, u32 st5, u32 rst3)
{
	char t[200];
	u32 v, v2, oen;
	int i, j, o;

	kk_dizi(e, "glb", DSS_GLB, kk_glb_of, ARRAY_SIZE(kk_glb_of));
	o = 0;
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
	/* G84 dersi: v320'de YALNIZ OVL0 ve OVL2 var (4.9 g_dss_module_ovl_base, hisi_overlay_utils_dssv320.c:282-300;
	 * OVL1/OVL3 girdileri 0). OVL1 (0x60400) okuması cihazda SError -> panik verdi (G84, pstore). */
	for (i = 0; i < 4; i += 2) {
		u32 ov = DSS_OVL(i), g = rd(e, B_DSS, ov + 0x10);

		kk_log(e, "ovl%d size=%08x bg=%08x dst_start=%08x dst_end=%08x gcfg=%08x", i, rd(e, B_DSS, ov),
		       rd(e, B_DSS, ov + 0x4), rd(e, B_DSS, ov + 0x8), rd(e, B_DSS, ov + 0xc), g);
		if (i != 0)
			continue;
		for (j = 0; j < 1; j++) {	/* katman 1+ okunmaz: hangi katmanların var olduğu doğrulanmadı */
			u32 l = ov + 0x14 + 0x3c * j, cfg = rd(e, B_DSS, l + 0x20);

			if (cfg || j == 0)
				kk_log(e, "ovl%d katman%d pos=%08x size=%08x alpha=%08x cfg=%08x", i, j, rd(e, B_DSS, l),
				       rd(e, B_DSS, l + 4), rd(e, B_DSS, l + 0x1c), cfg);
		}
	}
	for (i = 0; i < ARRAY_SIZE(kk_rch); i++) {
		u32 d = kk_rch[i].dma;

		oen = rd(e, B_DSS, DSS_MCTL_SYS + 0x160 + 4 * kk_rch[i].rch);
		if (!oen) {
			kk_log(e, "rch%u(%s) OV_OEN=0: kullanilmiyor (okunmadi)", kk_rch[i].rch, kk_rch[i].ad);
			continue;
		}
		kk_log(e, "rch%u(%s) dma oft_x0=%08x oft_y0=%08x stretch_vrt=%08x ctrl=%08x addr0=%08x stride0=%08x num0=%08x status_y=%08x",
		       kk_rch[i].rch, kk_rch[i].ad, rd(e, B_DSS, d), rd(e, B_DSS, d + 4), rd(e, B_DSS, d + 0x18),
		       rd(e, B_DSS, d + 0x1c), rd(e, B_DSS, d + 0x60), rd(e, B_DSS, d + 0x64), rd(e, B_DSS, d + 0x6c),
		       rd(e, B_DSS, d + 0x80));
		kk_log(e, "rch%u(%s) dfc disp_size=%08x pix_in=%08x disp_fmt=%08x", kk_rch[i].rch, kk_rch[i].ad,
		       rd(e, B_DSS, d + 0x100), rd(e, B_DSS, d + 0x104), rd(e, B_DSS, d + 0x10c));
	}
	kk_dizi(e, "dbuf0", DSS_DBUF0, kk_dbuf_of, ARRAY_SIZE(kk_dbuf_of));
	kk_log(e, "smmu scr=%08x cb_ttbr0=%08x", rd(e, B_DSS, DSS_SMMU), rd(e, B_DSS, DSS_SMMU + 0x204));
	/* IFBC/DSC okunmaz: yalnız ortak hisi_overlay_utils.c kullanıyor, v320'de varlığı doğrulanmadı (G84 dersi) */
	kk_dizi(e, "ldi0", DSS_LDI0, kk_ldi_of, ARRAY_SIZE(kk_ldi_of));
	v = rd(e, B_DSS, DSS_LDI0 + 0x54);
	udelay(2000);
	v2 = rd(e, B_DSS, DSS_LDI0 + 0x54);
	kk_log(e, "ldi0 VSTATE 2 ms arayla %08x -> %08x (%s)", v, v2, v == v2 ? "AYNI" : "degisiyor: tarama surer");

	/* S: DSI0 */
	if (!B(st5, 28) || B(rst3, 28)) {
		kk_log(e, "dsi0 OKUNMADI: pclk_dsi0(PERSTAT5 b28)=%u ip_prst_dsi0(PERRSTSTAT3 b28)=%u", B(st5, 28), B(rst3, 28));
		return;
	}
	kk_dizi(e, "dsi0", DSS_DSI0, kk_dsi_of, ARRAY_SIZE(kk_dsi_of));
	v = rd(e, B_DSS, DSS_DSI0);
	kk_log(e, "dsi0 VERSION=0x%08x (dw-mipi-dsi HWVER_131 = 0x31333100 maskeli: %s)", v,
	       (v & 0xffff00) == 0x313300 ? "1.3x" : "farkli");
	v = rd(e, B_DSS, DSS_DSI0 + 0xb0);
	kk_log(e, "dsi0 PHY_STATUS=0x%08x lock(b0)=%u stopstate_clk(b2)=%u stop_l0(b4)=%u l1(b7)=%u l2(b9)=%u; PWR_UP=%u MODE_CFG(cmd=1)=%u LPCLK_CTRL=0x%x",
	       v, B(v, 0), B(v, 2), B(v, 4), B(v, 7), B(v, 9), rd(e, B_DSS, DSS_DSI0 + 4) & 1,
	       rd(e, B_DSS, DSS_DSI0 + 0x34) & 1, rd(e, B_DSS, DSS_DSI0 + 0x94));
	(void)m08;
}

static void kk_dokum(struct kk_ek *e, const char *ne, bool tam)
{
	u32 st1, st3, st5, en1, en3, en5, rst1, rst3, rst5, iso, pwr, ack, m[ARRAY_SIZE(kk_media1_of)] = { 0 };
	bool bm, bd;
	int i, o = 0;
	char t[200];

	mutex_lock(&e->kilit);
	e->n_dokum++;
	kk_log(e, "dokum (%s, %s) basladi; yazma yok", ne, tam ? "TAM: + DSS/DSI" : "guvenli");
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
	scnprintf(e->karar, sizeof(e->karar), "dokum=%u kip=%s bekci_M=%u bekci_D=%u bekci_S=%u gpio4=%u gpio5=%u\n",
		  e->n_dokum, tam ? "tam" : "guvenli", bm, bd, bd && B(st5, 28) && !B(rst3, 28),
		  B(st1, 4) && !B(rst1, 4), B(st1, 5) && !B(rst1, 5));
	kk_pmic(e);
	kk_gpio(e, B_GPIO4, 4, st1, rst1, "pin3 vsp=gpio35, pin7 lcd-reset=gpio39");
	kk_gpio(e, B_GPIO5, 5, st1, rst1, "pin5 vsn=gpio45");
	if (!tam)
		kk_log(e, "DSS/DSI okunmadi (guvenli kip; tam = sysfs oku <- tam)");
	else if (!bd)
		kk_log(e, "DSS/DSI OKUNMADI: bekci D tutmadi");
	else
		kk_dss(e, m[0], st5, rst3);
	kk_log(e, "dokum %u bitti (yazma yok)", e->n_dokum);
	mutex_unlock(&e->kilit);
}

static void kk_ikinci(struct work_struct *w)
{
	kk_dokum(container_of(to_delayed_work(w), struct kk_ek, ikinci), "ikinci_sn", false);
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

/* yazılımsal tetik: "guvenli" ya da "tam"; donanıma yazma değildir */
static ssize_t oku_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t n)
{
	struct kk_ek *e = dev_get_drvdata(dev);

	if (sysfs_streq(buf, "tam"))
		kk_dokum(e, "elle", true);
	else if (sysfs_streq(buf, "guvenli"))
		kk_dokum(e, "elle", false);
	else
		return -EINVAL;
	return n;
}
static DEVICE_ATTR_WO(oku);

static struct attribute *kk_ek_attrs[] = { &dev_attr_durum.attr, &dev_attr_oku.attr, NULL };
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
	kk_log(e, "basladi (yalniz okuma; yazma yolu yok); ikinci guvenli dokum %u sn sonra; DSS/DSI yalniz elle", ikinci_sn);
	kk_dokum(e, "acilis", false);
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
