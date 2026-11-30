/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G66 GPU-2: Mali-G51 guc alani (genpd) cekirdegi (saf C; birim testi ayni dosyayi KK_GPU1_BIRIM ile derler).
 *
 * power_on  = GPU-1b IPC enable dizisi (kk-gpu1-cekirdek.h) + 4.9 kbase ek adimlari (work/g66/gpu2/TABLO.md Bolum 1):
 *             S0 -> IPC enable (mailbox-14 {0x30004,0}) -> S7b/S7c kapi -> GPU_ID (ofset 0) ->
 *             reset_toplevel CRG dizisi (4.9 pm_driver.c:1473-1496, 6 yazma, sira ve deger SABIT) ->
 *             RESET_COMPLETED (GPU RAWSTAT 0x20 bit8) <= 500 ms -> son durum kapisi.
 * power_off = IPC disable {0x30104,0} (4.9 kbase_platform_off). CRG'ye kapatma yazmasi YOK.
 * DUR (tekrar yok): IPC ack yok/hatali, durum/kapi bozuk, GPU_ID beklenmedik, reset tamam degil -> enable gonderildiyse
 * disable TAM BIR KEZ, g->dur = 1; sonraki power_on reddedilir (donanima dokunulmaz) ta ki yeniden baslatmaya kadar.
 * Yazma kapsami: mailbox-14 (kk_g1_ipc) + CRG 6 yazma (tablodaki sira/deger; baska off/deger -EPERM)
 *   + G67: GPU'nun KENDI yazmaci GPU_INT_CLEAR (0x24) <- RESET_COMPLETED (0x100), power_on basina TAM 1 kez, CRG dizisinden ONCE
 *   (upstream panfrost_gpu_soft_reset'in reset'ten once yaptigi temizleme; 4.9 kbase_pm_disable_interrupts de reset'ten once GPU_IRQ_CLEAR yazar).
 * GPU okumasi yalniz 0x00 (GPU_ID) ve 0x20 (GPU_IRQ_RAWSTAT), yalniz kapidan sonra. GPU yazmasi yalniz 0x24 <- 0x100 (baska off/deger -EACCES).
 */
#ifndef KK_GPU2_CEKIRDEK_H
#define KK_GPU2_CEKIRDEK_H

#include "kk-gpu1-cekirdek.h"

#define KK_G2_GPU_RAWSTAT	0x20
#define KK_G2_GPU_INT_CLEAR	0x24
#define KK_G2_RESET_BITI	BIT(8)		/* GPU_IRQ RESET_COMPLETED (kbase RESET_COMPLETED = 1<<8) */
#define KK_G2_RESET_MS		500		/* 4.9 RESET_TIMEOUT 500 ms */
#define KK_G2_CRG_ADIM_N	6

struct kk_g2_crg_adim {
	u32 off, val;
	unsigned int sonra_us;	/* 4.9 udelay */
};

/* 4.9 kbase_pm_reset_toplevel (pm_driver.c:1478-1491), HI0005 VAR. Satirlar TABLO.md Bolum 1 adim 5-10. */
static const struct kk_g2_crg_adim kk_g2_crg_dizi[KK_G2_CRG_ADIM_N] = {
	{ 0x34, 0x00000038, 0 },	/* :1478 PERDIS3  <- GPU_CRG_CLOCK_VALUE (saat kapat) */
	{ 0xF0, 0x00010000, 100 },	/* :1479 CLKDIV18 <- POWER_OFF_MASK; udelay(100) :1480 */
	{ 0x84, 0x007c001c, 100 },	/* :1483 PERRSTEN3 <- KBASE_PWR_RESET_VALUE (reset aktif); udelay(100) :1484 */
	{ 0x88, 0x007c001c, 20 },	/* :1485 PERRSTDIS3 <- KBASE_PWR_RESET_VALUE (reset coz); udelay(20) :1486 */
	{ 0xF0, 0x00010001, 0 },	/* :1489 CLKDIV18 <- POWER_ON_MASK */
	{ 0x30, 0x00000038, 100 },	/* :1490 PEREN3   <- GPU_CRG_CLOCK_VALUE (saat ac); udelay(100) :1491 */
};

struct kk_gpu2_ops {
	int (*crg_yaz)(void *c, u32 off, u32 v);	/* YALNIZ kk_g2_crg_dizi'den, sirayla */
	int (*gpu_oku)(void *c, u32 off, u32 *v);	/* YALNIZ ofset 0x00 ve 0x20, kapidan sonra */
	int (*gpu_yaz)(void *c, u32 off, u32 v);	/* YALNIZ ofset 0x24 <- 0x100, kapidan sonra, power_on basina 1 kez */
};

struct kk_gpu2 {
	struct kk_gpu1 g;		/* IPC + durum okumalari (GPU-1b cekirdegi) */
	const struct kk_gpu2_ops *op2;
	int dur;			/* 1 = DUR verildi; power_on reddedilir */
	const char *dur_neden;
	int acik;			/* IPC enable ack alindi ve disable gonderilmedi */
	unsigned int sira;		/* power_on sayaci */
	int crg_n;			/* bu turdaki CRG yazma sayisi */
	int crg_ihlal;			/* dizi disi istek */
	int gpu_oku_n, gpu_ihlal;
	int gpu_yaz_n;			/* bu turdaki GPU yazma sayisi (beklenen 1) */
	int reset_tamam;
	struct kk_gpu1_dur post;
};

#define KK_G2_LOG(g, ...) ((g)->g.op->log((g)->g.c, __VA_ARGS__))

static inline void kk_g2_basla(struct kk_gpu2 *g)
{
	struct kk_gpu1 *b = &g->g;
	int i;

	b->kisayol = 0;
	b->gond[0] = b->gond[1] = 0;
	b->ipc_ack[0] = b->ipc_ack[1] = 0;
	for (i = 0; i < KK_G1_KAPASITE; i++)
		b->ack_e[i] = b->ack_d[i] = 0;
	b->kapi = 0;
	b->gpu_id = 0;
	b->gpu_id_gecerli = 0;
	b->s0.gecerli = b->s7b.gecerli = b->s7c.gecerli = b->s9b.gecerli = 0;
	g->post.gecerli = 0;
	g->crg_n = 0;
	g->gpu_yaz_n = 0;
	g->reset_tamam = 0;
}

static void kk_g2_dur(struct kk_gpu2 *g, int rc, const char *neden)
{
	g->dur = 1;
	g->dur_neden = neden;
	g->g.rc = rc;
	g->g.neden = neden;
	KK_G2_LOG(g, "kk: gpu2: DUR: %s (rc=%d); tekrar yok\n", neden, rc);
}

/* kapi + sira + deger denetimli CRG yazmasi */
static int kk_g2_crg_yaz(struct kk_gpu2 *g, u32 off, u32 v)
{
	if (!g->g.kapi || g->crg_n >= KK_G2_CRG_ADIM_N ||
	    kk_g2_crg_dizi[g->crg_n].off != off || kk_g2_crg_dizi[g->crg_n].val != v) {
		g->crg_ihlal++;
		return -EPERM;
	}
	g->crg_n++;
	return g->op2->crg_yaz(g->g.c, off, v);
}

/* G67: kapi + tek ofset (GPU_INT_CLEAR) + tek deger (RESET_COMPLETED) + power_on basina 1 kez */
static int kk_g2_gpu_yaz(struct kk_gpu2 *g, u32 off, u32 v)
{
	if (!g->g.kapi || off != KK_G2_GPU_INT_CLEAR || v != KK_G2_RESET_BITI || g->gpu_yaz_n >= 1) {
		g->gpu_ihlal++;
		return -EACCES;
	}
	g->gpu_yaz_n++;
	return g->op2->gpu_yaz(g->g.c, off, v);
}

static int kk_g2_gpu_oku(struct kk_gpu2 *g, u32 off, u32 *v)
{
	if (!g->g.kapi || (off != 0 && off != KK_G2_GPU_RAWSTAT)) {
		g->gpu_ihlal++;
		return -EACCES;
	}
	g->gpu_oku_n++;
	return g->op2->gpu_oku(g->g.c, off, v);
}

/* disable TAM BIR KEZ (yalniz enable SEND yazildiysa); donus: IPC sonucu ya da 0 (gonderilecek bir sey yok) */
static int kk_g2_ipc_kapat(struct kk_gpu2 *g)
{
	struct kk_gpu1 *b = &g->g;
	int r = 0, t;

	b->kapi = 0;
	if (b->gond[0] && !b->gond[1]) {
		r = kk_g1_ipc(b, 1, KK_G1_MSG_DISABLE, b->ack_d);
		KK_G2_LOG(g, "kk: gpu2: IPC disable gonderildi rc=%d\n", r);
	} else {
		KK_G2_LOG(g, "kk: gpu2: IPC disable atlandi (enable_gond=%d disable_gond=%d)\n", b->gond[0], b->gond[1]);
	}
	g->acik = 0;
	/* S9b: yalniz okuma, <= 200 ms */
	if (b->s0.gecerli) {
		for (t = 0; t < 40; t++) {
			if (!kk_g1_durum_oku(b, &b->s9b) && kk_g1_ayni(&b->s0, &b->s9b))
				break;
			b->op->ms(b->c, 5);
		}
		b->dondu = kk_g1_ayni(&b->s0, &b->s9b);
		kk_g1_durum_yaz(b, "S9b kapatma sonrasi", &b->s9b);
		KK_G2_LOG(g, "kk: gpu2: S9b: S0'a %s\n", b->dondu ? "dondu" : "DONMEDI");
	}
	return r;
}

/* power_off (genpd): disable bir kez. Hata olsa da 0 doner (geri adim yok); hata DUR yapar. */
static int kk_g2_kapat(struct kk_gpu2 *g)
{
	int r;

	if (!g->acik) {
		KK_G2_LOG(g, "kk: gpu2: OFF#%u: acik degil, islem yok\n", g->sira);
		return 0;
	}
	KK_G2_LOG(g, "kk: gpu2: OFF#%u basla\n", g->sira);
	r = kk_g2_ipc_kapat(g);
	if (r)
		kk_g2_dur(g, r, "IPC disable ack yok/hatali");
	KK_G2_LOG(g, "kk: gpu2: OFF#%u bitti rc=%d\n", g->sira, r);
	return 0;
}

/* power_on (genpd). 0 = guc acik; <0 = DUR (donanim kapatildi). */
static int kk_g2_ac(struct kk_gpu2 *g)
{
	struct kk_gpu1 *b = &g->g;
	int r, t;
	u32 v;

	if (g->dur) {
		KK_G2_LOG(g, "kk: gpu2: ON reddedildi: DUR sonrasi (%s); donanima dokunulmadi\n", g->dur_neden ? g->dur_neden : "");
		return -ESHUTDOWN;
	}
	g->sira++;
	kk_g2_basla(g);
	KK_G2_LOG(g, "kk: gpu2: ON#%u basla\n", g->sira);
	/* S0 */
	r = kk_g1_durum_oku(b, &b->s0);
	if (r) {
		kk_g2_dur(g, r, "S0 CRG okunamadi");
		return r;
	}
	kk_g1_durum_yaz(b, "S0 baslangic", &b->s0);
	if (kk_g1_guclu(&b->s0)) {
		kk_g2_dur(g, -EBUSY, "S0 zaten guclu (beklenmedik); IPC/CRG yazmasi yok");
		return -EBUSY;
	}
	/* S6 + S7: IPC enable (tekrar yok) */
	r = kk_g1_ipc(b, 0, KK_G1_MSG_ENABLE, b->ack_e);
	if (r == -EBUSY) {
		kk_g2_dur(g, r, "IPC gonderilemedi");
		return r;
	}
	if (r) {
		kk_g2_dur(g, r, r == -ETIMEDOUT ? "ack yok" : "ack hatali");
		goto kapat;
	}
	/* S7b: <= 50 ms */
	for (t = 0; t < 50; t++) {
		if (!kk_g1_durum_oku(b, &b->s7b) && kk_g1_guclu(&b->s7b))
			break;
		b->op->ms(b->c, 1);
	}
	kk_g1_durum_yaz(b, "S7b ack sonrasi", &b->s7b);
	if (!kk_g1_guclu(&b->s7b)) {
		r = -EIO;
		kk_g2_dur(g, r, "S7b beklenmedik (saat/izolasyon/reset guclu degil)");
		goto kapat;
	}
	/* S7c kapi + GPU_ID (4.9 platform_on: GPU_ID IPC'den hemen sonra) */
	if (!kk_g1_kapi_ac(b)) {
		kk_g1_durum_yaz(b, "S7c son durum", &b->s7c);
		r = -EIO;
		kk_g2_dur(g, r, "S7c kapi kapali (ack/saat/reset/izolasyon)");
		goto kapat;
	}
	kk_g1_durum_yaz(b, "S7c son durum", &b->s7c);
	r = kk_g1_gpu_id(b);
	if (r) {
		kk_g2_dur(g, r, "GPU_ID okunamadi");
		goto kapat;
	}
	KK_G2_LOG(g, "kk: gpu2: S8 GPU_ID=0x%08x urun=0x%04x (beklenen 0x%04x)\n", b->gpu_id, b->gpu_id >> 16, KK_G1_GPU_ID_URUN);
	if ((b->gpu_id >> 16) != KK_G1_GPU_ID_URUN) {
		r = -ENODEV;
		kk_g2_dur(g, r, "GPU_ID beklenmedik urun");
		goto kapat;
	}
	/* S9: reset'ten ONCE RAWSTAT (yalniz gunluk: bit8 onceden kilitliyse S11 tek basina kanit degildir) */
	v = 0;
	if (!kk_g2_gpu_oku(g, KK_G2_GPU_RAWSTAT, &v))
		KK_G2_LOG(g, "kk: gpu2: S9 RAWSTAT reset oncesi=0x%08x (bit8=%u)\n", v, !!(v & KK_G2_RESET_BITI));
	/* S9c (G67): GPU_INT_CLEAR <- RESET_COMPLETED, reset'ten ONCE (upstream soft_reset ile ayni; boylece S11 yalniz reset'in yeni kurdugu biti gorur) */
	r = kk_g2_gpu_yaz(g, KK_G2_GPU_INT_CLEAR, KK_G2_RESET_BITI);
	if (r) {
		kk_g2_dur(g, r, "GPU_INT_CLEAR yazmasi reddedildi");
		goto kapat;
	}
	KK_G2_LOG(g, "kk: gpu2: S9c GPU+0x%02x <- 0x%08x (RESET_COMPLETED temizlendi, reset oncesi)\n", KK_G2_GPU_INT_CLEAR, KK_G2_RESET_BITI);
	/* S10: reset_toplevel CRG dizisi (4.9 sira/deger; her yazma kapi + sira denetimli) */
	for (t = 0; t < KK_G2_CRG_ADIM_N; t++) {
		r = kk_g2_crg_yaz(g, kk_g2_crg_dizi[t].off, kk_g2_crg_dizi[t].val);
		if (r) {
			kk_g2_dur(g, r, "CRG yazmasi reddedildi (dizi disi)");
			goto kapat;
		}
		KK_G2_LOG(g, "kk: gpu2: S10 CRG+0x%03x <- 0x%08x\n", kk_g2_crg_dizi[t].off, kk_g2_crg_dizi[t].val);
		if (kk_g2_crg_dizi[t].sonra_us)
			b->op->us(b->c, kk_g2_crg_dizi[t].sonra_us);
	}
	/* S11: RESET_COMPLETED (4.9 do_reset: reset'ten SONRA beklenir; bit RAWSTAT'ta kilitli kalir), <= 500 ms, tekrar yok */
	for (t = 0; t < KK_G2_RESET_MS; t++) {
		v = 0;
		r = kk_g2_gpu_oku(g, KK_G2_GPU_RAWSTAT, &v);
		if (r) {
			kk_g2_dur(g, r, "GPU RAWSTAT okunamadi");
			goto kapat;
		}
		if (v & KK_G2_RESET_BITI)
			break;
		b->op->ms(b->c, 1);
	}
	if (!(v & KK_G2_RESET_BITI)) {
		r = -ETIMEDOUT;
		kk_g2_dur(g, r, "RESET_COMPLETED yok (500 ms)");
		goto kapat;
	}
	g->reset_tamam = 1;
	KK_G2_LOG(g, "kk: gpu2: S11 RESET_COMPLETED goruldu (RAWSTAT=0x%08x, %d ms)\n", v, t);
	/* S12: son durum (taze okuma; kapi): saat b3-5=1, reset b2-4=0, iso b5=0 */
	r = kk_g1_durum_oku(b, &g->post);
	kk_g1_durum_yaz(b, "S12 reset sonrasi", &g->post);
	if (r || !kk_g1_guclu(&g->post)) {
		r = -EIO;
		kk_g2_dur(g, r, "S12 reset sonrasi durum guclu degil");
		goto kapat;
	}
	b->kapi = 0;
	g->acik = 1;
	KK_G2_LOG(g, "kk: gpu2: ON#%u tamam crg_n=%d gpu_oku_n=%d crg_ihlal=%d gpu_ihlal=%d gpu_yaz_n=%d\n", g->sira, g->crg_n, g->gpu_oku_n, g->crg_ihlal, g->gpu_ihlal, g->gpu_yaz_n);
	return 0;
kapat:
	kk_g2_ipc_kapat(g);
	return r;
}

#endif /* KK_GPU2_CEKIRDEK_H */
