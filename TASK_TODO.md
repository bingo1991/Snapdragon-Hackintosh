# ASUS Vivobook S15 task TODO (updated 2026-12-23)

> 自验证优先：只把能在本机通过日志/探针/构建结果验证的修复列入执行项；需要用户登录桌面或上游未修复的项目单独标注为阻塞。

## Active / completed self-verifiable fixes

- [x] **Weather / VFX `Depth32Float_Stencil8` mip 纹理崩溃（GPU bundle）**
  - Root cause: `newTextureWithDescriptor:` rejected TILE6_3 depth/stencil mip pyramids (`tiled63_depth_mips_unsupported`), VFX then hit `TexturePool.swift:62 Fatal error: Unable to allocate render target`.
  - Fix: add `NativeMetal-x1e-weather-depth-mips.patch` (ObjC++ split D32F/S8 TILE6_3 mip layout + plane views + per-mip depth attachment; Rust FFI accepts sub-level D32F/S8 TILE6_3 views).
  - Build: Ubuntu `build-bundle-linux.py --photos-xr` now builds `native-metal-v2-ffi` from source for `arm64e-apple-darwin`; regenerated Photos patch is pinned to frontend SHA-256 `77510bcda14448f3c557326f7edcacb9fe80399c02d910f88646f695d4d2c08d`.
  - Deployed: Photos XR bundle cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`, binary SHA-256 `cecf488d1f0ffa00981ffd1b61a5d85f2c45c3e13476baf824d53e96582cc294`; trustcache SHA-256 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`; ESP backup `build/esp-backup/UniXNU-20261223-024718`; APFS cloneinfo repair backup `build/efi/apfs-backups/20261223-024718/`.
  - Probe: `tools/stage4-native-metal/probes/weather_depth_mips.mm` (16x16 D32S8 5-mip Private texture, per-mip render passes with combined depth+stencil attachments, D32F/X32S plane views).
  - Verification state: first probe run with cdhash `c7b3bca9050c42db7a17a31298d85eb41f9b6fec` passed texture creation, both plane views, and mip level 0 render pass; mip level 1 was blocked by Rust validation. Second build (`06095ac6...`) relaxes Rust validation and was deployed before the next reboot; probe rerun is pending host reachability.
- [x] **Photos XR frontend patch refresh**
  - Regenerated against new generated frontend; `build-bundle-linux.py --photos-xr` completed on Ubuntu with new bundle.
- [ ] **Weather launch verification on ASUS macOS**
  - Pending: run probe/launch Weather on macOS `26B8125` after login or headless probe at login window. `MTLBinaryArchive is unsupported` remains non-fatal per upstream main.

## Hold / blocked (not self-verifiable or upstream unfixed)

- [ ] **Weather location / CoreLocation**: upstream sqlsec issue #77 still has no fix (`@WifiFlow usableAps=0` -> `nofix`, `locationd` PAC crash); hold and monitor issue #77 / PR #70. Do not modify locationd/native Wi-Fi without a fix.
- [ ] **MTLBinaryArchive / renderbox precondition**: upstream NativeMetal main still returns `unsupported`; observe after Weather texture fix.
- [ ] **Photos gallery visual validation**: requires logged-in desktop; logs show active `nmv2` rendering, no crash.
- [ ] **Mission Control widget flicker / Liquid Glass residue**: requires manual gesture and visual verification.
- [ ] **App Store display/UI anomaly**: lacks screenshot/reproduction details.
- [ ] **Restored app-window login flash**: user chose to keep TAL restoration; not actionable without changing that choice.
- [ ] **GPU preemption timeout**: one self-recovered timeout observed at login (`X1EGpuResets=1`, `X1EGpuPreempt dead=1 tmo=1`); no recurrence, keep monitoring.
- [ ] **Shutdown stall / Wi-Fi reconnect / IONVRAMController / EC-fan / USB4-DP / FaceTime**: not yet root-caused or require hardware/manual validation.

## Verification commands

```bash
# On macOS:
/tmp/weather_depth_mips
log show --last 30s --style compact --info --debug --predicate 'process == "weather_depth_mips"'
```

## Rollback

- Previous GPU bundle/trustcache backups: `build/efi/kc-x1e.macho.trustcache.before-weather-depth-mips` (cdhash `c7b3bca9...`), `build/efi/kc-x1e.macho.trustcache.before-weather-rust` (same), `build/efi/kc-x1e.macho.trustcache.before-upstream-metal` (old `e3906cb0...`). ESP backups under `build/esp-backup/`.
