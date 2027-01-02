# ASUS Vivobook S 15 port and Linux-only workflow

[简体中文](../zh-CN/asus-vivobook-s15.md) · [繁體中文](../zh-TW/asus-vivobook-s15.md) · **English**

Status date: 2027-01-02. Target: **ASUS Vivobook S 15 S5507QAD / X1E-78-100 / 32 GB / 2880×1620 OLED / no touchscreen / active cooling**.

The core optimization of this fork is that **neither system-disk construction nor userland builds require an extra Apple Silicon Mac**. “Measured” below means verified on ASUS or its Linux host; “built/simulated” means compiled or host-tested but not yet confirmed on ASUS hardware.

> **Current baseline, 2027-01-02**: internal NVMe now runs a complete macOS 27.3.1 `26C91`. The current Linux layout is p12 ESP, p14/p15 Windows, **p16 primary workspace (186.3 GiB), p17 version-upgrade verification (48.4 GiB), p18 iSC, p19 Ubuntu**, and p20/p21 recovery partitions. p16 has an independent APFS container/volume UUID family and does not collide with p17. The menu is Windows (default), Ubuntu, p16 primary, p17 verification, Exit, Restart; the CPU-rendered entry has been removed. Historical p19/p20 references below retain the old 27.2 numbering and must not be read as the current layout.
>
> The user-prioritized SoC work is in one combined KC (`109 fileset members / 14 native kexts`; latest post-shutdown-fix SHA-256 `f955791a...`): `awdl=1` is enabled, foreground `x1e-npud` reached NPU online/HMX on p16, and `X1EUsb4` enables ASUS board mask `0x3` (SoC ports 0/1) by default. Read-only EC telemetry reports both fan tachometers, USB-C DP passed at `3840×2160@60`, and USB4 enumerated two Thunderbolt/USB4 buses. p16 completed a primary `x1e-verify-all`. GUI shutdown now follows the IOPM System Shutdown intent into `PSCI SYSTEM_OFF` with a 12-second fallback, pending the next hardware shutdown test.

## Dual-partition work model (fixed policy)

| Role | Partition | Fixed rule |
| --- | --- | --- |
| Primary workspace | p16, 186.3 GiB, 26C91 | All routine changes, userland builds, offline writes and regressions target p16; a later 27.3.x release may update it in place |
| Upgrade verification | p17, 48.4 GiB, 26C91 | Preserve the verified baseline; automated deployment treats it as read-only, and only an explicit upgrade-verification run may replace it after a full-container backup |
| Boot isolation | ESP `EFI/UniXNU` | p16 and p17 have distinct APFS container/System/Data/volume-group UUIDs. They share one KC/trustcache/GPU addon; the primary `.adt` and archived `.adt.2` (`adt=2`) select the respective UUID family |

Every change is validated on p16 first. p17 confirms that the baseline still boots and serves as a comparison if p16 regresses. Normal KC builds default to p16's protected environment; p17's protected environment is used only for the verification entry or an intentional upgrade. This model does not change Windows/Ubuntu, GPT or `BootOrder`.

## 1. Current status

<p align="center">
  <img src="../../.images/info.png" alt="About This Mac and System Information on an ASUS Vivobook S 15 running macOS 27" width="100%">
</p>

<p align="center">
  <sub>ASUS Vivobook S 15 running macOS 27: the product name and Qualcomm CPU are visible; the compatibility Name field remains MacBook Pro for now.</sub>
</p>

| Item | Evidence | Result |
| --- | :---: | --- |
| GPU Native reaches desktop | ASUS measured | Menu entry 3 (p16 primary workspace) reaches the desktop with Native Metal acceleration |
| 32 GB memory | ASUS measured | System Information reports 32 GB |
| 2880×1620 OLED and display modes | ASUS measured | Physical 2880×1620@120 panel; three modes remain: default 1440×810 exact 2× HiDPI (2880×1620 backing), 1600×900 (3200×1800 backing), and native 2880×1620 1× (no scaling; may require System Settings > Displays > Advanced… > "Show all resolutions"); 1920×1080, 2048×1152, 2304×1296, and 1366×768/1280×720/2560×1440/2732×1536 are not exposed; LaunchAgent default is `--ensure 1440 810` |
| Visible device/CPU branding | ASUS measured | The About This Mac title and System Information Chip field show ASUS Vivobook S 15 / Qualcomm Snapdragon X Elite X1E-78-100; the compatibility model is the notch-free MacBookPro17,1 |
| Internal NVMe p16/p17/p18 boot | ASUS measured | p16 is the 186.3 GiB 26C91 primary workspace, p17 preserves the 48.4 GiB upgrade-verification container and p18 is iSC/log ring; p16/p17 UUIDs are independent |
| Keyboard and pointer | ASUS measured | GENI I²C streaming fix makes basic keyboard and pointer input usable; touchpad gestures were manually verified normal; Fn brightness/volume keys and keyboard backlight were manually verified normal |
| TimeSync / clocksyncd | ASUS measured | WindowServer/TimeSync initializes normally; once networking is up, date, timezone and menu-bar time are correct. Cold-boot time reads the PMK8350 `RTC_RW` counter plus the UEFI `RTCInfo` offset (read-only; fixed 2026-12-02 UTC floor fallback) |
| Battery health | ASUS measured | `system_profiler SPPowerDataType` reports `Condition: Normal`, `Maximum Capacity: 84%` and Cycle Count 54; `powerd` writes `02:battery-health` to the volatile CHRP NVRAM proxy without write errors. Cross-boot persistence still needs an `IONVRAMController` |
| Wi-Fi | ASUS measured | Scans and associates with a 5 GHz network; an occasional first-boot `en0`/radio race requires a restart. The LQM publish path now reports `LinkQuality : 100` |
| Audio | ASUS measured | The one-WSA-bus, 2× WSA884x, GPIO12 reset and stereo path works; CoreAudio exposes default input/output devices (2 channels, 48 kHz), speakers are audible; WCD9385 MIC BIAS3 is driven for the internal DMIC pair and the boot self-test returned non-zero samples (`pk=577`, `nz=58367`) |
| Camera | ASUS measured | The OV02C10 → CSIPHY4 → CSID0 → IFE0 path captures frames on hardware; sensor HFLIP/VFLIP correct the 180° orientation and local preview is upright; the X1E Camera CMIO extension is approved (`[activated enabled]`), `system_profiler SPCameraDataType` lists `X1E FaceTime HD Camera` (OV02C10), Photo Booth / AVFoundation preview was manually verified normal on 2026-12-21, and direct `x1e-camsnap` captured ~60 frames in 4 s (~15 fps, AE OK); FaceTime itself remains unverified |
| Photos / Wallpaper settings | ASUS measured | The Photos Color XR GPU bundle was rebuilt from the merged NativeMetal/Mesa source with the regenerated Photos XR patch (cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`) and installed to p19 `/Library/GPUBundles/NativeAdrenoMetalV2.bundle`; the trustcache was updated preserving old modules and adding only the new CDHash; WindowServer loaded the new bundle on `26B8125` with zero GPU resets, while logged-in gallery thumbnail visual validation is still pending |
| USB-C×2 / USB-A×2 / TF | Partly measured | USB-C DP passed at `3840×2160@60`; USB-A peripheral regression remains; TF reaches an unnamed `UsbEnumerationState=1` node but not Genesys `1507:1889` |
| ASUS fan/EC | Hardware read verified, stability fix built | Linux reads EC `0x76`; macOS logs repeatedly report fan 1 ≈2580–2640 RPM and fan 2 ≈2280–2340 RPM. About half of polls receive transient NACKs, so the latest KC merges results with a two-miss grace period and invalidates on the third miss. Reboot regression of `debug.x1e_ec_fans` and keyboard/touchpad remains |
| Privacy, Location and Screen Recording settings | ASUS measured | After removing the erroneous `/usr/libexec/dasd` deny-entry, Privacy & Security opens directly and its permission panes can be managed. On 2026-12-23 locationd logs showed Location Services was disabled system-wide; `LocationServicesEnabled=true` was written to `/var/db/locationd/Library/Preferences/ByHost/com.apple.locationd.<locationd-UUID>.plist` (backup `/tmp/locationd-backup-093123`) and locationd restarted, after which Weather moved from `denied` to `notDetermined` and prompts for Location permission. On 2026-12-23 10:29 the Apple80211 event 15 scan-cache fix was deployed and verified: locationd logged `scanCache resultCount 25` and `@ClxWifi Fix ... acc 40.00` (previously `usableAps=0`/`nofix`); Weather app-level permission still needs a console login |
| WorkBuddy, Weather and other apps | Partly addressed | Photos launches and stays running; Weather's VFX depth-mip crash is fixed by the TILE6_3 depth/stencil mip GPU bundle and Weather now launches and stays running (probe passes all 5 mip levels); Weather location: Location Services was enabled system-wide and Weather now shows the notDetermined Location prompt; the Apple80211 event 15 scan-cache fix was built, deployed and verified (locationd logged `scanCache resultCount 25`, `usableAps 11`, `@ClxWifi Fix ... acc 40.00`); Weather app-level permission still needs a console login; WorkBuddy is not installed on this ASUS image |
| Apple Account / App Store sign-in | ASUS measured | Interactive Apple Account sign-in succeeded on 2026-12-22 (`LinkQuality : 100`, APNs push in `apsd`, account saved by `akd`/`accountsd`), and Find My Mac was enabled locally (`findmydeviced` saved the FMM account/token, `CP_IsActivationLockAllowed = 1`). `k27-deny-exec` keeps the signed local bridge `/usr/local/libexec/x1e-absentd` for MobileActivation status and clean local `com.apple.MobileActivation.ErrorDomain` errors; this is not a SEP bypass, App Store sign-in was also verified (possible display/UI anomalies remain under investigation), and SEP/OIC-backed BAA/activation-lock attestation remains limited |
| Bluetooth | ASUS measured | With `x1e-bluetool` installed as the `com.apple.BlueTool` replacement and stock `BlueTool` disabled, the controller reports `State: On` with a valid address; `bluetoothd` holds `/dev/cu.BLTH` and BLE/Classic discovery finds nearby devices. Kernel firmware loading and `/dev/cu.BLTH` were already working before the userspace fix; Broadcom multi-adv VSCs `0xFD4A`/`0xFD4B`/`0xFD4D` are translated to standard LE advertising HCI and `bluetoothd` advertising succeeds |
| Sleep/wake | ASUS measured | s2idle verified 2026-12-22: lid close enters s2idle and lid open or a 30 s timer wakes to the desktop; `machdep.x1e_sleep` reached `count=35 aborts=0 last_reason=lid(3)` (measured `last_ms=6302`, timer wake `30010 ms`). Default args enable `x1e-sleep=1` with `idle-psci=0`; external device wake is not yet covered |
| Boot speed / failure recovery | ASUS measured | `cs-native4k-skip=1` and the software/SBSA watchdogs remain enabled. Current p16 arguments are 986/1000 bytes with the maximum dynamic RTC suffix; p17 verification is 992/1000 bytes |
| External display | USB-C measured; HDMI pending | USB-C DP passed at `3840×2160@60`; HDMI has not completed an attached-display test |

> [!NOTE]
> `radio request failed: -19` is the startup race when the system requests radio-on before `en0` has registered. The driver later prints `radio on applied` and reaches stage 4; it is not evidence of failed Wi‑Fi hardware.

The key 2026-12-19 boot fix: `timesync_local=0` allowed `IOTimeSyncClockManager` to register, but the `MacBookPro17,1` target type `J293` is mapped by Apple's `IOgPTPPlugin` to the absent `PMU tdev7` HID temperature sensor, which made `IOTimeSyncgPTPManager::start` abort. Clearing that platform-specific `TemperatureSensor` map during KC assembly makes gPTP/clocksyncd register and reaches the desktop; once networking is up, macOS corrects the date, timezone and menu-bar time.

The 2026-12-21 RTC, battery-health and console fixes: `ArmDTPlatform::getGMTTimeOfDay()` now reads the PMK8350 `RTC_RW` counter read-only with the `x1e-rtc-offset=` UEFI `RTCInfo` offset (p20 measured: APID 51, count + 1785720245 = correct UTC; missing/invalid values fall back to the fixed 2026-12-02 UTC floor). Battery health now uses `ArmDTPlatform::excludeList() = "('options')"` so `IODeviceTree:/options` resolves to the canonical `IODTNVRAM` instead of a shadowing `IOPlatformDevice`, and `AppleSmartBatteryPack` publishes complete `BatteryData` (`FullyCharged`, `Temperature`/`VirtualTemperature`, `StateOfCharge`, `FullChargeCapacity`, `AppleRawCurrentCapacity`, `InstantAmperage`, `AvgTimeToEmpty`) with `BankCount=0` and synchronous registration. Measured on ASUS (KC SHA-256 `9c8cab161f1f13d0a919bb7679e23f4ce284abd9c1866d9cad191df0c4fd1e26`): `system_profiler SPPowerDataType` reports `Condition: Normal` and `Maximum Capacity: 84%` (Cycle Count 54), and `powerd` writes `battery-health` into the volatile CHRP NVRAM proxy without write errors; cross-boot persistence still needs an `IONVRAMController`. For verbose boot stability, XNU patch `0049-x1e-vc-no-paint.patch` with `vc-no-paint=1` keeps the p20 log ring while skipping framebuffer glyph painting, and debug `IOLog` calls were removed from the XHCI register hooks that run with interrupts disabled.

The 2026-12-21 warm-reboot fix: when Ubuntu warmed-rebooted into macOS through one-shot `BootNext`, the DWC_usb3 `usb-host-tf` controller occasionally stalled inside `AppleUSBXHCI::start`. `X1EUsbXhci` now performs halt + HCRST for handoff (checking HCRST and USBSTS.CNR clear), pulses `GCTL` core soft reset on the DWC_usb3 core with `GSNPSID` `0x5533`, and fixes the polled interrupt path clearing `IMAN.IP` during AppleUSBXHCI's unregister/register window. If `start` stalls, a watchdog dumps the controller register state into the p20 log ring. This build (KC SHA-256 `3a4ad67f83aab487486369938eb53ee6869be8b2ab6725dd4fe28be2f22cf20b`) was verified on ASUS: Ubuntu warm reboot reached the macOS desktop and accepted SSH.

2026-12-23 upstream USB4 stage-2 sync and ASUS adaptation: merged upstream `f8f8f0b` (downstream USB4 router discovery, tunneled NVMe block device, ThunderboltIP E2E/2032-byte fragments, EDID-driven DP training and handoff, USB-storage hold), `a8c95a6` (Wi-Fi recovery protection) and `fb2a5dc` docs. ASUS DT shows the two USB-C ports map to X1E80100 USB4 Port 0/1 (PS8830 retimers `0xB8C000`/`0xB9C000`, QMP `0xFD5000`/`0xFDA000`, DP0/DP1); Port 2 (`usb@a000000`, router `0x15500000`) is disabled. ASUS `QcUsb4Filter8380.sys` passes the upstream firmware extractor (40816 bytes, SHA-256 `cd4f5929...`). Adaptation adds `X1EUsb4Board.h` (`kBoardPortMask=0x3`, board device name), restricts mask validation to the board, allows the ASUS legacy 27.2 opt-in build, and adds a `macos-usb4` menu entry with `x1e-usb4=3` (955/1000 bytes; default remains `macos`). `X1E_USB4=1` builds with 108 fileset members / 13 native kexts (`verify_fileset_layout PASS`); host tests pass under both default and ASUS macros. Deployed KC SHA-256 `d37d86bccd19e0e81b762071b1e0997daa992bd2ed91f507829df645513293f5`, ADT `f70b0113c12cc1ce7acaad94518de05af2750054ff2b2faa477a4a5a35b1749f`, addon `3a0b69d50ae15d6df7e642a446c9d801f34e6b7e89390186bc636ae271a6942b`; backup `build/esp-backup/full-ESP-20261223-105841`, `gpt-20261223-105841.bin`, `UniXNU-20261223-105841`. Default boot verified: `com.x1e.driver.Usb4` loaded, `X1EUsb4RawMask=0`/`AllowedMask=0`, `debug.x1e_usb4_status boot_mask=0x0`, GPU resets 0, display/SSH/Wi-Fi normal. Active `macos-usb4` and real USB4 NVMe/DP/Thunderbolt hardware still need device validation. NPU: upstream NPU commits were already in `c0d3d98` with no newer NPU commits; ASUS CDSP hardware/firmware matches (`qccdsp8380.mbn`/`cdsp_dtbs.elf` plus Windows `CDSP/` dsp files), and firmware paths are adapted to the board dir, but the runtime remains gated to 27.3/26C60 and is not enabled on 27.2.

The 2026-12-21 upstream sync merged `sqlsec/Snapdragon-Hackintosh` at `c0d3d98` (35 newer commits) into local `dev`; the resulting kernel was built as KC SHA-256 `a266af62e630f558046d726c4768f0f3dff123a12ed693c97d45c829885ae1b0` and boot-verified on ASUS. The sync brings the optional 3-port USB4/Thunderbolt 4 driver (`X1E_USB4=1`, boot arg `x1e-usb4=7`), the rounded-corners tool, and upstream Metal AIR compiler pool/pack cache/A740 blit changes. USB4 has not been hardware-validated on ASUS. The upstream userspace Metal frontend features were later rebuilt into the ASUS Linux GPU bundle from the merged NativeMetal/Mesa sources and loaded by WindowServer on ASUS (see the 2026-12-23 Metal bundle note below).

2026-12-22 s2idle sleep/wake: `0050-x1e-root-powerchangedone-override.patch` forces `fPCDFunctionOverride=true` on `IOPMrootDomain` because the `OSMemberFunctionCast` virtual override probe can fold to equal under clang arm64e/ptrauth; without it `powerChangeDone()` and `sleepKernel()` were never called. `0051-x1e-s2idle-wake-and-parking-fixes.patch` fixes the 12-CPU rollover loop (`cpu_datap()` assert), adds park-thread migration retry plus raw SPI IPI/SEV, masks/clears all GIC SPIs during the poll loop and restores them on wake, and flushes the p20 klog ring at suspend entry and wake. The default boot args add `idle-psci=0` (secondary CPUs idle in WFI and stay IPI-wakeable) and `x1e-sleep=1` (999/1000 bytes; the CPU-safe fallback entry remains sleep-disabled). ASUS measured 2026-12-22: `machdep.x1e_sleep` reached `count=35 aborts=0 last_reason=lid(3) last_ms=6302 total_ms=978373 last_irq=1023`; `pmset` and the kernel log showed repeated 30 s timer wake (`30010 ms`) and lid wake (`6302 ms`), and `en0` stayed online after wake. The final clean build (KC SHA-256 `702c94489434fbfed03faa8a07bf07847fac0691cee904475d2a741a3cfa8e6f`) booted with `x1e-sleep=1` enabled by default and completed a 9.403 s s2idle cycle (`count=1 aborts=0 last_reason=keyboard(4)`). Wake sources are currently the polled lid switch, power key, internal keyboard/touchpad and optional timer (`debug.x1e_sleep_max`); SPIs are masked during s2idle, so external USB/DP wake and external-display regression remain pending. macOS's immediate screen lock is the local Lock Screen setting; the Wi-Fi menu/`networksetup` can report no associated SSID while `en0` has a working address (Apple80211 association reporting limitation).

2026-12-22 boot speed and boot-failure recovery: `0053-x1e-cs-native4k-threads-and-skip.patch` and `0054-x1e-cs-native4k-skip-published-only.patch` (from UniXNU-piano k27 0067/0070) add `cs-native4k-skip=1` and mark only blobs published by the skip path. p20 measured: `map_and_slide_2_np pid=1 files=83 mappings=104 enter` moved from `t=27.72 s` to `t=3.28 s`; launchd boot-mode was at 05:04:13.438 with kernel `boottime` 21:04:11 (~2.4 s), and SSH was reachable ~20 s after `boottime`; the p20 report was `code-signature pre-hash skipped (cs-native4k-skip=1): 452 files, 7131 MiB not hashed (110194 4 KiB pages accepted without a hash so far)`. Trade-off: the kernel no longer checks 4 KiB page contents against the 16 KiB-page signature hash for those files; code directory, cdhash and trust-cache checks still run, and removing `cs-native4k-skip=1` or using `cs-native4k-threads=6` restores verification. To fit the 997/1000-byte default `macos` line, redundant defaults `x1e-wifi`, `x1e-wifi-irq` and `x1e-bt-irq` were removed. `0052-x1e-boot-hardware-watchdog.patch` makes `x1e-boot-wdog=<secs>` arm both the existing PSCI deadline and the ARM SBSA GWDT (refresh `0x1C840000` / control `0x1C850000`, 45 s offset) in `EARLY_BOOT` with a 5 s kernel heartbeat; `tools/stage1-kc/native-display/x1e-display-ready.sh` + `org.x1e.display-ready.plist` (installed to `/usr/local/libexec` and `/Library/LaunchDaemons` on macOS) wait up to 30 s for `debug.x1e_boot_wdog`, require five stable 5 s WindowServer/DPU-flip checks, then write `debug.x1e_boot_wdog=0` to disarm both watchdogs. Measured normal boot: `GWDT armed (offset=45 s, ...)`, then `GWDT disarmed` and `disarmed cleanly (was 300 s)`; failure test with `x1e-boot-wdog=60 x1e-boot-wdog-hold=1`: `[x1e-boot-wdog] TIMEOUT (60 s) without disarm -> flushing klog & PSCI SYSTEM_RESET`, followed by Ubuntu (`BootCurrent: 0002`, `BootOrder: 0002,0001`, `BootNext` absent). Final clean KC SHA-256: `7e943c7a3c46c1bd18403ea5812cbea25039d8c0c26a6b46ab619c316aee753b`. This covers hangs after XNU `EARLY_BOOT` (including dyld, launchd and WindowServer); hangs before `EARLY_BOOT` or in firmware/DarwinBoot still require a reset from firmware/watchdog or the fallback boot entry.

2026-12-22 PerfPowerServices and fast-boot audio-auto fixes: the ASUS Data volume lacked `SMCMonitorCadence=0` in `/Library/Preferences/com.apple.powerlogd.plist`, so `PerfPowerServices` spun in `PLSMCMetricsAgent getAllKeys -> SMCGetKeyFromIndex` (measured 99.6% CPU and 12:43 CPU time over about 6 h sampled across a 30 s guard). Writing `SMCMonitorCadence=0` and restarting the job dropped its average CPU to 0.067% over 30 s; `tools/macos/x1e-powerlog.sh enable` now kickstarts a running job, and `x1e-powerlog.sh guard 8 4` measured 0.00% average CPU. On fast boots LaunchDaemons can run before `X1EGopDisplay` registers `debug.x1e_adsp_pas`, so `x1e-audio-auto.sh` failed with `unknown oid`; it now waits up to 30 s for that sysctl, and the next boot brought audio up automatically to `st=70 hal=1` (exit 0). Measured note: while no console user is logged in, `audiomxd` can retry `BTAudioRoutingRequest` (`No user logged in`) at high CPU; after auto-login/console session registration it syncs with `audioaccessoryd` and settles to 0% CPU over a 10 s delta, with `configd` and `PerfPowerServices` also at 0% in the same window.

2026-12-22 Apple Account and Find My Mac: interactive Apple Account sign-in succeeded on ASUS macOS 27.2 (measured `LinkQuality : 100`, `apsd` APNs push, `akd`/`accountsd` account save). `k27-deny-exec=/usr/libexec/mobileactivationd,...` maps `mobileactivationd` to the signed local bridge `/usr/local/libexec/x1e-absentd` (`launchctl print system/com.apple.mobileactivationd` shows `state = running`, `runs = 1`, `last exit code = (never exited)`); the bridge returns clean local `com.apple.MobileActivation.ErrorDomain` `-1` errors for `issueClientCertificateWithReferenceKey:options:completion:`, `issueDCRT`/`issueUCRT` and attestation instead of letting NSXPC drop replies. This is a local MobileActivation status bridge, not a SEP/activation bypass; because SEP/BAA is absent, advanced Activation Lock/lost-mode erase attestation may remain incomplete and Find My Mac should not be the sole anti-theft mechanism. Find My Mac was enabled at 22:52:16: `findmydeviced` logged `Enabling Find My Mac`, saved the FMM account/token, and reported `FMMCanBeEnabled returning TRUE` / `CP_IsActivationLockAllowed = 1`; no later disable or account-removal event was logged. Local `ODRecordVerifyPassword` failures earlier were local Mac account-auth checks, did not prevent enabling Find My Mac, and were not caused by Apple server auth. App Store sign-in was also verified; possible display/UI anomalies remain under investigation. `tools/macos/x1e-apple-account-check.command` collects the status and logs for that user-side check.

2026-12-23 boot display cleanup: `patches/efi/darwinboot-quiet-handoff.patch` keeps DarwinBoot normal-path `Print`/`DEBUG` text off the UEFI console (boot arg `x1e-dboot-log=1` restores it) and removes the hand-off green bar from `Entry.S`; XNU `0055-x1e-quiet-early-boot-screen.patch` leaves the early-framebuffer progress bars off by default (`x1e-early-fb-progress=1` enables the C-side bars) while keeping the early crash screen; `X1EGopDisplay` clears the boot framebuffer to black instead of dark blue. Measured on ASUS (DarwinBoot SHA-256 `d731b329b0180032454b8a1efe0197671f101c28872000e3ba9354e526f06658`, KC SHA-256 `ee1e66261a7263596fdd951e1898f374a9b833ff23b1b47e231611a95dc92f0d`): the boot sequence is UniXNU menu → black → Apple boot screen, with no hand-off text, color bars, blue screen or green bar. This is a visual cleanup, not a boot-speed change (reboot-to-SSH measured ~22–26 s including the 8 s UniXNU menu timeout). With macOS login app-window restoration left enabled, a restored app window can still flash briefly before the desktop during login; disabling login restore would remove that flash and was intentionally not changed.

2026-12-23 ASUS internal DMIC capture fix: the VA macro captured pure zeros because the WCD9385 MIC BIAS3 supply and SoundWire CSR interface were never enabled. `X1EAudioEngine.h` now votes the `bobb1` (`vreg_bob1`) 3.6 V HPM rail, configures the LPI TX/RX SoundWire pins (gpio0-5), brings up the TX macro `0x06AE0000` + `swr2` `0x06D30000` with the `lpasscc` TX CGCR reset (`0x06EA0000 + 0xC010`), pulses WCD938x reset on TLMM GPIO191, runs the WCD938x `io_init` + 1.8 V MIC BIAS3 enable sequence, and adds the missing capture MFC (`0x6031`) module/config plus VA-SWR divider/reset and DMIC clock/PGA ordering. Measured on ASUS 2026-12-23 (KC SHA-256 `b38aaee9b7ecc67fd1478f1015074dc1eb3b37123cecf481461aa628e4bc171f`, ADT `552e18f857844fba8c8fd5ee26ae347bfb6b0c748978757ad277ee6730652463`): `wcd(dev=1,id=0x1170223,err=0,bias=1,swr=0x4)`, `gs=0x3ff`, `rail=0xf`, boot self-test `mic(ok=1,rd=65/61,pk=577,mn=71,nz=58367)`, and live `debug.x1e_audio_ctrl=2` probe `mic(ok=1,rd=128/120,pk=345,mn=51,nz=56372)` with `periodErr=0` and zero GPR read timeouts.

2026-12-23 upstream Metal frontend bundle: NativeMetal `f884d7e` + current `NativeMetal-x1e-v59.patch` (missing final hunk context repaired) + `NativeMetal-x1e-compat.patch` and Mesa `85fda3b` + current `mesa-85fda3b-x1e-ir3.patch` were refreshed and rebuilt. `build-bundle-linux.py` now regenerates AIR/PM4/frontend sources on Linux, compiles the AIR compiler pool/pack cache/dynamic-threadgroup/A740 blit changes and links the bundle; the Photos XR patch was regenerated against the new generated frontend (SHA-256 `77510bcda14448f3c557326f7edcacb9fe80399c02d910f88646f695d4d2c08d`). Installed Photos XR bundle cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab` (binary SHA-256 `cecf488d1f0ffa00981ffd1b61a5d85f2c45c3e13476baf824d53e96582cc294`), trustcache SHA-256 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac` (old modules preserved, new CDHash added); non-XR build cdhash `0f80311dafd44e07ffb8bdfaaf24b3ecde73fd9c`. Boot-verified on ASUS `26B8125`: WindowServer loaded the new bundle and logs showed `CA_FORCE_TRIPLE_BUFFERED_LATENCY set`, `nmv2-cache-init mode=dir`, `nmv2-air-cache ... cold=30`, `nmv2-pass-emit submits=1536`, `X1EGpuResets=0`, `X1EGpuRecoveryFailures=0`, `X1EGpuPoisoned=No`, `X1EPresentLatch timeouts=0` and `X1EDpuUnderrunCount=0`; the login-window boot check had 0 GPU resets; after console login and launching Photos/Safari/Codex, WindowServer continued rendering and one self-recovered GPU preemption timeout was observed (`X1EGpuResets=1`, `X1EGpuRecoveryFailures=0`, `X1EGpuPoisoned=No`, `X1EGpuPreempt dead=1 tmo=1`, `X1EPresentLatch timeouts=0`, `X1EDpuUnderrunCount=0`), with no crash or additional resets in the following minutes; logged-in Photos gallery visual confirmation and ASUS Metal benchmarks remain pending.

2026-12-23 Weather depth/stencil mip fix: Weather crashed creating a 16x16 four-level mipmapped `Depth32Float_Stencil8` TILE6_3 texture (`newTextureWithDescriptor:` returned nil with `tiled63_depth_mips_unsupported`, then VFX `TexturePool.swift:62` fatal error). `NativeMetal-x1e-weather-depth-mips.patch` adds TILE6_3 depth/stencil mip layout, split D32F/S8 plane views and per-mip depth attachment targeting, and relaxes the Rust view validator for sub-level D32F/X32_Stencil8 plane views; `build-bundle-linux.py` now rebuilds `native-metal-v2-ffi` from source via the Linux Rust toolchain. The regenerated Photos XR patch targets frontend SHA-256 `77510bcda14448f3c557326f7edcacb9fe80399c02d910f88646f695d4d2c08d`. Deployed bundle cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab` (binary SHA-256 `cecf488d1f0ffa00981ffd1b61a5d85f2c45c3e13476baf824d53e96582cc294`), trustcache SHA-256 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`. The first probe (bundle cdhash `c7b3bca9050c42db7a17a31298d85eb41f9b6fec`) verified 16x16 D32S8 mip texture creation, D32F/X32_Stencil8 plane views and a combined depth+stencil mip0 render pass, but mip1 sub-view creation was still rejected by the Rust validator. The patched Rust build and bundle `06095ac` were deployed at 02:47; the host became unreachable after the following reboot, so final probe and Weather launch validation remain pending. On the next boot and console session (2026-12-23 09:07), the final probe on bundle cdhash `06095ac` passed all five mip levels (16x16, 8x8, 4x4, 2x2, 1x1; all command buffers `rc=0`), and Weather launched and stayed running for over 2 minutes with no new DiagnosticReports crash. Weather still logs non-fatal `MTLBinaryArchive is unsupported` (-5) / renderbox precondition faults, unchanged from upstream main.

2026-12-30 upstream sync (source and host verification; ASUS rebuild/boot validation pending): on top of merged PR #1 (`4069455`), the fork merged upstream `287888c` (73 commits from `fb2a5dc`) into `sync/upstream-287888c`. The merge retains this fork's Wi-Fi events 15/55, ASUS USB xHCI/DWC3 topology, ADT identity and firmware paths, and the deliberate omission of XNU `0026` and `dev-no-assertions`; it also brings Metal fixes (Bitcode v1, HEIC preview, bicubic→LINEAR, unaligned 2D row copy, resource completion/cache/GL depth and `loop-fmad`), runtime CPU topology and ADT validation, battery policy, USB4 late enumeration/P0 orientation and xHCI receive policy. `build-bundle-linux.py` now exports a clean NativeMetal `f884d7e` tree into the build directory and applies the full v59/compat/fix-*/weather stack there; Mesa receives any missing ir3/loop-fmad patch and is rebuilt when changed. The newly generated frontend SHA-256 is `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db`, and the Photos patch was rebuilt against that actual frontend and clean-apply verified. The transactional `tools/update.py` was merged, but its ASUS multi-boot layout must still be preview-validated. Host tests passed: CPU topology, battery policy, Type-C DP, USB poll/Rx, P0 orientation (30/30 without ASan), three Wi-Fi suites, GPU route/2m/slumber, `tools/test_update.py`, NVMe late-enumeration simulation and free-wakeup; `test_memlat` requires an aarch64 host, and `test_p0_orientation` shows environment-flaky ASan crashes. All of this is source merge and host validation only: no ASUS KC/GPU bundle rebuild or hardware boot has been performed yet. Upstream unmerged `fix/panic-wait-and-user-pac` and `fix/gpu-firmware-required` remain follow-up items (the latter must be adapted to honor `FWDIR/FW_BOARD_DIR`).

2026-12-31 ASUS integration build: the fork `main` (`18ac4fe`) was combined with 15 applicable generic upstream fixes and the retained local work. The UniXNU menu now opens with Windows, Ubuntu, GPU Native, CPU 60 Hz and the optional USB4 profile; IOResources and NVMe per-request traces are opt-in, and the verified `org.x1e.bluetool` replacement is applied after the kernel publishes `/dev/cu.BLTH`. The KC was rebuilt with `X1ECamera` (SHA-256 `c31da5384146860291c1143e59d733af7b748fcb654f3c1ff71bd01b79c91344`, 106 fileset members and 12 native kexts), the ADT with `lp-sip0=2051` (SHA-256 `03ee0766b7cefb1844120792c7a78a6940ce6fd96ff1ceb146fea2b21831f5b4`), and `verify_fileset_layout` passed. The KC/ADT/menu and the matching BlueTool, MobileActivation, display-watchdog and audio-auto userland were deployed to the internal ESP and p19 with backups; the existing GPU bundle was preserved for this first boot regression. ASUS hardware boot validation is pending.

## 2. Hardware differences from upstream Yoga

| Subsystem | ASUS S5507QAD | Upstream Yoga Slim 7x |
| --- | --- | --- |
| Panel | 2880×1620, 340×190 mm, no notch or touch; 1440×810, 1600×900, and native 2880×1620 are exposed (the native mode may require "Show all resolutions") | 2944×1840, 90 Hz, touch and notch |
| Keyboard | GENI `0x00B94000`, address `0x3A`, 0B05:4543, HID reports `0x36/0x37` | GENI `0x00B80000`, 048D:8987, `0x32/0x33` |
| Touchpad | GENI `0x00B80000`, address `0x15`, 093A:3016, desc reg `0x01` | Same bus, address `0x2C`, desc reg `0x20` |
| Touchscreen | Absent on this SKU; no ADT node | Goodix 27C6:0123 |
| USB | MP `0x0A400000` (two right USB-A), C0 `0x0A600000`, C1 `0x0A800000`, TF `0x0A200000` | Upstream three-controller table |
| Audio | One WSA bus `0x06B10000`; WSA884x dev2=left, dev1=right; shared active-low reset GPIO12; stereo mask `0x3` | Two WSA buses, four channels |
| Camera | OV02C10 on CCI1/i2c1 `0x36` → CSIPHY4 → full CSID0 → IFE0 RDI0; no shutter GPIO99 or privacy LED GPIO110 | CSID-lite0 → IFE-lite0; shutter/LED |
| Firmware path | `qcom/x1e80100/ASUSTeK/vivobook-s15/` | `LENOVO/83ED/` |
| Cooling | Hardware has an active fan, but ASUS EC protocol is not ported | Yoga EC reader verified |

ASUS ADT data lives in `MACHINES["asus-vivobook-s15"]` in `tools/stage1-kernel/build_x1e_adt.py`; compile-time macros live in `tools/stage1-kc/X1EMachineDefs.h`; `X1E_MACHINE=asus-vivobook-s15` selects them.

## Linux-only system disk construction

The upstream Mac dependency exists because Apple Installer creates the iSC/Preboot/Data layout. This fork replaces that step with auditable Linux operations. The following recipe booted ASUS hardware with 27.2 components; it is not an unverified one-command claim.

### Inputs and boundaries

Required:

- a self-supplied, verified UniversalMac IPSW;
- outputs from DVM `scripts/product.py inputs`;
- `apfsprogs`, `linux-apfs-rw`, QEMU and a Linux kernel able to run `linux-apfs-rw`;
- operations only on unmounted image files or dedicated APFS/iSC partitions.

Do not mount several APFS volumes simultaneously and write through the host `linux-apfs-rw`. The ASUS build used QEMU with `linux-apfs-rw`, one volume mounted at a time.

### 1. Components and trustcache

```bash
cd "$WORKSPACE/xnulinux-dvm"
python3 scripts/product.py inputs

cd "$WORKSPACE/Snapdragon-Hackintosh"
tools/build-trustcache.py --ipsw "$WORKSPACE/deps/ipsw/<your>.ipsw"
```

`artifacts/27.2/` must contain `os.raw`, decrypted SystemOS/AppOS DMGs and root hashes. The trustcache must match the final system disk version.

### 2. Main APFS container

Grow the original OS container to 55 GiB and add Data in the System volume group plus Preboot, VM and Update:

```bash
cd "$WORKSPACE"
cp --sparse=always xnulinux-dvm/artifacts/27.2/os.raw deps/work/main.apfs
truncate -s 55G deps/work/main.apfs
python3 xnulinux-dvm/scripts/apfs-add-volumes.py add deps/work/main.apfs \
  --grow-to $((55 * 1024 * 1024 * 1024)) --group-with 0 \
  Data:D Preboot:B VM:V Update:E
```

Copy `System/Library/Templates/Data/` into Data, preserving numeric ownership `0:0`/`0:80` and permissions. QEMU APFS tools add users, debug settings and offline components later.

### 3. Bootable cryptex layout

Placing SystemOS only at `Preboot/<BOOT_UUID>/cryptex1/current/os.dmg` failed on ASUS:

```text
shared cache not found: root = system volume, path = System/Library/dyld/
ignition boot failed: 19
```

The working ASUS layout is:

1. merge decrypted `Cryptex1,SystemOS` into `System` so `/System/Library/dyld/` exists before ignition;
2. create `Preboot/Cryptexes/OS -> /`;
3. place `Cryptex1,AppOS` in `Preboot/Cryptexes/App`;
4. create `Preboot/com.apple.security.cryptexd/Cryptexes`;
5. rename the old `Preboot/<BOOT_UUID>/cryptex1` to `cryptex1.disabled` for evidence/rollback.

Finish with `apfsck`. This layout is an ASUS measurement; re-check ignition behavior after changing macOS builds.

### 4. iSC container

```bash
cd "$WORKSPACE/deps/work"
truncate -s 1536M isc.apfs
unshare -r "$WORKSPACE/xnulinux-dvm/sources/apfsprogs/mkapfs/mkapfs" \
  -L xART isc.apfs 393216
python3 "$WORKSPACE/Snapdragon-Hackintosh/tools/apfs-set-role.py" isc.apfs xART 0x100
python3 "$WORKSPACE/xnulinux-dvm/scripts/apfs-add-volumes.py" add isc.apfs \
  iSCPreboot:B Hardware:H
"$WORKSPACE/xnulinux-dvm/sources/apfsprogs/apfsck/apfsck" isc.apfs
```

Use a 2 GiB GPT iSC partition: the first 1536 MiB hold the container and the tail includes the 1 MiB kernel log ring. `apfsck` must return 0.

### 5. GPT and writing

On the current ASUS disk, p1–p18 remain untouched and only new free space is used:

- p19: Apple APFS, 253 GiB;
- p20: Apple Silicon boot/iSC, 2 GiB.

Confirm `sgdisk -p`, the backup and `lsblk` agree before writing:

```bash
sudo dd if="$IMAGE" of="$TARGET_PARTITION" bs=16M \
  iflag=fullblock oflag=direct conv=fsync status=progress
```

Then run `sudo tools/detect-disk-layout.py /dev/nvme0n1 --write` so the KC whitelist, log-ring LBA and container UUID match the real partitions.

### 6. Offline modification and QEMU loop

The QEMU APFS tools treat the target partition as an unmounted block device and do not depend on host APFS mounting:

- `tools/qemu-apfs-inspect.sh`: read-only listing/extraction;
- `tools/qemu-apfs-install-files.py`: copy files with mode/uid/gid preservation;
- `tools/qemu-apfs-gpu-install.sh`: install a GPU bundle;
- `tools/qemu-apfs-seed-user.py`: create an auto-login user; `--password` must be provided explicitly;
- `tools/apfs-repair-cloneinfo.py --repair`: repair the stale `cloneinfo_xid` after offline writes.

**Hard rule:** after every QEMU/linux-apfs-rw write to p19, run before booting macOS:

```bash
sudo tools/apfs-repair-cloneinfo.py /dev/nvme0n1p19 --repair
```

After the first offline GPU install this issue stopped boot before `/sbin/launchd`; repairing the Data volume superblock `cloneinfo_xid` restored boot.

### 7. What QEMU proves and does not prove

QEMU + AAVMF attached read-only to the real ESP can verify:

- `UniXNU.efi` loads the menu TOML;
- `DarwinBoot.efi` validates args and loads KC/ADT/trustcache/addon;
- `ExitBootServices` and hand-off to the kernel.

QEMU `virt` lacks ASUS GIC/DWC3/SMMU/display hardware, so it cannot replace real APFS, userland, GPU, Wi-Fi, audio or camera validation.

## Why Linux builds are sufficient

### DVM and XNU/KC

```bash
export DVM_DIR="$WORKSPACE/xnulinux-dvm"
export X1E_FW_ROOT="$WORKSPACE/deps/firmware"
export X1E_CAMERA_LINUX="$WORKSPACE/linux-v7.3.8"
export X1E_MACHINE=asus-vivobook-s15

tools/fetch-refs.sh
tools/build-unixnu-efi.sh
tools/stage1-kernel/prepare-tree.sh
tools/stage5-wifi/prepare-ath12k.sh
tools/stage1-kc/build-kc-x1e.sh
```

The ASUS aarch64 Ubuntu host uses DVM's native `toolchains/linux-aarch64`; EDK2 `GenFw` is rebuilt for the local aarch64 architecture.

### GPU plugin

- `tools/build-xnucpu-metal-linux.py`: builds arm64/arm64e `XnuCpuMetal.bundle` with LLVM 21 and cctools, creating link-only stubs for arm64e Objective-C metadata.
- `tools/stage4-native-metal/build-bundle-linux.py`: exports a clean NativeMetal `f884d7e` tree into the build directory and applies the full v59/compat/fix-*/weather stack, then regenerates AIR/PM4/frontend sources, rebuilds the arm64e `native-metal-v2-ffi` Rust archive via `deps/native-metal/tooling` cargo + `llvm-objcopy` PAC renames, compiles the C/C++/ObjC++ units with Linux clang and links `NativeAdrenoMetalV2` via `link-bundle-linux.py`; Mesa receives any missing ir3/loop-fmad patch and is rebuilt when changed. With `--photos-xr`, it applies the regenerated Photos Color XR patch (pinned to the new frontend SHA-256 `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db`) adapted to the ASUS `&BGA/&RhA` surface path and enables XR surfaces for system Photos and WindowServer on `26B8125`/`26C60`.
- `tools/stage4-native-metal/link-bundle-linux.py`: links `NativeAdrenoMetalV2.bundle` with cctools, Mesa static libraries and exact symbol stubs, then refreshes the ad-hoc CodeDirectory.
- `tools/add-gpu-bundle-trustcache.py`: adds every Mach-O slice CDHash as a local module in the KC trustcache.

### Audio, Wi-Fi and camera

- **Upstream sync baseline**: `sqlsec/Snapdragon-Hackintosh` at `c0d3d98` (35 newer commits merged into local `dev`; ASUS boot-verified KC SHA-256 `a266af62e630f558046d726c4768f0f3dff123a12ed693c97d45c829885ae1b0`). This fork carries its HID lock-order fix, Metal frontend submission/callback fixes, Adreno CP fix, battery/SMC scripts, the optional 3-port USB4/Thunderbolt 4 driver (`X1E_USB4=1`, boot arg `x1e-usb4=7`), the rounded-corners tool, and Metal AIR compiler pool/pack cache/A740 blit changes; USB4 is not yet ASUS hardware-validated; the new upstream Metal frontend features were rebuilt into the ASUS GPU bundle on 2026-12-23 and loaded by WindowServer (see the Metal bundle bullet below). Audio, display and camera keep the upstream implementations while isolating ASUS hardware differences behind the machine macro instead of maintaining a separate protocol stack.
- **Adapted for ASUS and included in the KC**: `X1ECamera` uses OV02C10, CSIPHY4, the full CSID0→IFE0 path and one 2.8 V supply rail, with the Yoga shutter/LED assumptions removed. The ASUS module is rotated 180° relative to the Yoga reference, so the driver enables HFLIP and VFLIP in the sensor (`XWin=2/YWin=2/0x3820=0xB0`); preview, CMIO and AVFoundation therefore share the correct orientation without changing the Bayer phase. The host test passes `30/30` for both Yoga and ASUS configurations. The camera is the final native fileset; deterministic slots choose its address and no historical address equality is required. Both the p16 primary and p17 verification entries enable `x1e-camera=3`.
- **Portable Photos/wallpaper compatibility**: the upstream Photos Color XR patch is regenerated against the merged-source ASUS frontend and rebuilt on Linux as a separate GPU bundle (Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`), installed to p19 `/Library/GPUBundles/NativeAdrenoMetalV2.bundle`. The trustcache was updated preserving old modules and adding only the new CDHash. The restricted XR path is enabled for current `26B8125` and upstream `26C60`; other OS builds automatically keep the original path. WindowServer loaded this bundle at boot with zero GPU resets; logged-in Photos gallery visual thumbnail validation is still pending.
- **Deferred upstream work**: Hexagon NPU/CDSP runtime is gated to upstream `26C60`/27.3 (`X1ECdspService.cpp` checks the 26C60 kernel banner/IOSurfaceRoot layout; tools require build 26C60), so it is not enabled in the current 27.2 `26B8125` KC. ASUS CDSP firmware-path adaptation is in place (`ASUSTeK/vivobook-s15` + Windows `CDSP/` dsp files) for a future 27.3 build. The experimental 26C60 kernel profile and Yoga-panel-only Dynamic Island/90 Hz code remain deferred. Upstream `0047-dev-no-assertions` stalled after launchd twice on ASUS and stays disabled by default; the patch remains in-tree for an isolated retest.
- `tools/stage5-wifi/build-supplicant-macos.sh` cross-builds macOS arm64 `wpa_supplicant` on Linux and packages its offline installer.
- `tools/stage1-kc/native-audio/hal/build-hal-linux.sh` builds a universal `arm64 + arm64e` `X1EAudio.driver` with an ad-hoc CodeDirectory containing the `Info.plist`/`CodeResources` special slots.
- `tools/stage5-camera/build-macos.sh` and `cmio/build.sh` cross-build camera tools, viewer and CMIO extension on Linux.
- The target's built-in `codesign` only signs/activates local extensions; no second Mac is required.

The Linux HAL builder now emits the `arm64e` slice and follows XNU's exact tail-page rule: like Apple's `codesign`, the final page hashes only the bytes within `codeLimit` and never zero-pads first. Hardware testing confirmed speaker audio, non-zero internal DMIC capture, local camera capture and the 180° orientation correction; the rebuilt Photos XR bundle loaded in WindowServer on `26B8125`, but logged-in gallery thumbnail validation is still pending.

## KC layout and structural validation

macOS does not require `com.x1e.driver.*` to remain at one historical set of
addresses. Firmware, the XNU fileset loader, and `OSKext` use the actual
`LC_FILESET_ENTRY`, child Mach-O, and `kmod_info` addresses. An old address map
is a bootable snapshot fingerprint, not a source-code ABI.

The Mac-free build uses deterministic slots in
`tools/stage1-kc/kc_build_x1e.py`:

- `__TEXT_EXEC` uses 256 KiB allocation bins for code-size changes;
- `__TEXT` uses 16 KiB bins; data segments use live sizes;
- ordinary changes within a bin do not move later native kexts; crossing a bin
  boundary triggers automatic relayout;
- do not restore layout with NOPs, padding arrays, or log-string length tricks.

Every build runs `tools/stage1-kc/verify_fileset_layout.py` and verifies child
containment/non-overlap, flat file mappings, `kmod_info` and prelink load
addresses, native start/stop pointers, chained-fixup targets, and the absence of
unchained absolute collection pointers in writable data. Only a passing KC may
be installed on the ESP.

The 2026-12-19 regression test changed `X1EGopDisplay` through two real code
size steps: a diagnostic probe grew `__TEXT` from `0xf3c0` to `0xf3e0`, and
restoring the full R1 diagnostics grew it to `0xf5a0` with `__TEXT_EXEC` at
`0x848f0`. In both comparisons the entry addresses of the other 11 native
kexts remained unchanged, with no new NOPs, padding arrays, or log-length
adjustments.

Keep the previous bootable KC/ADT/trustcache on Linux for rollback. That backup
is a recovery aid, not a requirement that addresses stay byte-identical.

## Safety boundaries and backups

| Range | Rule |
| --- | --- |
| p1–p18 | Windows, Ubuntu and existing ESP: never move or rewrite |
| p19 | macOS APFS only; verify the `detect-disk-layout.py` range |
| p20 | iSC/log ring only; final 512 KiB is the kernel ring |
| ESP | Add/update only `EFI/UniXNU/`; leave `EFI/ubuntu` and `EFI/Microsoft` intact |
| UEFI | Preserve existing entries; test with one-shot `BootNext` |
| Firmware | Never write |
| `config/machine.env` | Never commit or share |

Store backups on Linux, not in a full ESP. Back up Data-volume critical blocks before offline changes and repair `cloneinfo_xid` immediately afterward.

## ASUS local Ubuntu workflow

### Responsibilities

| Stage | Location |
| --- | --- |
| Development and native build | ASUS Ubuntu: aarch64 toolchain, KC/ADT/bootloader, userland components and offline QEMU checks |
| Disk and deployment | ASUS Ubuntu: ESP/p19/p20 writes, backups, rollback and one-shot `BootNext` |
| Hardware validation | ASUS macOS: desktop, display, input, Wi-Fi, audio, camera, system logs and crash reports |
| Log analysis | ASUS Ubuntu: p20 kernel ring and offline APFS inspection and repair |

Everything runs on the same ASUS by switching between its Ubuntu and macOS installations. No second Linux or Mac host is required.

### Recommended loop

1. Edit and review source directly in the local fork checkout under ASUS Ubuntu.
2. Run the native aarch64 build, host tests and offline QEMU boot-chain validation on ASUS Ubuntu.
3. Back up the ESP, KC/ADT/trustcache and critical blocks to the Ubuntu filesystem; update only `EFI/UniXNU/` and arm one-shot `BootNext`.
4. Reboot the ASUS into macOS and complete desktop and hardware validation.
5. Reboot to ASUS Ubuntu, extract the previous p20 kernel ring and APFS DiagnosticReports/preferences, then continue analysis.
6. Record the commit, boot entry, KC/ADT/trustcache SHA-256, p20 summary, reproduction and rollback version for every experiment.

The upstream `tools/update.py` tool can transactionally update the ESP and macOS userland components, with a read-only preview by default. On ASUS, first confirm it preserves `unixnu-asus-vivobook-s15*.toml`, the Ubuntu/Windows boot entries and one-shot `BootNext`, then add `--execute`.

### Reproducibility

Repository source, documentation, commit history and redacted log summaries are the reproducible authority. Each machine generates its own `config/machine.env` locally; never publish passwords, private keys, IPs, `machine.env`, firmware or IPSW.

## Known open issues (2026-12-23)

- **Restored app window flashes during login**: with macOS app-window restoration kept enabled, login restores the previous session's apps (13 entries in `~/Library/Group Containers/group.com.apple.loginwindow.persistent-apps/persistantApps`) and a restored window (for example NeteaseMusic) can be ordered in front for about 1.5 s before `WindowManager` moves it behind the desktop. GPU resets were 0; the behavior is in macOS login/TAL restore ordering, not the boot display patches. The user chose to keep app-window restoration, so it remains open; possible alternatives are launching restored apps hidden or disabling login restore, both intentionally not applied.
- **Mission Control widget flicker and Liquid Glass residue**: swiping up to Mission Control makes the three left desktop widgets (Calendar, Weather, Photos memories) flicker; after swiping down they remain in the translucent Liquid Glass state until clicking the desktop triggers a redraw and restores the normal style. Measured 2026-12-23 on ASUS: GPU resets 0, `X1EGpuPoisoned = No`, no NotificationCenter/GPU errors; likely a `WindowManager`/SkyLight backdrop or redraw-state bug after Exposé exit, still open.
- **App Store display/UI anomaly (pending details)**: App Store sign-in is verified working on ASUS, but a possible display/UI bug has been reported and still needs a screenshot/reproduction description before diagnosis; status is tracked as open.
- **Weather depth/stencil mip fix, location and permission (2026-12-23)**: Weather's VFX crash (`tiled63_depth_mips_unsupported` -> `TexturePool.swift:62`) is fixed by `NativeMetal-x1e-weather-depth-mips.patch` and bundle `06095ac`; the headless probe passed all five mip levels (`rc=0`) and Weather launched and stayed running >2m with no new crash report. Weather still logs non-fatal `MTLBinaryArchive is unsupported` / renderbox precondition faults. Location Services was disabled system-wide (`locationd` denied executables); enabling `LocationServicesEnabled=true` in `/var/db/locationd/Library/Preferences/ByHost/com.apple.locationd.<locationd-UUID>.plist` (backup `/tmp/locationd-backup-093123`) and restarting locationd changed Weather from `denied` to `notDetermined`, and it now shows the Location prompt. Deeper measured cause: `airportd` live scans complete with `error=0` and update its scan cache, and `locationd` logs `WifiScan, executed ... n 17/18`, but `locationd` never receives `com.apple.coreWLAN.notification.scanCache` and never runs `WifiLoc, processScanResult`/`@WifiFlow` afterwards (`@WifiFlow aps in 0 ... usableAps 0 ... nofix`), reproducing upstream issue #77. Upstream OPPO Pad Mini PR #13 (macOS 27.3 / IO80211 26C5035r) found `airportd` separately handles Apple80211 event 15 (`SCAN_CACHE_UPDATED`) and fixed Maps/Weather by posting event 15 after event 10 on successful scans with BSS refreshes while crediting scan coverage only on completion. Ported that fix to `tools/stage1-kc/native-wifi/X1EApple80211.cpp` with a 100 ms delayed event 15 (`e6cbc57`) so `airportd` finishes reading `kScanResult` and refreshes its CoreWLAN cache before locationd is notified. Deployed KC SHA-256 `8a923aeccde404cd482f116515cc419c4c7f0c37cf8186727fff45ae48cf35bf`, ADT `16271623be37b02f43d135699ec7eaa42c32a3f08ecbec78ba9852b6a63884f5`, trustcache unchanged `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`; ESP/GPT backups `build/esp-backup/full-ESP-20261223-102819`, `gpt-20261223-102819.bin`, `UniXNU-20261223-102820`. **Verified on ASUS 2026-12-23 10:29**: ring logged `a80211: event 15 (0 bytes) -> 0`; `airportd` logged `_bsd_80211_event_callback: SCAN_CACHE_UPDATED/15 (en0)`; `locationd` logged `WifiService, event ... scanCache, resultCount, 25`, `WifiLoc, processScanResult, aps, 25`, `@WifiFlow aps in 25 cleaned 25 usableAps 11 maxAge 20.1`, `compute 11 hacc 40.0 conf 80`, `@ClxWifi Fix 1 ... acc 40.00` and `outcome fix`; an earlier `resultCount 1` notification also produced `acc 60.00` fix. No new `locationd` crash in this boot. Weather's app-level Location permission still needs a console login to click Allow; Auto-Join was restored by the user and the reboot auto-associated B0514.
- **Wi-Fi auto-join race at boot (2026-12-23 analysis)**: On the 02:47 boot `X1EWifi` attached `en0` and reached stage=4 by 02:47:57, but airportd's auto-join attempts at 02:48:01/10/13 all aborted with `error=(37 'driver not available'), reason=DriverUnavailable`; the 60 s background scan at 02:49:01 succeeded (41-49 results) without re-triggering a join, and the 02:58:21 screen-off retry also aborted with `DriverUnavailable`. Earlier 02:34 and 02:41 boots auto-joined B0514 about 8-9 s after airportd start, so this is a first-boot auto-join/driver-readiness timing race. Additionally, `/Library/Preferences/com.apple.wifi.known-networks.plist` currently has `AutoJoinDisabled => true` for B0514 (airportd logged `Auto-join disabled state changed` at 09:05:57), so B0514 will not auto-join until Auto-Join is re-enabled in Wi-Fi settings.
- **Self-recovered GPU preemption timeout after login (2026-12-23)**: the login-window boot check reported `X1EGpuResets=0`; after logging in with Photos, Safari and Codex starting, one GPU preemption timeout occurred (`X1EGpuPreempt dead=1 tmo=1`) and recovered as `X1EGpuResets=1`, `X1EGpuRecoveryFailures=0`, `X1EGpuPoisoned=No`; WindowServer kept rendering with `X1EPresentLatch timeouts=0` and `X1EDpuUnderrunCount=0`, and the reset count stayed at 1. This matches the pre-existing self-recovered preemption-timeout class seen on upstream Yoga; keep monitoring for recurrence with the rebuilt Metal bundle.

## Next priorities

First rebuild the KC/GPU bundle on ASUS and validate this upstream sync through one-shot `BootNext`, then continue with the hardware items below.

1. Complete USB-C×2, USB-A×2, TF and DP regression, and port ASUS EC/fan telemetry.
2. Investigate the shutdown stall and establish `swap_wait` and ASUS performance/smoothness baselines.
3. Implement an `IONVRAMController` for cross-boot NVRAM persistence (including battery health).
4. Log in at the console, grant Weather's Location prompt and validate Weather launch/location-aware behavior after the depth-mip and CoreLocation fixes; run ASUS Metal benchmarks and finish Photos gallery thumbnail validation; separately verify FaceTime and track upstream CoreLocation issue #77.
5. Keep the local MobileActivation bridge (`x1e-absentd`); Apple Account sign-in and Find My Mac are verified, while SEP/OIC-backed BAA/attestation, advanced Activation Lock remains incomplete, and possible App Store display/UI anomalies remain to investigate.
