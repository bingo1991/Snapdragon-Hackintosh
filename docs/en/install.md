# Install guide — ASUS Vivobook S 15, Linux only

[简体中文](../zh-CN/install.md) · [繁體中文](../zh-TW/install.md) · **English**

This guide targets the **ASUS Vivobook S 15 S5507QAD** (X1E-78-100, 32 GB, 2880×1620 OLED, no touchscreen, active cooling). Everything from IPSW extraction and system-disk assembly through bootloader/native-driver builds, offline APFS writes and hardware validation runs on Linux; **no second Apple Silicon Mac is required**.

The Lenovo Yoga Slim 7x remains an upstream reference and regression baseline, not this guide's default target. See the [ASUS port and Linux-only workflow](asus-vivobook-s15.md) for hardware differences, evidence levels and the local ASUS workflow.

> [!WARNING]
> - Only experiment on a backed-up spare machine. GPT, ESP or offline APFS changes can make a system unbootable or lose data.
> - Never write firmware partitions, move/overwrite existing Windows or Ubuntu partitions, or write outside the whitelist.
> - Repository policy is a one-shot `BootNext`; do not rewrite `BootOrder` for testing. Preserve the Ubuntu and Windows boot entries.
> - This project does not distribute IPSW, KDK, Apple files or Qualcomm/ASUS firmware. Supply and use them locally.

## 1. Environment and partitions

### Hardware and OS

- ASUS Vivobook S 15 S5507QAD, X1E-78-100, 32 GB.
- Build/maintenance host: the ASUS's own aarch64 Ubuntu; native builds, deployment, log extraction and QEMU validation all run locally.
- Allocate at least 100 GiB to the macOS APFS partition and 2 GiB to iSC. The examples below add `p19` (APFS) and `p20` (iSC); **never touch p1–p18**.
- Keep roughly 60–100 GiB of temporary space for the IPSW, extracted components, APFS images and build output. Do not keep multiple extracted copies on a tight disk.

### Firmware

Firmware is read locally and never committed:

```text
<FWDIR>/qcom/gen70500_gmu.bin
<FWDIR>/qcom/gen70500_sqe.fw
<FWDIR>/qcom/x1e80100/ASUSTeK/vivobook-s15/qcdxkmsuc8380.mbn
<FWDIR>/qcom/x1e80100/ASUSTeK/vivobook-s15/...
<FWDIR>/ath12k/WCN7850/hw2.0/...
<FWDIR>/qca/...
```

Use `/lib/firmware` or set `X1E_FW_ROOT=<path>`. The ASUS board directory must be `ASUSTeK/vivobook-s15`.

## 2. Backup

First confirm both Ubuntu and Windows boot normally, then back up the GPT, ESP and UEFI entries:

```bash
sudo tools/backup-boot.sh
sudo sgdisk --backup=gpt-before.bin /dev/nvme0n1
efibootmgr -v > efibootmgr-before.txt
```

Copy the backup off the laptop. Replace `/dev/nvme0n1` and the partition numbers only with values you have verified.

## 3. Linux workspace and dependencies

Keep the repositories as siblings; scripts auto-discover the adjacent DVM:

```text
<WORKSPACE>/
  Snapdragon-Hackintosh/
  xnulinux-dvm/
  deps/firmware/
```

Install Linux dependencies:

```bash
sudo apt-get install \
  clang-21 lld-21 llvm-21 llvm-21-tools \
  cmake ninja-build python3 git make patch \
  gptfdisk efibootmgr rsync zstd busybox \
  qemu-system-arm qemu-system-common \
  unifdef tcsh pax pkg-config libuuid1 uuid-dev
```

Prepare DroidVM, the macOS/iOS SDKs, KDK and the complete Linux v7.3.8 source tree. DVM can fetch pinned SDK/KDK versions, or you can place verified files in its cache; none are committed. The reference combination is macOS 27.2 components + KDK 26.5.2 (25F84) and the MacOSX26.1 SDK. If versions change, re-check DVM inputs, KC and trustcache together.

```bash
git clone https://github.com/Droid-VM/macOS-DroidVM.git "$WORKSPACE/xnulinux-dvm"
cd "$WORKSPACE/xnulinux-dvm"
python3 scripts/setup-env.py toolchain
python3 scripts/setup-env.py x12377
python3 scripts/setup-env.py sources
```

On the aarch64 ASUS host, build native `toolchains/linux-aarch64/` from the DVM `cctools-port-linux` and `bootstrap_cmds-linux` sources. `tools/check-asus-env.sh` verifies the local Darwin linker.

## 4. Prepare Apple inputs from IPSW

Download a matching UniversalMac IPSW and place it under `deps/ipsw/`. Run DVM's input stage to verify against Apple's manifest, decrypt and extract the required members:

```bash
cd "$WORKSPACE/xnulinux-dvm"
python3 scripts/product.py inputs
```

Typical `artifacts/27.2/` outputs:

- `os.raw`: original OS APFS container from the IPSW;
- `dec/*.dmg`: decrypted `Cryptex1,SystemOS`;
- `app-cryptex/*.dmg`: `Cryptex1,AppOS`;
- `root_hash/`: matching root hashes;
- `kernelcache.release.vma2`, `out/kc/kc27.bin`, and other kernel inputs.

Generate the project trustcache:

```bash
cd "$WORKSPACE/Snapdragon-Hackintosh"
tools/build-trustcache.py --ipsw "$WORKSPACE/deps/ipsw/<your>.ipsw"
```

## 5. Generate the ASUS configuration

```bash
cp config/machine.env.example config/machine.env
tools/gen-identity.py --machine asus-vivobook-s15
```

Ensure `config/machine.env` contains a unique serial/MLB/ECID/MAC prefix, `X1E_MACHINE=asus-vivobook-s15`, APFS volume UUIDs, the NVMe safe range and log-ring LBA. **Never commit or share `config/machine.env`.**

After partitioning and writing APFS/iSC, run:

```bash
sudo tools/detect-disk-layout.py /dev/nvme0n1 --write
```

It fills `X1E_NVME_SAFE_FIRST`, `X1E_NVME_SAFE_LAST`, `X1E_NVME_LOG_RING_LBA` and the APFS container UUID. The NVMe driver permits writes only inside those two Apple partitions and the computed safe range; everything else must stay read-only.

## 6. Build the system disk on Linux

This replaces the upstream `tart` and Apple Installer steps. See [the system-disk section of the ASUS guide](asus-vivobook-s15.md#linux-only-system-disk-construction) for every detail and check.

### 6.1 Main APFS container

Grow `os.raw` to 55 GiB and add `Data`, `Preboot`, `VM` and `Update` after the `System` volume:

```bash
cd "$WORKSPACE"
cp --sparse=always xnulinux-dvm/artifacts/27.2/os.raw deps/work/main.apfs
truncate -s 55G deps/work/main.apfs
python3 xnulinux-dvm/scripts/apfs-add-volumes.py add deps/work/main.apfs \
  --grow-to $((55 * 1024 * 1024 * 1024)) --group-with 0 \
  Data:D Preboot:B VM:V Update:E
```

Copy `System/Library/Templates/Data/` from the System volume to `Data`, preserving numeric owners. Mount only one volume at a time with `linux-apfs-rw`; simultaneous mounts crashed the host kernel during bring-up.

The final layout measured as bootable on ASUS is:

- merge decrypted `Cryptex1,SystemOS` into `System` so `/System/Library/dyld/` exists before ignition;
- point `Preboot/Cryptexes/OS` to `/`;
- place `Cryptex1,AppOS` in `Preboot/Cryptexes/App`;
- create `Preboot/com.apple.security.cryptexd/Cryptexes`;
- disable the old `Preboot/<BOOT_UUID>/cryptex1` path.

The earlier layout with only `Preboot/<BOOT_UUID>/cryptex1/current/os.dmg` failed on ASUS with `ignition boot failed: 19` because the dyld shared cache was absent. Do not revert to it.

### 6.2 iSC container

Create a 1.5 GiB container, fix the xART role, then add the other two volumes:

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

`apfsck` must return 0. Use a 2 GiB GPT iSC partition: the first 1536 MiB hold this container and the tail reserves space for the kernel log ring.

### 6.3 Partitioning and writing

Create two adjacent partitions only in new free space:

```bash
sudo sgdisk -n 0:0:+253G -t 0:7C3457EF-0000-11AA-AA11-00306543ECAC -c 0:"macOS" /dev/nvme0n1
sudo sgdisk -n 0:0:+2G   -t 0:69646961-6700-11AA-AA11-00306543ECAC -c 0:"iSC" /dev/nvme0n1
```

Re-check `lsblk`, `sgdisk -p` and the backup before writing the two containers into **only those new partitions**. Prefer `bs=16M iflag=fullblock oflag=direct conv=fsync`; alternatively edit a sparse image with the QEMU tools and write it in whole blocks. Never write the APFS image over Ubuntu/Windows or the ESP.

## 7. Build UniXNU, DarwinBoot and the KC

```bash
cd "$WORKSPACE/Snapdragon-Hackintosh"
export DVM_DIR="$WORKSPACE/xnulinux-dvm"
export X1E_FW_ROOT="$WORKSPACE/deps/firmware"
export X1E_CAMERA_LINUX="$WORKSPACE/linux-v7.3.8"

tools/fetch-refs.sh
tools/build-unixnu-efi.sh
tools/stage1-kernel/prepare-tree.sh
tools/stage5-wifi/prepare-ath12k.sh
export X1E_MACHINE=asus-vivobook-s15
tools/stage1-kc/build-kc-x1e.sh
```

- `X1E_CAMERA_LINUX` is read only for ASUS device-tree and register specifications; no Linux driver code is copied into Darwin.
- On the local aarch64 ASUS Ubuntu host, `build-kc-x1e.sh` uses the native `linux-aarch64` toolchain.
- Outputs include `kc-x1e.macho`, `.adt`, `.trustcache`, `.gpuaddon`, `UniXNU.efi` and `DarwinBoot.efi`.
- The build automatically runs `verify_fileset_layout.py` to check fileset containment/overlap, prelink metadata, `kmod_info`, and chained fixups. Do not preserve a historical address with NOPs, padding arrays, or log-string lengths; keep the previous bootable KC only as a rollback backup.

## 8. Build userland on Linux and install offline

### GPU

```bash
tools/build-xnucpu-metal-linux.py
python3 tools/stage4-native-metal/build-bundle-linux.py --photos-xr
sudo tools/qemu-apfs-gpu-install.sh \
  --image /dev/nvme0n1p19 \
  --bundle deps/native-metal/build-bundle-photos-xr/NativeAdrenoMetalV2.bundle
python3 tools/add-gpu-bundle-trustcache.py \
  --bundle deps/native-metal/build-bundle-photos-xr/NativeAdrenoMetalV2.bundle \
  --original build/efi/kc-x1e.macho.trustcache \
  --output build/efi/kc-x1e.macho.trustcache.new
sudo tools/apfs-repair-cloneinfo.py /dev/nvme0n1p19 --repair
```

`build-bundle-linux.py` exports a clean NativeMetal `f884d7e` tree into the build directory and applies the full v59/compat/fix-*/weather stack, then regenerates the AIR/PM4/frontend sources, rebuilds the arm64e `native-metal-v2-ffi` Rust archive via `deps/native-metal/tooling` cargo + `llvm-objcopy` PAC renames, and compiles the C/C++/ObjC++ units with Linux clang. Mesa receives any missing ir3/loop-fmad patch and its static archives are rebuilt with ninja when changed. With `--photos-xr`, it applies the regenerated Photos Color XR patch adapted for the ASUS `&BGA/&RhA` surface path; the patch is pinned to the generated frontend SHA-256 `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db` and fails closed on an unexpected input. This mode is enabled only for system Photos and WindowServer on macOS 27.2 build `26B8125` and macOS 27.3 build `26C60`; other systems keep the original path. The 2026-12-23 ASUS Weather depth-mip build produced Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab` (binary SHA-256 `cecf488d1f0ffa00981ffd1b61a5d85f2c45c3e13476baf824d53e96582cc294`) and trustcache SHA-256 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`; the prior frontend build was loaded by WindowServer at boot with zero GPU resets, while the Weather build's probe/launch validation was pending after the host became unreachable.

Before installation, back up the old plugin on the target macOS Data volume (p16 primary) and `build/efi/kc-x1e.macho.trustcache`. Verify that `.trustcache.new` retains every old module and adds only the new plugin CDHash, then promote it to `build/efi/kc-x1e.macho.trustcache` and deploy the ESP. Do not leave old plugin backups on the ESP. `NativeAdrenoMetalV2.bundle` goes into `/Library/GPUBundles/` on the primary Data volume; keep `XnuCpuMetal.bundle` as the GPU-boot and diagnostic dependency.

```bash
# Run only after reviewing the module count and CDHash
cp -f build/efi/kc-x1e.macho.trustcache.new build/efi/kc-x1e.macho.trustcache
sudo install -m 0644 build/efi/kc-x1e.macho.trustcache \
  /boot/efi/EFI/UniXNU/Payloads/kc-x1e.macho.trustcache
```

### Audio HAL

```bash
bash tools/stage1-kc/native-audio/hal/build-hal-linux.sh
sudo tools/qemu-apfs-install-files.py \
  --image /dev/nvme0n1p19 \
  --file build/stage5-audio/X1EAudio.driver/Contents/Info.plist=/Library/Audio/Plug-Ins/HAL/X1EAudio.driver/Contents/Info.plist:0644 \
  --file build/stage5-audio/X1EAudio.driver/Contents/MacOS/X1EAudio=/Library/Audio/Plug-Ins/HAL/X1EAudio.driver/Contents/MacOS/X1EAudio:0755
```

The Linux builder now emits a universal `arm64 + arm64e` HAL and hashes only the bytes inside `codeLimit` on the final partial page, matching XNU. Hardware testing confirms the ADSP/WSA self-tests, CoreAudio default input/output devices and speaker output.

### Wi-Fi and camera

The Wi-Fi supplicant is built into the KC addon and installed offline on p19. Camera userland cross-compiles on Linux:

```bash
bash tools/stage5-camera/build-macos.sh
bash tools/stage5-camera/cmio/build.sh
```

The system extension must be locally signed and approved inside macOS. `tools/macos/x1e-camera-setup.sh` uses only the target's built-in `codesign`; no second Mac is involved.

### Repair after offline writes

Writing the Data volume through QEMU + `linux-apfs-rw` can leave a stale `cloneinfo_xid`. After every offline p19 write and before booting macOS:

```bash
sudo tools/apfs-repair-cloneinfo.py /dev/nvme0n1p19 --repair
```

## 9. Deploy the ESP and boot

The internal NVMe ESP uses the ASUS menu that also chainloads Ubuntu and Windows:

```bash
sudo tools/install-nvme-esp.sh
```

The script backs up the previous `EFI/UniXNU/`, verifies SHA-256 and preserves existing boot entries and `BootOrder`. It only creates/reuses a separate UniXNU entry; use a one-shot `BootNext` for testing:

```bash
sudo efibootmgr --bootnext <four-digit UniXNU entry>
```

On reboot:

1. Entry 1, **Windows Boot Manager**, is the default selection.
2. Entry 2, **Ubuntu Linux**, chainloads its existing ESP bootloader.
3. Entry 3, **macOS 27.3.1 26C91 (p16 primary, native GPU, USB4/TB4)**, is the hardware-verified primary workspace; the ASUS board default enables USB4 Port 0/1.
4. Entry 4, **macOS 27.3.1 26C91 (p17 verification, native GPU, USB4/TB4)**, preserves the original p17 27.3.1 container with a separate `.adt.2` for upgrade comparisons.
5. Entries 5 and 6 exit to the firmware boot menu and restart; the internal menu no longer carries a CPU-rendered fallback.

If a new KC does not reach the desktop, restore the last known-good KC/ADT/trustcache from Linux instead of repeatedly writing other partitions.

## 10. Verify after reaching macOS

### Boot log

Force power off, return to Ubuntu and read the 512 KiB kernel-log ring at the end of p18 iSC:

```bash
sudo tools/fetch-xnu-log.sh
```

Logs may contain serial numbers, UUIDs or MAC addresses; redact them before sharing.

### Wi-Fi

```bash
sysctl -n debug.x1e_wifi_status
sudo launchctl print system/org.x1e.wifi.supplicant
/sbin/ifconfig en0
```

`radio request failed: -19` occurs before `en0` registration and is not the final Wi-Fi verdict. Verify scan results, association, DHCP and reconnect after reboot.

### Audio

`x1e-audio=1` leaves the engine dormant. Run it manually in the desktop:

```bash
sudo /usr/local/libexec/x1e-audio-bringup.sh
sysctl -n debug.x1e_audio_status
system_profiler SPAudioDataType
```

The code targets ASUS's single WSA bus, two WSA884x speakers, shared GPIO12 reset and two-channel output. Hardware testing confirms CoreAudio default input/output devices (2 channels, 48 kHz), audible speaker output and, after the 2026-12-23 WCD9385 MIC BIAS3 fix, non-zero internal DMIC capture (boot self-test `pk=577, nz=58367`; live probe `pk=345, nz=56372`).

### Camera

```bash
sudo sysctl -w debug.x1e_camera=2
sysctl -n debug.x1e_camera_status
sudo sysctl -w debug.x1e_camera=3
sudo sysctl -w debug.x1e_camera_stream=1
/usr/local/bin/x1e-camsnap -s 4 -o ~/Desktop/x1e-camera-test.ppm
open "/Applications/X1E Camera.app"
sudo /usr/local/libexec/x1e-camera-setup.sh
/usr/local/bin/x1e-avcapture-test 5 /tmp/camera.png 720
```

The KC now includes `X1ECamera` as the final fileset. Both the p16 primary and p17 verification entries carry `x1e-camera=3`. The driver follows `OV02C10 → CSIPHY4 → CSID0 → IFE0`, does not touch Yoga's shutter GPIO99 or privacy LED GPIO110, and uses sensor HFLIP/VFLIP to correct the ASUS module's 180° orientation. Real capture and local preview are verified; for Photo Booth/FaceTime, confirm that `X1E Camera Extension` is approved in Privacy & Security.

### Bluetooth

On the ASUS Ubuntu host, install the tested BlueTool replacement and its boot-time launchd handoff directly into the offline macOS Data volume:

```bash
sudo tools/stage5-bt/deploy-offline.sh --image /dev/nvme0n1p19
```

The script builds and signs `x1e-bluetool`, installs the replacement plist at `/usr/local/libexec/org.x1e.bluetool.plist` (**not** in `/Library/LaunchDaemons`, so launchd cannot auto-load it early and collide with the stock endpoint), and moves the old `/Library/LaunchDaemons/org.x1e.bluetool.plist` (and the inert `/usr/local/etc/x1e-bluetool.plist`) aside as `.disabled-20270101`. It then installs `x1e-bluetooth-boot.sh` and `/Library/LaunchDaemons/org.x1e.bluetooth-boot.plist`. The boot job first unloads stock `com.apple.BlueTool` with the plist form `launchctl bootout system /System/Library/LaunchDaemons/com.apple.BlueTool.plist` and verifies that the endpoint is gone, then waits for `/dev/cu.BLTH` and `debug.x1e_bt_stats` `status=2 err=0`. It stages a copy of the replacement plist at `/Library/LaunchDaemons/org.x1e.bluetool.plist`, bootstraps it from there (launchd rejects a system job bootstrapped directly from `/usr/local/libexec`), then immediately moves the copy out again so it cannot auto-load on the next boot. It waits for a stable replacement listener, restarts `com.apple.bluetoothd`, and logs success only after `debug.x1e_bt_stats` shows `tty: ... open=1` (bluetoothd opened the UART through the replacement). Any failure restores the stock services and logs the launchctl error.

For a manual macOS install:

```bash
sudo install -o root -g wheel -m 755 build/stage5-bt/x1e-bluetool /usr/local/libexec/x1e-bluetool
sudo install -o root -g wheel -m 644 tools/stage5-bt/org.x1e.bluetool.plist /usr/local/libexec/org.x1e.bluetool.plist
sudo install -o root -g wheel -m 755 tools/stage5-bt/x1e-bluetooth-boot.sh /usr/local/libexec/x1e-bluetooth-boot.sh
sudo install -o root -g wheel -m 644 tools/stage5-bt/org.x1e.bluetooth-boot.plist /Library/LaunchDaemons/org.x1e.bluetooth-boot.plist
sudo mv /Library/LaunchDaemons/org.x1e.bluetool.plist /Library/LaunchDaemons/org.x1e.bluetool.plist.disabled 2>/dev/null || true
sudo launchctl disable system/com.apple.BlueTool
sudo launchctl bootout system /System/Library/LaunchDaemons/com.apple.BlueTool.plist 2>/dev/null || true
sudo launchctl enable system/org.x1e.bluetool
sudo cp /usr/local/libexec/org.x1e.bluetool.plist /Library/LaunchDaemons/org.x1e.bluetool.plist
sudo launchctl bootstrap system /Library/LaunchDaemons/org.x1e.bluetool.plist
sudo mv /Library/LaunchDaemons/org.x1e.bluetool.plist /Library/LaunchDaemons/org.x1e.bluetool.plist.disabled
sudo launchctl kickstart -k system/com.apple.bluetoothd
```

The `x1e-bluetool` replacement is required on ASUS: stock `BlueTool` leaves the controller at `State: Off` / `Address: NULL` even though the kernel driver loaded firmware and exposed `/dev/cu.BLTH`. Verify: `launchctl print system/org.x1e.bluetool` shows running, `sysctl debug.x1e_bt_stats` has `open=1` on the `tty:` line, and `system_profiler SPBluetoothDataType` shows `State: On` with a non-null `Address`. The old `/private/var/log/x1e-bluetooth-boot.log` success line was a false positive when the listener was rejected; the fixed success line includes `registered com.apple.BlueTool; bluetoothd opened /dev/cu.BLTH`.

### Display defaults and modes

Generate the ASUS display override with `tools/macos/make-display-override.py --machine asus-vivobook-s15 --out build/display-override/asus-vivobook-s15`, then install `DisplayVendorID-610/*` under `/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-610/`. Install `tools/macos/com.x1e.display-default.plist` as `~/Library/LaunchAgents/com.x1e.display-default.plist` (default `--ensure 1440 810`). `1440×810` (2880×1620 backing), `1600×900` (3200×1800 backing), and native `2880×1620` 1× are exposed; the 1× mode may require `System Settings > Displays > Advanced… > Show all resolutions`. Log out and back in (or reboot) after changing the override.

### Remote diagnostics

Enable Remote Login in macOS so Terminal on the machine or a LAN SSH client can fetch logs and run read-only diagnostics:

```bash
sudo /usr/local/libexec/x1e-enable-remote.sh
```

### Known limitations / not yet validated

- **Apple Account / App Store sign-in**: the signed local MobileActivation bridge (`x1e-absentd`, installed through `k27-deny-exec`) is in the default build and keeps `mobileactivationd` running; interactive Apple Account sign-in and local Find My Mac enabling were verified on ASUS on 2026-12-22 (see the ASUS status notes). The bridge returns clean local errors for BAA/DCRT/UCRT/attestation and is not a SEP bypass; App Store sign-in was also verified (possible display/UI anomalies remain under investigation) and advanced SEP/OIC-backed Activation Lock/lost-mode attestation remains limited.
- **USB4 / Thunderbolt 4**: the combined 26C91 KC includes `X1EUsb4` built with `X1E_USB4=1`. On ASUS, board mask `0x3` (SoC ports 0/1) is enabled by default; 26C91 hardware validation found two Thunderbolt/USB4 buses up to 40 Gb/s. The primary command line is 960 raw bytes, or 986/1000 with the maximum dynamic RTC suffix; the p17 verification entry is 966/992 bytes.
- **Hexagon NPU / CDSP**: the combined 26C91 KC now contains an inert `X1ECdspNpu`. On Linux, `tools/cdsp-npu/build.sh` builds both the Hexagon v73 skeleton and `libcdsprpc.dylib`, `x1e-npud`, `x1e-ane-stat`, and `x1e-aned`. Host/autostart and QEMU numeric regressions pass; first hardware bring-up uses the desktop `x1e-npu-bringup.command` to start only a foreground `x1e-npud`.
- **Upstream Metal frontend features**: the AIR compiler pool, disk pack cache, dynamic threadgroup specialization and A740 blit/UCHE changes were rebuilt into the ASUS Linux GPU bundle from merged NativeMetal/Mesa sources (Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`) and loaded by WindowServer on `26B8125`; the Weather depth-mip rebuild adds TILE6_3 depth/stencil mip support, its five-level probe passes and Weather launches cleanly; logged-in Photos gallery/UI validation and ASUS performance benchmarks are still pending.

## 11. Recovery and troubleshooting

- **Black screen / WindowServer stall**: return to Linux and restore the known-good KC/ADT/trustcache; boot entry 4 (p17 verification) can first confirm that the validated 26C91 disk and userland remain available.
- **iSC/log ring unavailable**: re-check `tools/detect-disk-layout.py` and ensure p20 has the iSC type and sits next to APFS.
- **Offline write prevents userland boot**: run `tools/apfs-repair-cloneinfo.py --repair` in Linux first.
- **Restore ESP/entries**: use the `RESTORE.md` from `tools/backup-boot.sh`; restore backup contents without moving existing partitions.
- **Remove the experiment**: delete `EFI/UniXNU/` from the ESP, remove the separate UniXNU entry, then delete only the APFS/iSC partitions you created. Never delete p1–p18.

See the [ASUS port and Linux-only workflow](asus-vivobook-s15.md) for detailed hardware status, risks and troubleshooting.
