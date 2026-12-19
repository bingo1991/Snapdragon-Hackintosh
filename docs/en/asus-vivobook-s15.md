# ASUS Vivobook S 15 port and Linux-only workflow

[简体中文](../zh-CN/asus-vivobook-s15.md) · [繁體中文](../zh-TW/asus-vivobook-s15.md) · **English**

Status date: 2026-12-19. Target: **ASUS Vivobook S 15 S5507QAD / X1E-78-100 / 32 GB / 2880×1620 OLED / no touchscreen / active cooling**.

The core optimization of this fork is that **neither system-disk construction nor userland builds require an extra Apple Silicon Mac**. “Measured” below means verified on ASUS or its Linux host; “built/simulated” means compiled or host-tested but not yet confirmed on ASUS hardware.

## 1. Current status

<p align="center">
  <img src="../../.images/info.png" alt="About This Mac and System Information on an ASUS Vivobook S 15 running macOS 27" width="100%">
</p>

<p align="center">
  <sub>ASUS Vivobook S 15 running macOS 27: the product name and Qualcomm CPU are visible; the compatibility Name field remains MacBook Pro for now.</sub>
</p>

| Item | Evidence | Result |
| --- | :---: | --- |
| GPU Native reaches desktop | ASUS measured | Default entry 1 reaches the desktop with graphics acceleration |
| 32 GB memory | ASUS measured | System Information reports 32 GB |
| 2880×1620 OLED and display modes | ASUS measured | Physical 2880×1620@120 panel; default 1600×900 HiDPI (3200×1800 backing, 60 fps cadence), plus native 1440×810@120 and 1366×768/1280×720/1152×648/1024×576; 1920×1080, 2K and 4K modes were removed |
| Visible device/CPU branding | ASUS measured | The About This Mac title and System Information Chip field show ASUS Vivobook S 15 / Qualcomm Snapdragon X Elite X1E-78-100; the compatibility model is the notch-free MacBookPro17,1 |
| Internal NVMe p19/p20 boot | ASUS measured | p19 APFS root and p20 iSC; p1–p18 untouched |
| Keyboard and pointer | ASUS measured | GENI I²C streaming fix makes basic keyboard and pointer input usable; Fn/media keys, brightness/volume and keyboard backlight remain broken |
| TimeSync / clocksyncd | ASUS measured | WindowServer/TimeSync initializes normally; once networking is up, date, timezone and menu-bar time are correct. Persistent cold-boot hardware RTC time is not wired yet |
| Wi-Fi | ASUS measured | Scans and associates with a 5 GHz network; an occasional first-boot `en0`/radio race requires a restart |
| Audio | ASUS measured | The one-WSA-bus, 2× WSA884x, GPIO12 reset and stereo path works; CoreAudio exposes default input/output devices (2 channels, 48 kHz), speakers are audible and the DMIC self-test passes |
| Camera | ASUS measured | The OV02C10 → CSIPHY4 → CSID0 → IFE0 path captures frames on hardware; sensor HFLIP/VFLIP correct the 180° orientation and local preview is upright |
| Photos / Wallpaper settings | ASUS measured | The upstream Photos Color XR compatibility layer was rebuilt on Linux for the ASUS path; Photos browsing and wallpaper changes pass on macOS 27.2 `26B8125` |
| USB-C×2 / USB-A×2 / TF | Built | ASUS DWC3 topology implemented; full peripheral regression incomplete |
| ASUS fan/EC | Not ported | Yoga EC access disabled; ASUS fan has not been read |
| Privacy, Location and Screen Recording settings | ASUS measured | After removing the erroneous `/usr/libexec/dasd` deny-entry, Privacy & Security opens directly and its permission panes can be managed |
| Apple Account local activation service and sign-in | ASUS measured | Stock `mobileactivationd` traps after its SEP BootPolicy/OIC lookup. A separately ad-hoc signed `arm64e` local bridge now serves the job. launchd keeps it running without crashes, its log records `listener ready` and `getUCRTDEPEnrollmentState -> local Unenrolled`, and Apple Account sign-in in System Settings succeeded on hardware on 2026-12-19. The bridge only answers local state queries; account authentication still uses Apple's normal server path |
| WorkBuddy, Weather and other apps | Partly addressed | Photos and wallpapers now pass; remaining third-party/system apps still need regression |
| Bluetooth, sleep/wake, external display | Pending | Outside the currently verified main path |

> [!NOTE]
> `radio request failed: -19` is the startup race when the system requests radio-on before `en0` has registered. The driver later prints `radio on applied` and reaches stage 4; it is not evidence of failed Wi‑Fi hardware.

The key 2026-12-19 boot fix: `timesync_local=0` allowed `IOTimeSyncClockManager` to register, but the `MacBookPro17,1` target type `J293` is mapped by Apple's `IOgPTPPlugin` to the absent `PMU tdev7` HID temperature sensor, which made `IOTimeSyncgPTPManager::start` abort. Clearing that platform-specific `TemperatureSensor` map during KC assembly makes gPTP/clocksyncd register and reaches the desktop; once networking is up, macOS corrects the date, timezone and menu-bar time. The current `ArmDTPlatform` still uses a fixed startup seed; persistent cold-boot reads from PMK8350 RTC/UEFI `RTCInfo` remain pending.

Apple Account local-blocker analysis: the first desktop crash report showed that the original bridge was a plain `arm64` executable, while macOS 27's Foundation exists only in the `arm64e` dyld shared cache. The Linux build switched to cctools ld with TAPI link stubs and produced a true `arm64e` image, but the next hardware run was still rejected by dyld. The signer had read the wrong `LC_SEGMENT_64` fields and written `__LINKEDIT vmsize` as `0x100000001` (about 4 GiB), preventing shared-cache mapping. Fixing the `vmsize/fileoff/filesize` offsets and adding layout validation produced a normal `__LINKEDIT vmsize 0x4000`. The XPC method encodings and response keys were also checked against the arm64e slice of the stock daemon in p19, correcting `ActivationState`. On hardware, the final `mobileactivationd` launchd job started once and stayed `state=running / never exited`; the bridge log records `listener ready` and `getUCRTDEPEnrollmentState -> local Unenrolled`, and Apple Account sign-in succeeded in System Settings.

Intermittent boot-stall diagnosis: a failed log stopped at `[x1e-gpu] cmd-db ... VALID` before `NativeAdrenoGpuPublished`, while `IOResources` stayed not Matched with ConfigRunning/Busy set. Consequently `X1ENVMeBlock`'s `waitForMatchingService(resourceMatching("IOBSD"))` never received its notification and APFS root mounting did not begin. `X1EAdrenoProbe::start()` had been running the entire GPU bring-up synchronously inside the `IOResources` matching context. The final fix moves GPU probe/bring-up to a dedicated kernel thread so `start()` returns immediately, while NVMe retains the full IOResources/IOBSD match barrier instead of publishing early. `patches/xnu-x1e/0048-x1e-iokit-ioresources-start-trace.patch` additionally records each IOResources child's `start begin/end`; repeated desktop and Apple Account login boots then passed on hardware.

## 2. Hardware differences from upstream Yoga

| Subsystem | ASUS S5507QAD | Upstream Yoga Slim 7x |
| --- | --- | --- |
| Panel | 2880×1620, 340×190 mm, no notch or touch; 1600×900 default HiDPI and native 1440×810 are verified | 2944×1840, 90 Hz, touch and notch |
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
- `tools/stage4-native-metal/build-bundle-linux.py`: rebuilds `NativeAdrenoMetalV2` from the verified v59 frontend snapshot. With `--photos-xr`, it applies the upstream Photos Color XR patch adapted to the ASUS `&BGA/&RhA` surface path and enables XR surfaces for system Photos and WindowServer on `26B8125`/`26C60`.
- `tools/stage4-native-metal/link-bundle-linux.py`: links `NativeAdrenoMetalV2.bundle` with cctools, Mesa static libraries and exact symbol stubs, then refreshes the ad-hoc CodeDirectory.
- `tools/add-gpu-bundle-trustcache.py`: adds every Mach-O slice CDHash as a local module in the KC trustcache.

### Audio, Wi-Fi and camera

- **Upstream sync baseline**: `sqlsec/Snapdragon-Hackintosh` at `5057ceb`. This fork directly carries its HID lock-order fix, Metal frontend submission/callback fixes, Adreno CP fix, and battery/SMC scripts. Audio, display and camera keep the upstream implementations while isolating ASUS hardware differences behind the machine macro instead of maintaining a separate protocol stack.
- **Adapted for ASUS and included in the KC**: `X1ECamera` uses OV02C10, CSIPHY4, the full CSID0→IFE0 path and one 2.8 V supply rail, with the Yoga shutter/LED assumptions removed. The ASUS module is rotated 180° relative to the Yoga reference, so the driver enables HFLIP and VFLIP in the sensor (`XWin=2/YWin=2/0x3820=0xB0`); preview, CMIO and AVFoundation therefore share the correct orientation without changing the Bayer phase. The host test passes `30/30` for both Yoga and ASUS configurations. The camera is the final native fileset; deterministic slots choose its address and no historical address equality is required. The default GPU entry enables `x1e-camera=3`; the CPU fallback leaves the camera disabled as a safe recovery path.
- **Portable Photos/wallpaper compatibility**: the upstream Photos Color XR patch is adapted to the current ASUS frontend and rebuilt on Linux as a separate GPU bundle. The restricted XR path is enabled for current `26B8125` and upstream `26C60`; other OS builds automatically keep the original path.
- **Deferred upstream work**: Hexagon NPU/CDSP is enabled only by the upstream `26C60`/27.3 build and does not apply to the current `26B8125`. The experimental 26C60 kernel profile and Yoga-panel-only Dynamic Island/90 Hz code remain deferred. Upstream `0047-dev-no-assertions` stalled after launchd twice on ASUS and stays disabled by default; the patch remains in-tree for an isolated retest.
- `tools/stage5-wifi/build-supplicant-macos.sh` cross-builds macOS arm64 `wpa_supplicant` on Linux and packages its offline installer.
- `tools/stage1-kc/native-audio/hal/build-hal-linux.sh` builds a universal `arm64 + arm64e` `X1EAudio.driver` with an ad-hoc CodeDirectory containing the `Info.plist`/`CodeResources` special slots.
- `tools/stage5-camera/build-macos.sh` and `cmio/build.sh` cross-build camera tools, viewer and CMIO extension on Linux.
- The target's built-in `codesign` only signs/activates local extensions; no second Mac is required.

The Linux HAL builder now emits the `arm64e` slice and follows XNU's exact tail-page rule: like Apple's `codesign`, the final page hashes only the bytes within `codeLimit` and never zero-pads first. Hardware testing confirmed speaker audio, local camera capture and the 180° orientation correction; Photos and wallpaper changes also pass on `26B8125`.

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

### Reproducibility

Repository source, documentation, commit history and redacted log summaries are the reproducible authority. Each machine generates its own `config/machine.env` locally; never publish passwords, private keys, IPs, `machine.env`, firmware or IPSW.

## Next priorities

1. Fix Fn/media keys, brightness, volume and keyboard-backlight controls.
2. Complete BLE, sleep/wake, USB-C×2, USB-A×2, TF and fan/EC regression, and establish ASUS-specific performance and smoothness baselines.
3. Wire PMK8350 RTC/UEFI `RTCInfo` for persistent hardware time without networking.
4. Continue investigating remaining WorkBuddy/Weather launch issues and finish a Photo Booth/FaceTime CMIO regression.
5. **USB-C DP 4K output (TODO, not implemented yet)**, in this order:
   - **Stage 1: 4K60 mirror output.** Target a real `3840×2160@60` output instead of the current `1920×1080` fallback. The EDID advertises the mode and the HBR2 4-lane link has enough bandwidth. This requires removing the software `2560×1840` caps in `desktopMirrorFits()` and `dp0MirrorCtl()`, enabling wide bus, dual fetch and LM2+LM3 split/merge, and allowing the internal `2880×1620` framebuffer to scale to `3840×2160`. Also fix the current `2880×1615` versus active `2880×1620` source-height mismatch. This stage produces a full 4K60 signal, but the image is still upscaled from the internal framebuffer and is not true 4K rendering detail.
   - **Stage 2: true 4K rendering.** Make WindowServer/IOMFB allocate and render a `3840×2160` surface, output it 1:1 over DP, and let the DPU downscale it for the internal 2880×1620 panel. This needs separate validation of GPU/DPU bandwidth, QSEED3 scaling, MDP/INTF timing, refresh pacing and underrun counters.
   - **An independent extended display is a separate project.** The generic external path is a mirror; only the specific CYS portable monitor enables a second IOMFB head. Supporting a 4K monitor as a separate extended desktop requires generalizing that currently fixed `2560×1600` second head to 4K and validating its own framebuffer, HPD, cursor, display arrangement and reboot recovery.
   - **Do not target 4K120 yet.** With the current HBR2 4-lane path and no DSC, stable 4K60 is the practical boundary; 4K120 requires a separate DSC or higher-link-capability evaluation.
   - Acceptance must cover full uncropped desktop, stable 60 Hz, no DPU underrun/SMMU fault, no HPD reconnect loop, no regression to the default 1440×810 and 1600×900 internal modes, and recovery after USB-C replug and cold boot.
