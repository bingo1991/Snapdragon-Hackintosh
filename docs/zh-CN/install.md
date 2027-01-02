# 安装教程（ASUS Vivobook S 15，Linux-only）

**简体中文** · [繁體中文](../zh-TW/install.md) · [English](../en/install.md)

本教程面向 **ASUS Vivobook S 15 S5507QAD（X1E-78-100，32 GB，2880×1620 OLED，无触摸屏，主动散热）**。从解包 IPSW、构造系统盘、构建引导器与原生驱动，到离线写入 APFS 和真机验证，全部在 Linux 上完成；**不需要另一台 Apple Silicon Mac**。

联想 Yoga Slim 7x 仅保留为上游参考和回归基线，不属于本教程的默认目标。更完整的硬件差异、证据等级和 ASUS 本机工作流见 [ASUS 移植与 Linux-only 工作流](asus-vivobook-s15.md)。

> [!WARNING]
> - 只在已备份的备用机上实验。修改 GPT、ESP 或离线 APFS 镜像可能导致无法启动或数据丢失。
> - 不写固件分区，不移动或覆盖已有 Windows/Ubuntu 分区，不向白名单外写入。
> - 仓库策略是用一次性 `BootNext` 启动 macOS；不要为了测试而改写 `BootOrder`。Ubuntu 和 Windows 启动项必须保留。
> - 本项目不分发 IPSW、KDK、Apple 系统文件或 Qualcomm/ASUS 固件。请自行取得并在本机使用。

## 1. 环境与分区

### 硬件与系统

- ASUS Vivobook S 15 S5507QAD，X1E-78-100，32 GB。
- 构建/维护环境：ASUS 自带的 aarch64 Ubuntu；在本机即可完成原生构建、部署、日志提取和 QEMU 验证。
- 建议 macOS APFS 分区至少 100 GiB，iSC 分区 2 GiB。下面以新增 `p19`（APFS）和 `p20`（iSC）为例；**绝不能改 p1–p18**。
- 需要约 60–100 GiB 临时空间存放 IPSW、解包组件、APFS 镜像和构建产物。空间紧张时不要保留多份解包副本。

### 固件

构建只从本机读取下列固件，不会把固件提交到仓库：

```text
<FWDIR>/qcom/gen70500_gmu.bin
<FWDIR>/qcom/gen70500_sqe.fw
<FWDIR>/qcom/x1e80100/ASUSTeK/vivobook-s15/qcdxkmsuc8380.mbn
<FWDIR>/qcom/x1e80100/ASUSTeK/vivobook-s15/...
<FWDIR>/ath12k/WCN7850/hw2.0/...
<FWDIR>/qca/...
```

可以用 `/lib/firmware`，也可以设置 `X1E_FW_ROOT=<目录>`。ASUS 板级目录必须是 `ASUSTeK/vivobook-s15`。

## 2. 备份

先确认 Ubuntu 和 Windows 都能正常启动，再备份 GPT、ESP 和 UEFI 启动项：

```bash
sudo tools/backup-boot.sh
sudo sgdisk --backup=gpt-before.bin /dev/nvme0n1
efibootmgr -v > efibootmgr-before.txt
```

把备份复制到其他设备。后面的所有步骤都必须把 `/dev/nvme0n1` 换成你确认过的设备，把分区号换成你自己新增的 APFS/iSC 分区。

## 3. Linux 工作区和依赖

建议保持同级的工程布局；脚本会自动查找相邻的 `xnulinux-dvm`：

```text
<WORKSPACE>/
  Snapdragon-Hackintosh/
  xnulinux-dvm/
  deps/firmware/
```

安装 Linux 构建依赖：

```bash
sudo apt-get install \
  clang-21 lld-21 llvm-21 llvm-21-tools \
  cmake ninja-build python3 git make patch \
  gptfdisk efibootmgr rsync zstd busybox \
  qemu-system-arm qemu-system-common \
  unifdef tcsh pax pkg-config libuuid1 uuid-dev
```

准备 DroidVM、macOS SDK、iOS SDK、KDK 和本机完整 Linux v7.3.8 源码。KDK 与 SDK 可由 DVM 的锁定配置下载，也可把已经校验过的文件放入其缓存；它们都不入库。参考版本是 macOS 27.2 组件 + KDK 26.5.2（25F84）和 MacOSX26.1 SDK。版本改变后必须重新核对 DVM 配置、KC 和 trustcache。

```bash
git clone https://github.com/Droid-VM/macOS-DroidVM.git "$WORKSPACE/xnulinux-dvm"
cd "$WORKSPACE/xnulinux-dvm"
python3 scripts/setup-env.py toolchain
python3 scripts/setup-env.py x12377
python3 scripts/setup-env.py sources
```

ASUS 的 aarch64 主机使用 DVM 的 `cctools-port-linux` 与 `bootstrap_cmds-linux` 生成原生 `toolchains/linux-aarch64/`。`tools/check-asus-env.sh` 会检查本机架构的 Darwin 链接器。

## 4. 从 IPSW 准备 Apple 组件

自行下载与选定版本一致的 UniversalMac IPSW，放入 `deps/ipsw/`。先用 DVM 的输入阶段按 Apple 清单校验、解密并提取需要的成员：

```bash
cd "$WORKSPACE/xnulinux-dvm"
python3 scripts/product.py inputs
```

典型产物位于 `artifacts/27.2/`：

- `os.raw`：IPSW 中的 OS 原始 APFS 容器；
- `dec/*.dmg`：解密后的 `Cryptex1,SystemOS`；
- `app-cryptex/*.dmg`：`Cryptex1,AppOS`；
- `root_hash/`：对应 root hash；
- `kernelcache.release.vma2`、`out/kc/kc27.bin` 等内核输入。

生成项目使用的 trustcache：

```bash
cd "$WORKSPACE/Snapdragon-Hackintosh"
tools/build-trustcache.py --ipsw "$WORKSPACE/deps/ipsw/<your>.ipsw"
```

## 5. 生成 ASUS 配置

```bash
cp config/machine.env.example config/machine.env
tools/gen-identity.py --machine asus-vivobook-s15
```

确认 `config/machine.env` 至少包含本机独立生成的序列号/MLB/ECID/MAC 前缀、`X1E_MACHINE=asus-vivobook-s15`、APFS 卷 UUID、NVMe 安全写入区间和日志环 LBA。**不要提交或分享 `config/machine.env`。**

分区完成并写入 APFS/iSC 后运行：

```bash
sudo tools/detect-disk-layout.py /dev/nvme0n1 --write
```

该工具会填入 `X1E_NVME_SAFE_FIRST`、`X1E_NVME_SAFE_LAST`、`X1E_NVME_LOG_RING_LBA` 和 APFS 容器 UUID。内核的 NVMe 驱动只允许写这两个 Apple 分区内的安全区间；区间之外必须保持只读。

## 6. 在 Linux 上构造系统盘

这一步替代上游教程中的 `tart` 和 Apple 安装器。完整流程与每一步的验证方法见 [ASUS 文档的系统盘章节](asus-vivobook-s15.md#linux-only-系统盘构造)。核心步骤如下。

### 6.1 主 APFS 容器

从 `os.raw` 建立 55 GiB 容器，并在 `System` 之后加入 `Data`、`Preboot`、`VM`、`Update`：

```bash
cd "$WORKSPACE"
cp --sparse=always xnulinux-dvm/artifacts/27.2/os.raw deps/work/main.apfs
truncate -s 55G deps/work/main.apfs
python3 xnulinux-dvm/scripts/apfs-add-volumes.py add deps/work/main.apfs \
  --grow-to $((55 * 1024 * 1024 * 1024)) --group-with 0 \
  Data:D Preboot:B VM:V Update:E
```

把 System 卷的 `System/Library/Templates/Data/` 复制进 `Data`，保留数值属主；用 `linux-apfs-rw` 一次只挂一个卷，避免宿主内核同时挂多个卷时崩溃。

ASUS 上最终实测可启动的 cryptex 布局是：

- 将解密后的 `Cryptex1,SystemOS` 内容合并到 `System` 卷，使 `/System/Library/dyld/` 在 ignition 前就可见；
- `Preboot/Cryptexes/OS` 指向 `/`；
- `Cryptex1,AppOS` 放在 `Preboot/Cryptexes/App`；
- 建好 `Preboot/com.apple.security.cryptexd/Cryptexes`；
- 旧的 `Preboot/<BOOT_UUID>/cryptex1` 不再作为启动路径，可保留为 `.disabled`。

只把 SystemOS 放在 `Preboot/<BOOT_UUID>/cryptex1/current/os.dmg` 的早期做法在 ASUS 上以 `ignition boot failed: 19` 失败（找不到 dyld shared cache），不要回退到该布局。

### 6.2 iSC 容器

先用 `mkapfs` 建 xART 空卷，再设置 xART role 并添加其余两个卷：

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

`apfsck` 必须返回 0。iSC GPT 分区建议 2 GiB：前 1536 MiB 放这个容器，尾部保留内核日志环空间。

### 6.3 分区与写入

只在新增空闲空间建立两个相邻分区：

```bash
sudo sgdisk -n 0:0:+253G -t 0:7C3457EF-0000-11AA-AA11-00306543ECAC -c 0:"macOS" /dev/nvme0n1
sudo sgdisk -n 0:0:+2G   -t 0:69646961-6700-11AA-AA11-00306543ECAC -c 0:"iSC" /dev/nvme0n1
```

再次核对 `lsblk`、`sgdisk -p` 和备份后，把两个容器写到**新增的两个分区**。优先用 `bs=16M iflag=fullblock oflag=direct conv=fsync`；也可以先用 QEMU 工具修改稀疏镜像，再整块写入。不要把 APFS 镜像写到 Ubuntu/Windows 分区或 ESP。

## 7. 构建 UniXNU、DarwinBoot 与 KC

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

- `X1E_CAMERA_LINUX` 只读取 Linux 源码中的 ASUS 设备树与寄存器规格；不是把 Linux 代码复制进内核。
- 在本机 ASUS aarch64 Ubuntu 上，`build-kc-x1e.sh` 使用原生 `linux-aarch64` 工具链。
- 产物包括 `kc-x1e.macho`、`.adt`、`.trustcache`、`.gpuaddon`、`UniXNU.efi`、`DarwinBoot.efi`。
- 构建会自动运行 `verify_fileset_layout.py`，检查 fileset 段包含/重叠、预链接地址、`kmod_info` 和 chained fixups。不要通过 NOP、填充数组或日志长度维持某个历史地址；只需保留上一份可启动 KC 作为回滚备份。

## 8. 在 Linux 上构建用户态并离线安装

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

`build-bundle-linux.py` 从 NativeMetal `f884d7e` 导出干净源码到构建目录并整套打 v59/compat/fix-*/weather 补丁，再重新生成 AIR/PM4/frontend 源码，通过 `deps/native-metal/tooling` 的 cargo + `llvm-objcopy` PAC 重命名重建 arm64e `native-metal-v2-ffi` Rust 静态库，并用 Linux clang 编译 C/C++/ObjC++ 单元；Mesa 只补缺失的 ir3/loop-fmad 补丁并在变化时用 ninja 重编静态库。`--photos-xr` 会应用按 ASUS `&BGA/&RhA` 表面路径适配的重新生成的 Photos Color XR 补丁。补丁固定生成前端的 SHA-256 `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db`，输入不一致时直接失败。该模式仅对 macOS 27.2 `26B8125` 和 macOS 27.3 `26C60` 的系统照片/WindowServer 生效，其他构建自动走原路径。2026-12-23 ASUS 天气深度 mip 构建得到 Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`（二进制 SHA-256 `cecf488d1f0ffa00981ffd1b61a5d85f2c45c3e13476baf824d53e96582cc294`）与 trustcache SHA-256 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`；上一版前端构建已由 WindowServer 在启动时加载且 GPU 重置为 0，而天气构建的探针/启动验证在主机失联后仍待完成。

安装前先备份目标 macOS Data（主工作区 p16）的旧插件和 `build/efi/kc-x1e.macho.trustcache`。确认 `.trustcache.new` 保留全部旧模块并只新增新插件的 CDHash 后，再用它替换 `build/efi/kc-x1e.macho.trustcache` 并部署 ESP；不要把旧插件备份留在 ESP。`NativeAdrenoMetalV2.bundle` 安装到主区 Data 卷的 `/Library/GPUBundles/`，`XnuCpuMetal.bundle` 也要作为 GPU 引导与诊断依赖保持在位。

```bash
# 仅在核对模块数量与 CDHash 后执行
cp -f build/efi/kc-x1e.macho.trustcache.new build/efi/kc-x1e.macho.trustcache
sudo install -m 0644 build/efi/kc-x1e.macho.trustcache \
  /boot/efi/EFI/UniXNU/Payloads/kc-x1e.macho.trustcache
```

### 音频 HAL

```bash
bash tools/stage1-kc/native-audio/hal/build-hal-linux.sh
sudo tools/qemu-apfs-install-files.py \
  --image /dev/nvme0n1p19 \
  --file build/stage5-audio/X1EAudio.driver/Contents/Info.plist=/Library/Audio/Plug-Ins/HAL/X1EAudio.driver/Contents/Info.plist:0644 \
  --file build/stage5-audio/X1EAudio.driver/Contents/MacOS/X1EAudio=/Library/Audio/Plug-Ins/HAL/X1EAudio.driver/Contents/MacOS/X1EAudio:0755
```

Linux 构建器现在生成 `arm64 + arm64e` universal HAL，并按 XNU 的规则只对尾页 `codeLimit` 内的实际字节计算哈希。实机已确认 ADSP/WSA 自检通过、CoreAudio 默认输入/输出设备出现，扬声器输出正常。

### Wi-Fi 与相机

Wi-Fi supplicant 会随 KC addon 构建并被离线安装到 p19；相机用户态可在 Linux 交叉编译：

```bash
bash tools/stage5-camera/build-macos.sh
bash tools/stage5-camera/cmio/build.sh
```

系统扩展必须在 macOS 内完成本地签名和批准；`tools/macos/x1e-camera-setup.sh` 只调用目标机自带 `codesign`，不依赖另一台 Mac。

### 离线写入后的必要修复

`linux-apfs-rw` 通过 QEMU 修改 Data 卷后可能留下落后的 `cloneinfo_xid`。每次离线写 p19 后、重启 macOS 前执行：

```bash
sudo tools/apfs-repair-cloneinfo.py /dev/nvme0n1p19 --repair
```

## 9. 部署 ESP 并启动

内部 NVMe ESP 使用包含 Ubuntu 和 Windows 链式启动项的配置：

```bash
sudo tools/install-nvme-esp.sh
```

脚本会备份旧 `EFI/UniXNU/`、校验 SHA-256，并保留现有启动项和 `BootOrder`。它只创建/复用一个独立 UniXNU 启动项；测试时用一次性 `BootNext`：

```bash
sudo efibootmgr --bootnext <UniXNU 对应的四位编号>
```

重启后：

1. 第 1 项 **Windows Boot Manager** 是默认选中项。
2. 第 2 项 **Ubuntu Linux** 从原 ESP 文件链式启动。
3. 第 3 项 **macOS 27.3.1 26C91 (p16 primary, native GPU, USB4/TB4)** 是当前已实机验证的主工作区；ASUS 板级默认值直接启用 USB4 Port 0/1。
4. 第 4 项 **macOS 27.3.1 26C91 (p17 verification, native GPU, USB4/TB4)** 保留原 p17 27.3.1 容器，使用独立的 `.adt.2` 做版本升级对照。
5. 第 5/6 项分别为退出到固件启动菜单和重启；当前内部菜单不再提供 CPU 渲染回退项。

如果新 KC 无法进入桌面，立即从 Linux 恢复上一份稳定 KC/ADT/trustcache，不要反复试写 p1–p18。

## 10. 进入 macOS 后的验证

### 启动日志

强制关机后回到 Ubuntu，读取 p18 iSC 尾部 512 KiB 内核日志环：

```bash
sudo tools/fetch-xnu-log.sh
```

日志中可能包含序列号、UUID、MAC 地址；对外提交前必须脱敏。

### Wi-Fi

检查驱动状态和用户态服务：

```bash
sysctl -n debug.x1e_wifi_status
sudo launchctl print system/org.x1e.wifi.supplicant
/sbin/ifconfig en0
```

`radio request failed: -19` 是 `en0` 注册前的早期请求，不是判断 Wi‑Fi 是否可用的最终标准。真正要看的是扫描结果、关联、DHCP 和重启后的自动重连。

### 音频

启动参数 `x1e-audio=1` 只进入休眠态。进入桌面后手动执行：

```bash
sudo /usr/local/libexec/x1e-audio-bringup.sh
sysctl -n debug.x1e_audio_status
system_profiler SPAudioDataType
```

当前代码按 ASUS 单 WSA 总线、左右两个 WSA884x、共享 GPIO12 复位和 2 声道输出实现。实机已确认 CoreAudio 默认输入/输出设备存在（2 通道、48 kHz），扬声器输出正常，并在 2026-12-23 修复 WCD9385 MIC BIAS3 后确认内置 DMIC 非零采集（启动自检 `pk=577, nz=58367`；实时探测 `pk=345, nz=56372`）。

### 摄像头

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

当前 KC 已将 `X1ECamera` 作为末尾 fileset 加入，p16 主区与 p17 验证项的 `x1e-camera=3` 均允许取流。驱动走 `OV02C10 → CSIPHY4 → CSID0 → IFE0`，不触碰 Yoga 专用快门 GPIO99 和隐私灯 GPIO110，并使用传感器 HFLIP/VFLIP 校正 ASUS 模组的 180° 安装方向。实机取流和本地预览已验证；如果使用 Photo Booth/FaceTime，仍需确认 `X1E Camera Extension` 已在“隐私与安全性”中批准。

### 蓝牙

在 ASUS Ubuntu 主机上，把已验证的 BlueTool 替代服务和启动时 handoff 直接写入离线 macOS 数据卷：

```bash
sudo tools/stage5-bt/deploy-offline.sh --image /dev/nvme0n1p19
```

脚本会构建并签名 `x1e-bluetool`，把替代服务的 plist 安装到 `/usr/local/libexec/org.x1e.bluetool.plist`（**不放在 `/Library/LaunchDaemons`**，避免 launchd 在启动早期自动加载它并与 stock 端点冲突），并把旧的 `/Library/LaunchDaemons/org.x1e.bluetool.plist`（及惰性残留 `/usr/local/etc/x1e-bluetool.plist`）改名为 `.disabled-20270101`。随后安装 `x1e-bluetooth-boot.sh` 与 `/Library/LaunchDaemons/org.x1e.bluetooth-boot.plist`。启动作业先用 plist 形式 `launchctl bootout system /System/Library/LaunchDaemons/com.apple.BlueTool.plist` 卸载并确认 stock `com.apple.BlueTool` 端点已释放，再等待内核驱动发布 `/dev/cu.BLTH` 且 `debug.x1e_bt_stats` 报告 `status=2 err=0`；随后把替换 plist 临时复制到 `/Library/LaunchDaemons/org.x1e.bluetool.plist` 执行 `launchctl bootstrap`（launchd 拒绝从 `/usr/local/libexec` 直接 bootstrap system job），成功后立即移出该副本，避免下次开机提前自动加载。之后等待替代 listener 稳定运行并重启 `com.apple.bluetoothd`。只有 `debug.x1e_bt_stats` 出现 `tty: ... open=1`（bluetoothd 已通过替代服务打开串口）后才记录成功；任一步失败都会回滚并恢复 stock 服务，日志写失败原因。

手动在 macOS 中安装时：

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

ASUS 必须安装 `x1e-bluetool` 替代服务：stock `BlueTool` 会让控制器停在 `State: Off` / `Address: NULL`，即使内核驱动已加载固件并提供 `/dev/cu.BLTH`。验证：`launchctl print system/org.x1e.bluetool` 为 running，`sysctl debug.x1e_bt_stats` 的 `tty:` 行 `open=1`，`system_profiler SPBluetoothDataType` 为 `State: On` 且 `Address` 非空。注意 `/private/var/log/x1e-bluetooth-boot.log` 的旧成功行曾在 listener 被拒绝时误报，修复后的成功行包含 `registered com.apple.BlueTool; bluetoothd opened /dev/cu.BLTH`。

### 显示默认值与模式

用 `tools/macos/make-display-override.py --machine asus-vivobook-s15 --out build/display-override/asus-vivobook-s15` 生成 ASUS 显示 override，再把 `DisplayVendorID-610/*` 安装到 `/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-610/`。把 `tools/macos/com.x1e.display-default.plist` 安装为 `~/Library/LaunchAgents/com.x1e.display-default.plist`（默认 `--ensure 1440 810`）。当前暴露 `1440×810`（2880×1620 backing）、`1600×900`（3200×1800 backing）与原生 `2880×1620` 1×；1× 模式可能需要在 `系统设置 > 显示器 > 高级…` 中打开“显示所有分辨率”。修改 override 后需注销重新登录（或重启）生效。

### 远程诊断

在 macOS 内启用 Remote Login，之后可在本机 Terminal 或局域网 SSH 客户端取日志和运行只读诊断：

```bash
sudo /usr/local/libexec/x1e-enable-remote.sh
```

### 已知限制 / 尚未在默认构建验证

- **Apple Account / App Store 登录**：已签名的本地 MobileActivation 桥接（`x1e-absentd`，通过 `k27-deny-exec` 安装）已进入默认构建，可使 `mobileactivationd` 保持运行；ASUS 已于 2026-12-22 实测交互式 Apple Account 登录成功并在本机启用查找我的 Mac（见 ASUS 状态说明）。桥接对 BAA/DCRT/UCRT/证明请求返回干净的本地错误，不是 SEP 绕过；App Store 登录也已验证（可能存在界面显示类 bug，待排查），依赖 SEP/OIC 的高级激活锁/丢失模式证明仍不完整。
- **USB4 / 雷电 4**：26C91 组合 KC 已用 `X1E_USB4=1` 编入 `X1EUsb4`；ASUS 默认启用板级掩码 `0x3`（SoC Port 0/1），26C91 已实测两条 Thunderbolt/USB4 总线最高 40 Gb/s。主项原始 960 字节，加最大动态 RTC 后为 986/1000 字节；p17 验证项为 966/992 字节。
- **Hexagon NPU / CDSP**：26C91 组合 KC 已包含默认惰性的 `X1ECdspNpu`。Linux 的 `tools/cdsp-npu/build.sh` 同时构建 Hexagon v73 skeleton 与 `libcdsprpc.dylib`、`x1e-npud`、`x1e-ane-stat`、`x1e-aned`；host/autostart 与 QEMU 数值回归通过，首次实机由桌面 `x1e-npu-bringup.command` 只启动前台 `x1e-npud`。
- **上游新 Metal 前端功能**：AIR 编译池、磁盘 pack 缓存、动态 threadgroup 特化与 A740 blit/UCHE 改动已从合并后的 NativeMetal/Mesa 源码重建进 ASUS Linux GPU bundle（Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`），并在 `26B8125` 上由 WindowServer 加载；天气深度 mip 重建加入 TILE6_3 深度/模板 mip 支持，5 级探针通过且天气可正常启动；已登录会话中的 Photos 图库/UI 验证与 ASUS 性能跑分仍待完成。

## 11. 恢复与排错

- **黑屏或卡在 WindowServer**：回 Linux 恢复稳定版 KC/ADT/trustcache；可先进入第 4 项 p17 验证区，确认已验证的 26C91 根盘和用户态仍可用。
- **iSC/日志环不可用**：检查 `tools/detect-disk-layout.py` 算出的区间，并确认 p20 是 iSC 类型且相邻于 APFS。
- **离线写入后无法进用户态**：先在 Linux 运行 `tools/apfs-repair-cloneinfo.py --repair`。
- **需要恢复 ESP/启动项**：使用 `tools/backup-boot.sh` 生成的 `RESTORE.md`；只恢复备份内容，不要移动已有分区。
- **卸载实验系统**：删除 ESP 上的 `EFI/UniXNU/`，删除独立的 UniXNU 启动项，再删除你自己创建的 APFS/iSC 分区；不要删除 p1–p18。

更细的硬件状态、已知风险和排错流程见 [ASUS 移植与 Linux-only 工作流](asus-vivobook-s15.md)。
