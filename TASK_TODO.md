# ASUS Vivobook S15 task TODO (updated 2026-12-23)

> 自验证优先：只把能在本机通过日志/探针/构建结果验证的修复列入执行项；需要用户登录桌面或上游未修复的项目单独标注为阻塞。

## Active / completed self-verifiable fixes

- [x] **Weather / VFX `Depth32Float_Stencil8` mip 纹理崩溃（GPU bundle）**
  - Root cause: `newTextureWithDescriptor:` rejected TILE6_3 depth/stencil mip pyramids (`tiled63_depth_mips_unsupported`), VFX then hit `TexturePool.swift:62 Fatal error: Unable to allocate render target`.
  - Fix: add `NativeMetal-x1e-weather-depth-mips.patch` (ObjC++ split D32F/S8 TILE6_3 mip layout + plane views + per-mip depth attachment; Rust FFI accepts sub-level D32F/S8 TILE6_3 views).
  - Build: Ubuntu `build-bundle-linux.py --photos-xr` now builds `native-metal-v2-ffi` from source for `arm64e-apple-darwin`; regenerated Photos patch is pinned to frontend SHA-256 `77510bcda14448f3c557326f7edcacb9fe80399c02d910f88646f695d4d2c08d`.
  - Deployed: Photos XR bundle cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`, binary SHA-256 `cecf488d1f0ffa00981ffd1b61a5d85f2c45c3e13476baf824d53e96582cc294`; trustcache SHA-256 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`; ESP backup `build/esp-backup/UniXNU-20261223-024718`; APFS cloneinfo repair backup `build/efi/apfs-backups/20261223-024718/`.
  - Probe: `tools/stage4-native-metal/probes/weather_depth_mips.mm` (16x16 D32S8 5-mip Private texture, per-mip render passes with combined depth+stencil attachments, D32F/X32S plane views).
  - **Verified on ASUS `26B8125` 2026-12-23 09:07**: `/tmp/weather_depth_mips` printed `PASS weather_depth_mips`; levels 0–4 all `ok` (`submit rc=0`, 16x16/8x8/4x4/2x2/1x1); Weather launched via `open -a Weather` and stayed running >2m (PID 6508) with no new DiagnosticReports crash and no `tiled63`/TexturePool errors. `MTLBinaryArchive is unsupported` / renderbox precondition fault is still logged non-fatally (unchanged from upstream main).
- [x] **Photos XR frontend patch refresh**
  - Regenerated against new generated frontend; `build-bundle-linux.py --photos-xr` completed on Ubuntu with new bundle; probe/Weather verification did not disturb Photos bundle.
- [x] **Rebuilt Rust archive path verified**
  - `native-metal-v2-ffi` builds offline from the patched source with `deps/native-metal/tooling` cargo (`nightly-2026-09-05`, `-Z build-std=std,panic_unwind`), then `llvm-objcopy` PAC symbol renames; new bundle links and boots with the new archive.

## Analysis / remaining items

- [ ] **Wi-Fi auto-join after boot (analysis done 2026-12-23, fix not yet made)**
  - Boot 02:47: `X1EWifi` attached `en0` and reached `stage=4` at 02:47:57; airportd started 02:47:58 and its auto-join attempts at 02:48:01/10/13 all aborted with `error=(37 'driver not available'), reason=DriverUnavailable`; the 02:49:01 background scan succeeded (41–49 results) without re-triggering join; 02:58:21 screen-off retry also aborted `DriverUnavailable`.
  - Earlier boots at 02:34 and 02:41 auto-joined B0514 about 8–9 s after airportd start, so this boot hit the known first-boot auto-join/driver-readiness timing race (same class as `radio request failed: -19` before en0 registration).
  - Current per-network state: `/Library/Preferences/com.apple.wifi.known-networks.plist` had `AutoJoinDisabled => true` for `wifi.network.ssid.B0514` earlier; the user re-enabled Auto-Join on 2026-12-23 and later reboots auto-associated B0514 (SSH `192.168.10.249` worked). The 02:47 boot's driver-readiness race remains the issue to investigate. Candidate future driver work: make `X1EWifi` / `X1EApple80211` expose driver-ready/power-on state before airportd's first auto-join window, or confirm why auto-join reports `DriverUnavailable` while manual scans succeed; not changed in this pass.
- [x] **Weather location / CoreLocation (verified 2026-12-23 10:29)**
  - System-wide Location Services had been disabled (`locationd` logged `location disabled system-wide, denying executable ...`). Backed up `/var/db/locationd/clients.plist` and ByHost prefs to `/tmp/locationd-backup-093123`, set `LocationServicesEnabled=true` in `/var/db/locationd/Library/Preferences/ByHost/com.apple.locationd.BC0ADF58-C484-560C-8828-BC53055E91A9.plist` and restarted `locationd`; Weather moved from `denied` to `notDetermined` and shows the Location prompt.
  - Deeper measured cause: `airportd` live scans completed and updated its scan cache, and `locationd` logged `WifiScan, executed ... n 17/18`, but never logged `WifiService, event com.apple.coreWLAN.notification.scanCache` or `WifiLoc, processScanResult`, leaving `@WifiFlow aps in 0 ... usableAps 0 ... nofix` (upstream sqlsec issue #77).
  - Upstream reference: OPPO Pad Mini PR #13 (`GuangYiDing/OPPO-Pad-Mini-macOS-Release`, merged 2026-12-19, tested on macOS 27.3 / IO80211 26C5035r) found `airportd` separately handles Apple80211 event 15 (`SCAN_CACHE_UPDATED`) and fixed Maps/Weather by posting event 15 after event 10 on successful scans with BSS refreshes while crediting scan coverage only on completion.
  - Fix in `tools/stage1-kc/native-wifi/X1EApple80211.cpp`: add `kEvScanCacheUpdated = 15`; track on-air scan pending/baseline; mark scan coverage only at successful completion (`nw_wifi_stats.scans` advanced); post event 15 from a 100 ms delayed thread call after event 10 only when powered, not link-suppressed, completion succeeded, and at least one held BSS is fresh (`age_ms <= elapsed + 1500 ms`) (commits `f755dbc`, `e6cbc57`). The 100 ms delay lets `airportd` finish reading `kScanResult` and refresh its CoreWLAN cache before `locationd` is notified.
  - Deployed: KC SHA-256 `8a923aeccde404cd482f116515cc419c4c7f0c37cf8186727fff45ae48cf35bf`, ADT `16271623be37b02f43d135699ec7eaa42c32a3f08ecbec78ba9852b6a63884f5`, trustcache unchanged `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`; ESP/GPT backups `build/esp-backup/full-ESP-20261223-102819`, `gpt-20261223-102819.bin`, `UniXNU-20261223-102820`.
  - **Verified on ASUS 2026-12-23 10:29**: ring logged `a80211: event 15 (0 bytes) -> 0`; `airportd` logged `_bsd_80211_event_callback: SCAN_CACHE_UPDATED/15 (en0)`; `locationd` logged `WifiService, event com.apple.coreWLAN.notification.scanCache, resultCount, 25`, `WifiLoc, processScanResult, aps, 25`, `@WifiFlow aps in 25 cleaned 25 usableAps 11 maxAge 20.1`, `compute 11 hacc 40.0 conf 80`, `@ClxWifi Fix 1 ... acc 40.00`, `outcome fix`; an earlier notification with `resultCount 1` also produced `acc 60.00` fix. No new `locationd` crash report in this boot (the PID-151 PAC crash report at 10:21 belonged to the previous boot; PID 151 remained stable here).
  - Remaining manual check: log in at the console and grant Weather Location permission to verify the app UI. User restored Wi-Fi Auto-Join; reboot auto-associated B0514 and SSH on `192.168.10.249` worked.
- [x] **USB4 / Thunderbolt 4 upstream stage-2 adaption for ASUS (build + default boot verified; hardware test pending)**
  - Merged upstream `f8f8f0b` (tunneled NVMe, ThunderboltIP E2E/2032 B fragments, EDID DP training/handoff, USB storage hold) plus `a8c95a6` (Wi-Fi recovery protection) and `fb2a5dc` docs into local branch (`fbb5e5a`); ASUS-specific docs kept.
  - ASUS hardware matches Yoga Port 0/1: DT connector@0 -> PS8830 `0xB8C000`, QMP `0xFD5000`, DP0; connector@1 -> PS8830 `0xB9C000`, QMP `0xFDA000`, DP1; USB4 Port 2 (`usb@a000000`/router `0x15500000`) is disabled. ASUS `QcUsb4Filter8380.sys` from the Windows DriverStore passes `tools/usb4/firmware.py` (40816 bytes, SHA-256 `cd4f5929b51f2dbb0b583693ff8d024521c87f0d2e45c7adc142fed976650b99`).
  - ASUS adaptation (`00e329b`): add `X1EUsb4Board.h` with `kBoardPortMask=0x3` and board device name; restrict `X1EUsb4.cpp` mask validation to `kBoardPortMask`; use board name in XDomain/Thunderbolt properties; allow `X1E_USB4=1` on ASUS legacy 27.2 build (Yoga legacy still gated to 26C60); add `macos-usb4` menu entry with `x1e-usb4=3` (955/1000 bytes; default remains `macos`).
  - Verified: `X1E_USB4=1` legacy build completes (`verify_fileset_layout: PASS`, 108 members, 13 native kexts); host tests `test_typec_dp`, `test_usb4_off/handback/lab/r3/r1` pass with both default and ASUS macro; deployed KC SHA-256 `d37d86bccd19e0e81b762071b1e0997daa992bd2ed91f507829df645513293f5`, ADT `f70b0113c12cc1ce7acaad94518de05af2750054ff2b2faa477a4a5a35b1749f`, addon `3a0b69d50ae15d6df7e642a446c9d801f34e6b7e89390186bc636ae271a6942b`; backup `build/esp-backup/full-ESP-20261223-105841`, `gpt-20261223-105841.bin`, `UniXNU-20261223-105841`. Default `macos` boot verified: `com.x1e.driver.Usb4` loaded, `X1EUsb4RawMask=0`/`AllowedMask=0`, `debug.x1e_usb4_status boot_mask=0x0`, GPU resets 0, display/SSH/Wi-Fi normal. Active `macos-usb4` entry and real USB4 NVMe/DP/Thunderbolt devices still need hardware validation.
- [x] **CDSP / NPU ASUS firmware-path adaptation (source only; runtime requires 26C60)**
  - NPU upstream commits (`5ccaedf`, `f1ea160`, `5057ceb`, `8c824cc`) were already in HEAD since `c0d3d98`; no newer upstream NPU commits after `c0d3d98`.
  - ASUS CDSP hardware matches: DT `remoteproc@32300000/glink-edge/fastrpc`, carveouts `cdsp@8b900000` and `q6-cdsp-dtb@8d900000`; `/lib/firmware/qcom/x1e80100/ASUSTeK/vivobook-s15/` contains `qccdsp8380.mbn` and `cdsp_dtbs.elf` (SHA-256 identical to Windows DriverStore), and Windows `CDSP/` contains `fastrpc_shell_unsigned_3` plus dependencies.
  - Adapted firmware/dsp paths to `X1E_FW_BOARD_SUBDIR` (`ASUSTeK/vivobook-s15`) in `X1ECdspPas.h`/`X1ECdspService.cpp`; `libcdsprpc.c`, `x1e_aned.mm`, `runtime.sh` accept ASUS dsp paths. CDSP host tests pass. `X1ECdspService.cpp` still checks the 26C60 kernel banner/IOSurfaceRoot offsets and build gating remains `DARWIN_VERSION == 27.3.0`; current macOS 27.2 `26B8125` cannot enable NPU without a 27.3/26C60 port, so it is not included in the current KC.
- [ ] **MTLBinaryArchive / renderbox precondition**: upstream NativeMetal main still returns `unsupported`; non-fatal after Weather texture fix.
- [ ] **Photos gallery visual validation**: logged in and launched `Photos` (PID 7120) on `26B8125` with no crash and no `nmv2` errors; only the visual thumbnail check remains manual.
- [ ] **Mission Control widget flicker / Liquid Glass residue**: requires manual gesture and visual verification.
- [ ] **App Store display/UI anomaly**: lacks screenshot/reproduction details.
- [ ] **Restored app-window login flash**: user chose to keep TAL restoration; not actionable without changing that choice.
- [ ] **GPU preemption timeout**: current Weather-bundle boot through 09:16 has `X1EGpuResets=0`, `X1EGpuPreempt mode=3 active=1 dead=0 tmo=0` (previous boot with old bundle had one self-recovered timeout; no recurrence).
- [x] **FaceTime launch/camera selection**: `open -a FaceTime` at 09:17 stays running (PID 7025), selects `x1e-ov02c10-front` via AVCaptureDALDevice, no crash report; actual Apple ID call/sign-in still requires interactive test.
- [ ] **Shutdown stall / Wi-Fi reconnect / IONVRAMController / EC-fan / external display hardware**: not yet root-caused or require hardware/manual validation; kernel-side changes need an Ubuntu rebuild + reboot. USB4 USB-C NVMe / DP / Thunderbolt hardware still needs a device test with the opt-in `macos-usb4` entry; NPU needs a macOS 27.3 (26C60) build plus ASUS CDSP firmware/dsp files.

## Verification commands

```bash
# On macOS:
/tmp/weather_depth_mips
log show --last 30s --style compact --info --debug --predicate 'process == "weather_depth_mips"'
```

## Rollback

- Previous GPU bundle/trustcache backups: `build/efi/kc-x1e.macho.trustcache.before-weather-depth-mips` (cdhash `c7b3bca9...`), `build/efi/kc-x1e.macho.trustcache.before-weather-rust` (same), `build/efi/kc-x1e.macho.trustcache.before-upstream-metal` (old `e3906cb0...`). ESP backups under `build/esp-backup/`.
