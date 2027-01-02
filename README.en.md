<p align="center">
  <img src="docs/assets/elite-circuit.webp" alt="Snapdragon X Elite" width="100%">
</p>

<h1 align="center">Snapdragon Hackintosh — ASUS Vivobook S 15</h1>

<p align="center">
  <b>Boot macOS 27.3.1 (26C91) directly on an ASUS Vivobook S 15, using Linux only and no Apple Silicon Mac</b><br>
  S5507QAD · X1E-78-100 · 32 GB · Adreno X1-85 · 2880×1620 OLED · no touchscreen · active cooling
</p>

<p align="center">
  <a href="README.md">简体中文</a> · <a href="README.zh-TW.md">繁體中文</a> · <b>English</b>
</p>

<p align="center">
  <a href="docs/en/install.md">Install guide</a> ·
  <a href="docs/en/asus-vivobook-s15.md">ASUS port and Linux-only workflow</a> ·
  <a href="docs/en/architecture.md">How it works</a> ·
  <a href="docs/en/benchmarks.md">Upstream Yoga reference data</a> ·
  <a href="docs/en/bringup-pitfalls.md">Upstream bring-up pitfalls</a>
</p>

---

> [!WARNING]
> This is experimental software provided as is. Changing partitions, the ESP or an offline APFS image can make a system unbootable or lose data. Only use a backed-up spare machine. This repository does not contain or distribute Apple system files, IPSW, KDK, Apple/Qualcomm/ASUS firmware or per-machine identity data.

## What this fork is

This is an ASUS Vivobook S 15 port of [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh). Upstream uses the Lenovo Yoga Slim 7x (83ED) as its verified baseline; this fork makes **ASUS Vivobook S 15 S5507QAD** the primary target while keeping Yoga as a regression reference.

Boot chain:

```text
Stock UEFI → UniXNU on the internal NVMe ESP → DarwinBoot → XNU (EL1) + ASUS native drivers → launchd → WindowServer → desktop
```

The primary workspace is p16 (186.3 GiB APFS 26C91), p17 (48.4 GiB) is retained for version-upgrade verification, p18 is iSC, and p19 is Ubuntu; p16 and p17 use independent APFS UUIDs. Existing Ubuntu, Windows and boot files are not migrated or rewritten, and scripts do not change `BootOrder` automatically.

## Core property: no Apple Silicon Mac required

The upstream guide depended on a Mac for system-disk creation and several userland builds. This fork replaces the Mac host with Linux:

1. Extract a self-supplied IPSW directly on Linux and assemble the APFS System/Data/Preboot, iSC and cryptex layout.
2. Build XNU, the Kernel Collection, UniXNU and DarwinBoot natively on the ASUS's aarch64 Ubuntu with DroidVM's Darwin toolchain.
3. Build the arm64/arm64e Metal plugin, audio HAL, Wi-Fi supplicant and camera userland on Linux, using link-only stubs and generated ad-hoc CodeDirectories where needed.
4. Inspect, write and repair unmounted APFS volumes offline with QEMU + `linux-apfs-rw`. The macOS target's own `codesign` is used only after boot to activate local extensions.
5. Validate the real ESP's UniXNU → DarwinBoot → KC/ADT/trustcache chain in QEMU before returning to real ASUS hardware.

The full Linux-only procedure, limits and local workflow are in [ASUS port and Linux-only workflow](docs/en/asus-vivobook-s15.md). All builds, deployment, log extraction and QEMU validation run on the ASUS's own Ubuntu installation.

## Dual-partition work model

- **p16 (186.3 GiB) is the only primary workspace**: routine builds, userland updates, offline writes and hardware regressions target p16, which may be upgraded in place to later 27.3.x releases.
- **p17 (48.4 GiB) is the upgrade-verification partition**: it preserves the verified 26C91 baseline. Automated deployment treats it as read-only; replace it only during an explicit upgrade-verification run after a full Linux-side container backup.
- **UUID and boot isolation**: p16 and p17 have distinct APFS container, System, Data and volume-group UUIDs. They share one KC/trustcache/GPU addon; the primary uses `.adt`, while the p17 verification entry uses `.adt.2` (`adt=2`).
- **Workflow**: change and validate p16 first. p17 confirms that the baseline still boots and acts as a comparison if p16 regresses. Normal KC builds default to p16's environment; the p17 environment is for verification or intentional upgrades only.
- **Automated contract check**: `tools/check-asus-dual-target.py` verifies menu order, `.adt`/`.adt.2` binding, disjoint UUID families and ADT-to-environment matching without printing UUID values.

## Current ASUS status

<p align="center">
  <img src=".images/info.png" alt="About This Mac and System Information on an ASUS Vivobook S 15 running macOS 27.3.1" width="100%">
</p>

<p align="center">
  <sub>ASUS Vivobook S 15 running macOS 27.3.1 26C91: the product name and Qualcomm CPU are visible; the compatibility Name field remains MacBook Pro for now.</sub>
</p>

Legend: **measured** = verified on ASUS hardware; **built/simulated** = compiled and host-tested but not yet verified on ASUS; **pending** = not yet tested; **not ported** = future work.

| Feature | Status | Notes |
| --- | :---: | --- |
| Oryon CPU, 12 cores in 3 clusters | Measured | Reaches macOS user space and WindowServer |
| Adreno X1-85 native GPU boot | Measured | Menu entry 3 (p16 primary workspace) reaches the desktop with Native Metal acceleration |
| 32 GB memory | Measured | System Information reports 32 GB |
| 2880×1620 OLED and display modes | Measured | Physical 2880×1620@120 panel; default 1440×810 exact 2× HiDPI (2880×1620 backing), plus 1600×900 (3200×1800 backing) and native 2880×1620 1×; 1920×1080, 2048×1152, and 2304×1296 are not exposed |
| Visible device/CPU branding | Measured | The About This Mac title and System Information Chip field show ASUS Vivobook S 15 / Qualcomm Snapdragon X Elite X1E-78-100; the compatibility model is the notch-free MacBookPro17,1 |
| Keyboard and basic pointer input | Measured | GENI I²C streaming fix makes the ASUS 0B05:4543 keyboard and pointer usable; touchpad gestures, Fn brightness/volume keys and keyboard backlight were manually verified normal (2026-12-21) |
| Internal NVMe APFS/iSC boot | Measured | p16 primary workspace (26C91), p17 upgrade-verification partition, p18 iSC/log ring and p19 Ubuntu; independent APFS UUIDs |
| TimeSync / clocksyncd | Measured | WindowServer/TimeSync initializes normally; after networking comes up, date, timezone and menu-bar time are correct. Persistent cold-boot hardware RTC storage is still pending |
| Wi-Fi (WCN7850) | Measured | Scans and associates with a 5 GHz network; an occasional first-boot `en0`/radio race can require a restart |
| Audio (2× WSA884x) | Measured | Single WSA bus, stereo and shared GPIO12 reset work; CoreAudio exposes default input/output devices (2 channels, 48 kHz), speakers are audible; WCD9385 MIC BIAS3 is driven and the internal DMIC boot self-test returned non-zero samples (`pk=577`, `nz=58367`) |
| OV02C10 front camera | Measured | Full CSID0 → IFE0 capture works; sensor HFLIP/VFLIP correct the 180° orientation. Real capture and the local preview work |
| Photos / Wallpaper settings | Measured | Photos Color XR and wallpaper changes work on macOS 27.3.1 `26C91` |
| USB-C×2, USB-A×2, TF controller | Partly measured | USB-C DP and USB4 Port 0/1 are verified; TF PTN3222/Genesys `1507:1889` enumeration remains unresolved and USB-A regression is pending |
| ASUS fan/EC telemetry | Measured | `X1EI2CHID` shares the 0x00B94000 GENI I²C bus and reads EC 0x76 fan1/fan2; both tachometers were valid on 26C91 |
| Privacy, Location and Screen Recording settings | Measured | After removing the erroneous `/usr/libexec/dasd` deny-entry, Privacy & Security opens directly and its permission panes can be managed |
| WorkBuddy, Weather and other apps | Needs regression | Photos and wallpaper now pass; remaining third-party/system apps need individual checks |
| Bluetooth (WCN7850) | Measured | With `x1e-bluetool` installed instead of stock `BlueTool`, the controller reports `State: On` with a valid address, `bluetoothd` opens `/dev/cu.BLTH`, and BLE/Classic discovery finds nearby devices |
| Sleep/wake (s2idle) | Verified | Lid and timer wake measured on 2026-12-22 (`count=35 aborts=0`); external USB/DP wake pending |
| External display (USB-C DP / HDMI) | USB-C measured; HDMI pending | USB-C DP verified at `3840×2160@60`; HDMI has not completed external-display validation |
| Apple Account / App Store sign-in | Measured | The signed local MobileActivation bridge (`x1e-absentd`) is in the default build; interactive Apple Account sign-in succeeded and Find My Mac was enabled locally on ASUS (2026-12-22). The bridge remains local-only, not a SEP bypass; App Store sign-in was also verified; SEP/OIC-backed attestation remains limited and possible App Store display/UI anomalies remain to investigate; iOS/iPadOS app launch remains limited by upstream FairPlay `-42004` (#19) |
| USB4 / Thunderbolt, Native Metal | Measured | ASUS enables SoC Port 0/1 by default (`0x3`); 26C91 verified two Thunderbolt/USB4 buses up to 40 Gb/s, while Adreno Native Metal and USB-C DP work on the p16 installation |

> [!NOTE]
> `radio request failed: -19` is logged when the system requests Wi‑Fi before `en0` has registered. The driver later reaches stage 4, and actual scanning and association are now verified; this line represents a first-boot race rather than a hardware failure.

## Quick start

1. Prepare the ASUS with aarch64 Ubuntu. All builds, deployment, log extraction and validation run on that local Ubuntu installation; no second Linux or Mac host is required.
2. Back up the GPT, ESP and boot entries. Never write firmware partitions and never copy a Yoga `config/machine.env`.
3. Put DroidVM, the macOS/iOS SDKs, KDK, your own IPSW and ASUS firmware in the local workspace; none of these are committed.
4. Generate a unique identity and select ASUS:

```bash
cp config/machine.env.example config/machine.env
tools/gen-identity.py --machine asus-vivobook-s15
tools/check-asus-env.sh
```

5. On Linux, build the system disk, bootloader and KC, build userland, and write the target APFS partitions offline. See the [install guide](docs/en/install.md) for commands.
6. Install only `EFI/UniXNU/` on the internal NVMe ESP and create/reuse the separate UniXNU entry; scripts do not change `BootOrder` automatically. The menu is Windows (default), Ubuntu, macOS 26C91 p16 primary, macOS 26C91 p17 verification, Exit, Restart.

## Repository layout

| Path | Contents |
| --- | --- |
| [docs/en/asus-vivobook-s15.md](docs/en/asus-vivobook-s15.md) | ASUS hardware differences, status, full Linux-only method, verification commands and local Ubuntu workflow |
| [config/unixnu-asus-vivobook-s15-nvme.toml](config/unixnu-asus-vivobook-s15-nvme.toml) | Internal-ESP ASUS menu (Windows default, Ubuntu, p16 primary, p17 verification) |
| [config/unixnu-asus-vivobook-s15.toml](config/unixnu-asus-vivobook-s15.toml) | ASUS standalone/recovery medium menu |
| [config/machine.env.example](config/machine.env.example) | Per-machine template; defaults to `asus-vivobook-s15` |
| [tools/stage1-kc/](tools/stage1-kc/) | Native X1E kexts and ASUS audio/camera/input/USB adaptations |
| [tools/qemu-apfs-*.sh](tools/) | Offline APFS read/write through QEMU on Linux |
| [tools/apfs-repair-cloneinfo.py](tools/apfs-repair-cloneinfo.py) | Repairs the Data volume `cloneinfo_xid` after offline writes |
| [tools/build-xnucpu-metal-linux.py](tools/build-xnucpu-metal-linux.py) | Builds the arm64 and arm64e slices of `XnuCpuMetal.bundle` on Linux |
| [tools/stage4-native-metal/build-bundle-linux.py](tools/stage4-native-metal/build-bundle-linux.py) | Rebuilds the Metal frontend on Linux and optionally enables Photos Color XR |
| [tools/stage4-native-metal/link-bundle-linux.py](tools/stage4-native-metal/link-bundle-linux.py) | Links and signs the native Adreno Metal plugin on Linux with cctools |
| [patches/](patches/) | XNU, driver and GPU patches |

## Contributing and upstream reference

Label every claim as measured on ASUS, host-simulated, upstream reference or inferred, and include the boot entry, hashes and recovery path. GPU/display changes must say whether the known-good boot layout is preserved. Keep all three language versions in sync.

Historical Yoga Slim 7x scores and optimization records remain in [benchmarks](docs/en/benchmarks.md) as upstream reference only; they are not ASUS Vivobook S 15 measurements.

## Lenovo upstream sync

This branch includes upstream updates through `c0d3d98`: the SnapI2CHID lock-order fix, Photos XR/EDR and Metal submission-ordering fixes, experimental Hexagon NPU/CDSP work with [trilingual NPU documentation](docs/en/npu.md), and the optional on-demand Dynamic Island tool; it also brings the optional 3-port USB4/Thunderbolt 4 driver (`X1E_USB4=1`, boot arg `x1e-usb4=7`), the rounded-corners tool, and Metal AIR compiler-pool/disk-pack-cache/A740 blit changes. The ASUS kernel KC was boot-verified on hardware (SHA-256 `a266af62e630f558046d726c4768f0f3dff123a12ed693c97d45c829885ae1b0`; the current ASUS build with the internal DMIC fix is `b38aaee9b7ecc67fd1478f1015074dc1eb3b37123cecf481461aa628e4bc171f`). USB4 remains unvalidated on ASUS. The new upstream Metal frontend features were rebuilt into the ASUS GPU bundle from merged NativeMetal/Mesa sources (Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`) and loaded by WindowServer on `26B8125`; logged-in Photos/UI validation and ASUS benchmarks remain pending. Yoga measurements for Dynamic Island and NPU do not count as ASUS verification and still require separate on-device testing. Because this fork already uses patch numbers `0043`–`0046`, the upstream `dev-no-assertions` patch is renumbered to `0047-x1e-dev-no-assertions.patch`.

On 2026-12-30 the fork synced again to upstream `287888c` (73 commits from `fb2a5dc`) on `sync/upstream-287888c`: ASUS Wi-Fi, DWC3/USB4 and ADT adaptations are retained, while Metal userspace fixes, runtime CPU topology/ADT validation, battery policy, USB4 late enumeration/P0 orientation, xHCI receive policy and `tools/update.py` are merged. `build-bundle-linux.py` now exports a clean NativeMetal `f884d7e` tree into the build directory and applies the full v59/compat/fix-*/weather stack there; Mesa receives any missing ir3/loop-fmad patch and is rebuilt when changed. The new frontend SHA-256 is `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db`, and the Photos patch was rebuilt against it and clean-apply verified. `0026` and `dev-no-assertions` remain disabled, and `series` now includes upstream `0046-x1e-reboot-watchdog-intent.patch`. These are source-merge and host-test results; rebuilding the KC/GPU bundle and boot regression on ASUS are still pending. Upstream unmerged `fix/panic-wait-and-user-pac` and `fix/gpu-firmware-required` remain out of scope for now.

## Original repository and credits

This repository is forked from [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh), whose owner is [@sqlsec](https://github.com/sqlsec). Thanks to the original author and upstream contributors for the Snapdragon X Elite macOS boot, driver and Linux-build foundation.

The source tree, build scripts, documentation and default configuration in this fork target **ASUS Vivobook S 15 S5507QAD** and preserve the Linux-only workflow. Lenovo Yoga Slim 7x remains an upstream reference and regression baseline only.

This work also builds on UniXNU, DarwinBoot, Snapintosh, macOS-DroidVM, xnulinux, NativeMetal, Mesa and Apple's open-source XNU. See [NOTICE](NOTICE) and [tools/fetch-refs.sh](tools/fetch-refs.sh).

Original code is released under the [MIT License](LICENSE); third-party files retain their MIT, BSD, APSL or GPL terms. This repository contains no Apple, Qualcomm or ASUS binaries.
