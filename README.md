# linux-kirin710

Linux 6.12.117 with out-of-tree bring-up changes for the HiSilicon Kirin 710 SoC as found in the Huawei P30 Lite (MAR-LX1A, codename Marie), used as a headless board. This is a research tree, not a mainline-ready series.

Base: `v6.12.117` (stable). The first commit is an unmodified import of the signed release tarball (sha256 and signature check are in its commit message); the topic commits on top are the whole delta (`git log --oneline 059d524..`). Companion tooling, recovery procedures and the safety design live in the [kara-kutu](https://github.com/if-kurt/kara-kutu) repository.

Türkçe özet: Huawei P30 Lite (Kirin 710) kartını başsız (ekransız) çalıştırmak için resmî Linux 6.12.117 üstüne eklenen sürücüler ve cihaz ağacı. Araştırma ağacıdır; ana hatta gönderime hazır değildir. Çalışan ve çalışmayan parçalar aşağıdaki tabloda.

## Status / Durum

| Area | State |
|---|---|
| Device tree (`kirin710-huawei-marie*.dts`) | boots; base plus P1 (power saving), M1 (Wi-Fi) and combined variants |
| eMMC (DesignWare MSHC, HS200) | read works; the root filesystem is mounted read-write on the userdata partition; the block-layer write gate covers that whole partition, a kernel runaway-write guard closes it for the rest of the boot, and writes anywhere else stay blocked |
| USB2 (DWC3 wrapper) | works as a gadget (USB NCM networking); since daily image 21 the configfs mass storage function is built in, so user space can add a read-only removable disk image next to NCM or alone (boot disk for another PC; the boot always starts with NCM only) |
| Charging / battery | hi6523 charge-enable policy with a register allow-list, chip watchdog feed, low-battery protection. Since daily image 20 the kernel defines two charge modes and user space only selects one (sysfs `sarj/kip`: `sunucu` keeps the battery at a resting voltage of 3844-3929 mV for long life on mains, `mobil` charges to 4225-4284 mV, roughly 90-95 %); a band can only be narrowed inside the selected mode, never widened, and the charge voltage limit, charge and input current limits, temperature cut-off and watchdog stay unchanged (no new register writes). The coulomb counters are read in the vendor 4.9 order (read only) and give `yuzde` (percent) and `kalan_mah` (remaining charge), anchored to the resting open-circuit voltage |
| Sensors / thermal fuse | battery and SoC temperature log; fuse stops charging and reboots to the bootloader |
| Watchdog (SP805) | `irq-is-reset` mode, write allow-list |
| Reboot mode | reboot reason through the PMIC syscon (reboot-mode) |
| cpufreq | ported 4.9 hardware-vote mechanism |
| cpuidle | PSCI CPU_SUSPEND via hvc; deepest state off by default and enabled from user space with a watchdog |
| Wi-Fi (Hi1102, SDIO) | ROM loader, firmware download, station mode; associates (open / WPA2-PSK) on 2.4 GHz and 5 GHz (DFS channels included, switch `kk_m3c_5g`); the BSS changes only through leave + join (a connect while connected gets -EALREADY, stale data frames to the released AP are dropped for 3 s); SDIO bus mode switch `mmc_core.kk_sdio_kip` (0: 22.53 MHz default speed, 1: high speed 40.55 MHz, 2: UHS at 1.8 V with CMD11 and CMD19 tuning, SDR50 90.1 MHz or SDR104 180.2 MHz from PPLL0, as on the vendor 4.9 kernel), card interrupt through the Hi1102 wake pin (always-on PL061 bank, pin 3, rising edge; polling mode 2 waits for it with a 100 ms fallback poll and a storm guard; switches `kk_m3b_kesme`, `kk_m3b_yoklama_kip` 0/1/2) or adaptive polling (mode 1; P2 `kk_m3b_p2` keeps polling while TX waits for flow control or credit); TX queue selection as on 4.9 (`ndo_select_queue`, switch `kk_m3b_kuyruk`: without it some flows landed on the credit-controlled high-priority queue and sent at about 300 KB/s); host-initiated TX BlockAck (A-MPDU) as on 4.9 (switch `kk_m3c_tx_ba`; without it every frame went out as a single MPDU) and the per-VAP BlockAck session counters reset when the AP peer is deleted (they leaked one per reconnect until the AP's ADDBA requests were declined); since daily image 21 the rx BA LUT bits that leaked on the same path are cleared as well when the only data VAP is a station and its AP peer is deleted (after about 32 reconnects every ADDBA was declined with 'ba lut index table full'; host bitmap only, no firmware message); station statistics for `iw link` / `iw station dump` (signal, TX bitrate with MCS, NSS and width) through the 4.9 read-only query (cfg 483; at most one query per second, cached in between, 500 ms wait, switch `kk_m3c_sta_sorgu`); about 9-11 MB/s receive, 7-9.5 MB/s send and a 7 ms ping median over SSH on 5 GHz, on par with the vendor 4.9 kernel; IPv4 internet works behind an L3 filter that rejects everything else; since daily image 18 received management frames are dropped and counted (`m3c_durum` `mgmt_dusen`) while the wiphy registers no management frame types, instead of a NULL dereference in cfg80211. Part of daily image 13 (SDR50, interrupt mode) |
| zram | works (swap on RAM only) |
| GPU (Mali-G51, Panfrost) | in the `birlesik-sdio25-gpu2c` variant: own power-domain driver (`kk-gpu2-pd`) with clock/reset read-back; Panfrost probes on demand, and runtime PM (1 s autosuspend) powers the GPU off when idle; ACE-Lite I/O coherency (`dma-coherent`); on an MMU fault or job timeout a stop mode masks the interrupts and powers the GPU off through runtime PM. Verified with Mesa 22.3 (Debian 12): OpenGL ES 3.1 offscreen drawing (read back with glReadPixels) and a compute shader over 1M elements (bit-exact). Part of daily image 7, powered off when idle |
| Display (DSS v320, DW MIPI DSI, BOE NT36682A, LM36274) | `kirin710-drm` (`drivers/gpu/drm/hisilicon/kirin710`): at boot it takes over the pipeline the bootloader left running (no mode set; only the D2 scanout address moves to its own buffer in a 96 MB reusable CMA pool below 4 GB; scanout addresses outside the pool are refused) and registers DRM/fbdev, replacing simplefb. The DRM device is named `kirin` so Mesa's kmsro driver pairs it with Panfrost: GPU → display works (kmscube at 59 fps on Mesa 22.3). vblank comes from the LDI vsync interrupt (mask/clear only on the VSYNC and ITF0 bits; mask read-back is compared on the implemented bits, LDI 15 and GLB 31; a storm guard falls back to a timer), and a page-flip event is sent only after the hardware has taken the new scanout address (otherwise deferred, forced after 8 vblanks). Dumb buffers use a 64-byte pitch; sysfs `kare_al` / `kare` capture the scanned-out frame for remote checks; the wake-up brightness is applied on DPMS on. A full set-up and DPMS off/on run only on request (sysfs `kur`, `dpms`): the vendor 4.9 order (panel GPIOs, DSI host via the mainline DW MIPI DSI bridge with the vendor PHY test-code sequence as `phy_ops`, PLL lock check before the panel commands, vendor-only DCS commands, LDI start). The backlight class (`kirin710-bl`, vendor 0..7020 scale) caps the LM36274 code at about 21 mA per string. Every hardware write goes through one allow-listed function; an in-memory register file allows dry runs (the dry-run trace matched the device trace write for write). Rails (PMIC) are not touched. Part of daily image 14: the idle watchdog turns the display off with DPMS about two minutes after boot (about 0.45 W less than switching off the backlight alone); vblank, GPU → display and the CMA pool since daily image 15 (no vblank interrupts while the display is off). Since daily image 18 the i2c3 gate (LM36274) is opened at probe with the same three read-back-checked writes as before, so the driver binds on every boot, cold boots included. Since daily image 19 sysfs `panel_kip` reads the panel power mode (DCS 0x0A) while the panel is on (0x9c when awake) |
| Touch (Novatek NT36672A over SPI1) | `kk-nvt-k3a` (`drivers/misc/kk-nvt-k3a.c`): multi-touch input device `kk-nvt-dokun` (protocol B, 10 slots, 1080 x 2310), started and stopped with the display (sysfs `baslat` / `durdur`; the idle watchdog stops it before DPMS off and starts it after DPMS on). A finger is lifted when the chip has not reported it for 40 ms. The interrupt line is pin 2 of the always-on PL061 bank; with no finger down the thread sleeps until an interrupt (1 s safety poll). A cumulative `dokunma` counter lets the idle watchdog restart the awake time at the last touch. Test interfaces are left out of the daily build (`CONFIG_KK_NVT_TESHIS`). Since daily image 21 the touch thread and the Wi-Fi poll thread sleep in TASK_IDLE, so an idle device shows a load average near 0 instead of 2.0 (same timeouts and wake conditions). Part of daily image 18 |
| Keys (volume: PL061 gpio18/gpio28, power: PMIC IRQ0) | `kk-tus-k3` (`drivers/misc/kk-tus-k3.c`): volume up/down and power as input events (evdev `kk-tus`), started at boot; the gpio28 bank is used only after its clock bit and PrimeCell id read correctly; the pad configuration is checked against the vendor 4.9 value. Key policy in the initramfs: logind ignores the power/reboot/suspend keys and the device gets no power-switch tag (no power-off on mainline); a read-only logger (`tools/tus` in kara-kutu) records events. The side keys first gave no signal on either kernel; the cause was mechanical (the main board was not screwed down, so the key flex spring contacts did not press on the frame pads). With the board screwed down all three keys deliver interrupts and events. Part of daily image 16 |
| Audio, modem, camera, Bluetooth | not working (not ported) |
| poweroff / halt | not available: the SoC hangs after "Power down" and the watchdog resets it; use reboot |
| Panic | `panic=10`: reboots 10 s after a panic |

## Safety model

The kernel is deliberately restrictive on this hardware because a wrong write can brick the device:

- eMMC command filter with a CMD6 allow-list; block-layer write gate (`KK_EMMC_YAZMA`) closed by default.
- PMIC, charger, Type-C and LPM3 are read-only except for per-register allow-lists, each with read-back.
- Thermal fuse: battery > 45 C or SoC > 70 C (two consecutive samples) clears charge enable and reboots to the bootloader.
- No `poweroff`/`halt` path: use reboot.

## Test-only code

`drivers/misc/kk-*-sahte.c` provide fake backends (charger/battery model, i2c3 + LM36274, Hi1102 ROM model, SDIO register model) so that policy and loader logic can be exercised in QEMU. They sit behind `KK_*_SAHTE` Kconfig symbols that must stay disabled in device images. Their commit subjects start with `kk-test:`; safety-related ones start with `kk-safety:`.

## Third-party code / Kaynak notu

`drivers/misc/kk-hi1102-port/` contains the Hi1102 Wi-Fi/BT host-side driver layers. They were carried over from Huawei's open-source kernel release for this device; the base of our 4.9 fork is `jglasovic/android_kernel_huawei_kirin710` at `3ca6a91`. The code is used under the GPL-2.0 terms of that release, and the original copyright lines are kept unchanged. It was adapted for 6.12 and restricted to station mode (`kk_inc`, `kk_stub` and `kk_*.c` are ours). The Hi1102 firmware images and the vendor config INI are **not** included. You take them from your own device with `tools/fetch-hi1102-files.sh` of the [kara-kutu](https://github.com/if-kurt/kara-kutu) repository (read-only access), and the build reads them from paths you provide: `CONFIG_KK_HI1102_FW_DIR` for the firmware and `CONFIG_KK_HI1102_INI` for the INI (the build fails if the INI path is empty).

Hi1102 Wi-Fi sürücü dosyaları Huawei'nin açık kaynak çekirdek yayınından taşınmıştır (4.9 çatalımızın tabanı `jglasovic/android_kernel_huawei_kirin710` @ `3ca6a91`), GPL-2.0 kapsamındadır; özgün telif satırları korunmuştur. Wi-Fi firmware'i ve yapılandırma INI dosyası depoda yoktur; kendi cihazınızdan `tools/fetch-hi1102-files.sh` ile alıp derlemede `CONFIG_KK_HI1102_FW_DIR` ve `CONFIG_KK_HI1102_INI` ile verirsiniz.

## Building / Derleme

```
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- tinyconfig
# merge the config fragments from the kara-kutu repository, then:
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- olddefconfig
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- Image dtbs -j$(nproc)
```

The config fragments, the DTB variants and the boot image build script (embedded initramfs; the bootloader of this device does not load a separate ramdisk on normal boot) are in the `kara-kutu` repository. Do not flash anything before reading its recovery guide.

## License

GPL-2.0-only, same as the Linux kernel. See `COPYING`. The upstream `README` is unchanged.
