# ASUS Vivobook S 15 移植与 Linux-only 工作流

**简体中文** · [繁體中文](../zh-TW/asus-vivobook-s15.md) · [English](../en/asus-vivobook-s15.md)

状态日期：2026-12-19。目标机：**ASUS Vivobook S 15 S5507QAD / X1E-78-100 / 32 GB / 2880×1620 OLED / 无触摸屏 / 主动散热**。

本分支的核心优化点是：**从系统盘构造到用户态构建都不依赖额外的 Apple Silicon Mac**。本页只把在 ASUS 或 Linux 宿主上验证过的结果标为“实测”，把“已构建/宿主模拟通过”和“未移植”明确区分开。

## 1. 当前结论

<p align="center">
  <img src="../../.images/info.png" alt="ASUS Vivobook S 15 实机运行 macOS 27 的关于本机与系统信息截图" width="100%">
</p>

<p align="center">
  <sub>ASUS Vivobook S 15 实机运行 macOS 27：产品名与 Qualcomm CPU 已显示；兼容性“名称”字段暂时保留 MacBook Pro。</sub>
</p>

| 项目 | 证据等级 | 当前结论 |
| --- | :---: | --- |
| GPU Native 进桌面 | ASUS 实测 | 默认第 1 项已进入桌面，图形加速工作 |
| 32 GB 内存 | ASUS 实测 | 系统信息识别 32 GB |
| 2880×1620 OLED 与显示模式 | ASUS 实测 | 物理面板 2880×1620@120；默认 1600×900 HiDPI（3200×1800 backing、60 fps 节拍），另保留 1440×810 原生 120 Hz 及 1366×768/1280×720/1152×648/1024×576；1920×1080/2K/4K 逻辑档位已移除 |
| 可见设备名称与 CPU 品牌 | ASUS 实测 | “关于本机”大标题与系统信息“芯片”已显示 ASUS Vivobook S 15 / Qualcomm Snapdragon X Elite X1E-78-100；兼容性机型为无刘海的 MacBookPro17,1 |
| 内部 NVMe p19/p20 启动 | ASUS 实测 | p19 APFS 根盘、p20 iSC；p1–p18 未移动 |
| 键盘与指针 | ASUS 实测 | GENI I²C 流修复后基础键盘与指针可用；Fn/媒体键、亮度和音量键、键盘背光待修 |
| TimeSync / clocksyncd | ASUS 实测 | WindowServer/TimeSync 正常初始化；联网后系统时间、时区与状态栏时间正确。硬件 RTC 的冷启动持久时间仍未接入 |
| Wi-Fi | ASUS 实测 | 可扫描并关联 5 GHz 网络；首次启动偶有 `en0`/radio 竞态，重启后恢复 |
| 音频 | ASUS 实测 | 单 WSA 总线、2× WSA884x、GPIO12 复位与 2 声道已生效；CoreAudio 默认输入/输出可见（2 通道、48 kHz），扬声器实机有声，DMIC 自检通过 |
| 摄像头 | ASUS 实测 | OV02C10 → CSIPHY4 → CSID0 → IFE0 实机取流正常；传感器 HFLIP/VFLIP 将画面校正 180°，本地预览正向 |
| Photos / 壁纸设置 | ASUS 实测 | 上游 Photos Color XR 兼容层已在 Linux 按 ASUS 路径重建；macOS 27.2 `26B8125` 下照片浏览与更换壁纸已通过 |
| USB-C×2 / USB-A×2 / TF | 已构建 | ASUS DWC3 拓扑已实现；完整外设回归未完成 |
| ASUS 风扇/EC | 未移植 | 已禁用 Yoga EC 访问，未读取 ASUS 风扇 |
| 隐私管理、定位、录屏权限 | ASUS 实测 | 移除对 `/usr/libexec/dasd` 的错误禁用后，隐私与安全性页面可直接打开，定位/录屏等权限项可管理 |
| Apple 账户本地激活服务与登录 | ASUS 实测 | 原版 `mobileactivationd` 读取 SEP BootPolicy/OIC 后会 trap；现由带 CMS 的独立 ad-hoc 签名 `arm64e` 本地桥接接替。launchd 作业持续运行且不再崩溃，桥接日志记录 `listener ready` 与 `getUCRTDEPEnrollmentState -> local Unenrolled`，系统设置中的 Apple 账户登录已于 2026-12-19 实机成功。本地桥接只负责状态查询，账号认证仍走 Apple 正常服务端路径 |
| WorkBuddy、天气等 App | 部分处理 | Photos 与壁纸已通过；其余第三方/系统 App 待逐项回归 |
| 蓝牙、睡眠/唤醒、外接显示 | 待验证 | 不在当前已确认主路径内 |

> [!NOTE]
> `radio request failed: -19` 是系统第一次请求开启无线电时 `en0` 还没注册的启动竞态。驱动之后仍会打印 `radio on applied` 并进入 stage 4；它不是 Wi‑Fi 硬件已损坏的证据。

2026-12-19 的关键启动修复：`timesync_local=0` 已让 `IOTimeSyncClockManager` 完成注册，但 `MacBookPro17,1` 的 `target-type=J293` 会被 Apple `IOgPTPPlugin` 映射到不存在的 `PMU tdev7` HID 温度传感器，导致 `IOTimeSyncgPTPManager::start` 中止。构建时清空该机型的 `TemperatureSensor` 映射后，gPTP/clocksyncd 正常注册并进入桌面；联网后 macOS 会校正日期、时区与状态栏时间。当前 `ArmDTPlatform` 仍使用固定启动基准，PMK8350 RTC/UEFI `RTCInfo` 的冷启动持久读取尚未接入。

Apple 账户本地阻塞定位：第一次进桌面留下的崩溃报告确认，早期桥接是普通 `arm64` 可执行文件，macOS 27 的 Foundation 只在该系统的 `arm64e` dyld shared cache 中，因此进程在 dyld 阶段以 `Library not loaded: Foundation` 终止。Linux 构建链随后改用 cctools ld 与 TAPI 链接桩生成真正的 `arm64e`；第二次实机启动仍被 dyld 拒绝，进一步确认签名器错误读取了 `LC_SEGMENT_64` 字段，把 `__LINKEDIT vmsize` 写成了 `0x100000001`（约 4 GiB），导致共享 cache 无法映射。修正 `vmsize/fileoff/filesize` 偏移并加入布局合法性校验后，桥接二进制为正常 `__LINKEDIT vmsize 0x4000`。另从 p19 原始 daemon 的 arm64e 切片核对 XPC 方法和返回键，修正了 `ActivationState` 字段名。最终实机中 `mobileactivationd` launchd 作业一次启动并保持 `state=running / never exited`，桥接日志出现 `listener ready` 和 `getUCRTDEPEnrollmentState -> local Unenrolled`，系统设置 Apple 账户登录成功。

间歇启动卡死定位：失败日志曾停在 `[x1e-gpu] cmd-db ... VALID`，没有后续 `NativeAdrenoGpuPublished`，同时 `IOResources` 持续处于未 Matched 且 ConfigRunning/Busy 未清；因此 `X1ENVMeBlock` 的 `waitForMatchingService(resourceMatching("IOBSD"))` 收不到匹配通知，APFS 根卷没有开始挂载。根因是 `X1EAdrenoProbe::start()` 在 `IOResources` 匹配上下文中同步执行整段 GPU 上电和 GMU bring-up，任何一步延迟都会把存储和根文件系统一起锁死。最终修复将 GPU probe/bring-up 移到独立核心线程并让 `start()` 立即返回；NVMe 保留完整 `IOResources/IOBSD` 匹配屏障，避免在匹配中途抢跑发布。另加入 `patches/xnu-x1e/0048-x1e-iokit-ioresources-start-trace.patch` 记录每个 `IOResources` 子驱动的 `start begin/end`，并在 ASUS 上连续完成进桌面与 Apple 账户登录回归。

## 2. ASUS 与上游 Yoga 的硬件差异

| 子系统 | ASUS S5507QAD | 上游 Yoga Slim 7x |
| --- | --- | --- |
| 面板 | 2880×1620，340×190 mm，无刘海、无触控；1600×900 默认 HiDPI 与 1440×810 原生模式已实测 | 2944×1840，90 Hz，有触控与刘海 |
| 键盘 | GENI `0x00B94000`，地址 `0x3A`，0B05:4543，HID report `0x36/0x37` | GENI `0x00B80000`，048D:8987，`0x32/0x33` |
| 触控板 | GENI `0x00B80000`，地址 `0x15`，093A:3016，desc reg `0x01` | 同总线，地址 `0x2C`，desc reg `0x20` |
| 触摸屏 | 本 SKU 没有，ADT 不生成节点 | Goodix 27C6:0123 |
| USB | MP `0x0A400000`（右侧 A×2）、C0 `0x0A600000`、C1 `0x0A800000`、TF `0x0A200000` | 上游三控制器表 |
| 音频 | 单 WSA 总线 `0x06B10000`；WSA884x dev2=左、dev1=右；共用低有效复位 GPIO12；2 声道 mask `0x3` | 两条 WSA 总线、4 声道 |
| 摄像头 | OV02C10 经 CCI1/i2c1 `0x36` → CSIPHY4 → 完整 CSID0 → IFE0 RDI0；无快门 GPIO99/隐私灯 GPIO110 | CSID-lite0 → IFE-lite0，有快门/LED |
| 固件目录 | `qcom/x1e80100/ASUSTeK/vivobook-s15/` | `LENOVO/83ED/` |
| 散热 | 硬件有主动风扇，但 ASUS EC 协议未移植 | Yoga EC 读取已验证 |

ADT 的 ASUS 配置位于 `tools/stage1-kernel/build_x1e_adt.py` 的 `MACHINES["asus-vivobook-s15"]`；机型宏在 `tools/stage1-kc/X1EMachineDefs.h`；构建由 `X1E_MACHINE=asus-vivobook-s15` 选择。

## Linux-only 系统盘构造

上游依赖 Mac 的真正原因是“用 Apple 安装器生成带 iSC/Preboot/Data 的磁盘”。本分支把这一步拆成可审计的 Linux 操作。以下方法已在 27.2 组件上于 ASUS 实测启动到用户态；它不是依赖未经验证的一键脚本。

### 输入与边界

需要：

- 自备且已校验的 UniversalMac IPSW；
- DVM 的 `scripts/product.py inputs` 产物；
- `apfsprogs`、`linux-apfs-rw`、QEMU 与一个能运行 `linux-apfs-rw` 的 Linux 内核；
- 只能在未挂载的镜像文件或独立 APFS/iSC 分区上操作。

不要在 Ubuntu 宿主机直接 `mount -t apfs` 后同时挂载多个卷并写入；ASUS 上的实测构建改用 QEMU 内的 `linux-apfs-rw`，并且一次只挂一个卷。

### 1. 取组件和 trustcache

```bash
cd "$WORKSPACE/xnulinux-dvm"
python3 scripts/product.py inputs

cd "$WORKSPACE/Snapdragon-Hackintosh"
tools/build-trustcache.py --ipsw "$WORKSPACE/deps/ipsw/<your>.ipsw"
```

`artifacts/27.2/` 中至少要有 `os.raw`、解密后的 SystemOS DMG、AppOS DMG 和 root hash。trustcache 必须与最终系统盘版本一致。

### 2. 主 APFS 容器

以 OS 原始容器为起点，扩到 55 GiB，并加入与 System 同组的 Data 以及 Preboot、VM、Update：

```bash
cd "$WORKSPACE"
cp --sparse=always xnulinux-dvm/artifacts/27.2/os.raw deps/work/main.apfs
truncate -s 55G deps/work/main.apfs
python3 xnulinux-dvm/scripts/apfs-add-volumes.py add deps/work/main.apfs \
  --grow-to $((55 * 1024 * 1024 * 1024)) --group-with 0 \
  Data:D Preboot:B VM:V Update:E
```

Data 卷先复制 `System/Library/Templates/Data/`，保留数值属主 `0:0`/`0:80` 和权限。之后用户、调试设置和离线组件都由 QEMU APFS 工具继续写入。

### 3. 实测可启动的 cryptex 布局

只把 SystemOS 放在 `Preboot/<BOOT_UUID>/cryptex1/current/os.dmg` 的方案在 ASUS 上失败：

```text
shared cache not found: root = system volume, path = System/Library/dyld/
ignition boot failed: 19
```

当前 ASUS 可启动布局：

1. 把解密的 `Cryptex1,SystemOS` 内容合并到 `System` 卷，让 `/System/Library/dyld/` 在 ignition 前存在。
2. 在 Preboot 建立 `Cryptexes/OS -> /`。
3. 把 `Cryptex1,AppOS` 放到 `Preboot/Cryptexes/App`。
4. 建立 `Preboot/com.apple.security.cryptexd/Cryptexes`。
5. 把旧 `Preboot/<BOOT_UUID>/cryptex1` 改名为 `cryptex1.disabled`，保留回退证据。

完成后用 `apfsck` 确认主容器无错误。该布局是 ASUS 的实测结果；换 macOS 版本后要重新核对 ignition 行为。

### 4. iSC 容器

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

iSC GPT 分区用 2 GiB：前 1536 MiB 是容器，剩余空间包含 p20 尾部 1 MiB 的内核日志环。`apfsck` 必须返回 0。

### 5. GPT 与写入

当前 ASUS 内盘保留 p1–p18 不变，只在空闲空间新增：

- p19：Apple APFS，253 GiB；
- p20：Apple Silicon boot/iSC，2 GiB。

`sgdisk -p`、备份和 `lsblk` 三者核对一致后再写入。实际写入使用：

```bash
sudo dd if="$IMAGE" of="$TARGET_PARTITION" bs=16M \
  iflag=fullblock oflag=direct conv=fsync status=progress
```

随后运行 `sudo tools/detect-disk-layout.py /dev/nvme0n1 --write`，让 KC 的白名单、日志环 LBA 与容器 UUID 匹配真实分区。

### 6. 离线修改与 QEMU 闭环

仓库内的 QEMU APFS 工具把目标分区当作未挂载块设备处理，不依赖宿主 APFS 实现：

- `tools/qemu-apfs-inspect.sh`：只读列出/提取文件；
- `tools/qemu-apfs-install-files.py`：复制文件并保留 mode/uid/gid；
- `tools/qemu-apfs-gpu-install.sh`：安装 GPU bundle；
- `tools/qemu-apfs-seed-user.py`：创建自动登录用户，`--password` 必须显式提供；
- `tools/apfs-repair-cloneinfo.py --repair`：修复离线写后落后的 `cloneinfo_xid`。

**硬规则：** 每次通过 QEMU/linux-apfs-rw 写 p19 后，启动 macOS 前执行：

```bash
sudo tools/apfs-repair-cloneinfo.py /dev/nvme0n1p19 --repair
```

该问题曾在第一次离线写 GPU bundle 后让系统停在 `/sbin/launchd` 之前；修复 Data 卷超级块的 `cloneinfo_xid` 后恢复。

### 7. QEMU 能验证什么、不能验证什么

用 QEMU + AAVMF 以只读方式接入真实 ESP，可以验证：

- `UniXNU.efi` 读取菜单 TOML；
- `DarwinBoot.efi` 校验命令行并加载 KC/ADT/trustcache/addon；
- `ExitBootServices` 与 hand-off 到内核。

QEMU `virt` 没有 ASUS 的 GIC/DWC3/SMMU/显示控制器，所以不能替代真机的 APFS、用户态、GPU、Wi‑Fi、音频和摄像头验证。

## Linux 编译链：为什么不需要 Mac

### DVM 与 XNU/KC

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

ASUS 的 aarch64 Ubuntu 使用 DVM 原生 `toolchains/linux-aarch64`；EDK2 `GenFw` 也按本机 aarch64 架构重建。

### GPU 插件

- `tools/build-xnucpu-metal-linux.py`：用 LLVM 21 与 cctools 构建 `XnuCpuMetal.bundle` 的 arm64/arm64e slice，并为 arm64e Objective-C 元数据生成链接桩。
- `tools/stage4-native-metal/build-bundle-linux.py`：从已验证的 v59 前端快照重建 `NativeAdrenoMetalV2`；加 `--photos-xr` 时把上游 Photos Color XR 补丁按 ASUS `&BGA/&RhA` 路径适配后重新编译，并对 `26B8125`/`26C60` 启用系统照片与 WindowServer 的 XR 表面路径。
- `tools/stage4-native-metal/link-bundle-linux.py`：用 cctools、Mesa 静态库和精确符号桩链接 `NativeAdrenoMetalV2.bundle`，再刷新 ad-hoc CodeDirectory。
- `tools/add-gpu-bundle-trustcache.py`：把 bundle 中所有 Mach-O slice 的 CDHash 加入 KC trustcache 的本地模块。

### 音频、Wi-Fi 与相机

- **上游同步基线**：参考 `sqlsec/Snapdragon-Hackintosh` 的 `5057ceb`。本 fork 直接沿用其 HID 锁序修复、Metal 前端提交/回调修复、Adreno CP 修复以及电池/SMC 脚本；音频、显示和相机则保留上游实现，同时把 ASUS 的硬件差异隔离在机器配置宏中，避免维护一份分叉协议栈。
- **已按 ASUS 适配并纳入 KC 的模块**：`X1ECamera` 使用 OV02C10、CSIPHY4、完整 CSID0→IFE0 路径、单个 2.8 V 供电轨，并移除 Yoga 的机械快门/LED 假设；ASUS 模组相对 Yoga 旋转 180°，驱动在传感器内同时启用 HFLIP/VFLIP（`XWin=2/YWin=2/0x3820=0xB0`），因此预览、CMIO 与 AVFoundation 共用正确方向且 Bayer 相位不变。宿主测试在 Yoga 与 ASUS 配置下均为 `30/30 passed`。相机作为最后一个 native fileset；地址由确定性槽位分配器决定，不再要求与历史构建逐地址一致。默认 GPU 启动项启用 `x1e-camera=3`，CPU 回退项不启用相机，保留安全恢复入口。
- **已移植的 Photos/壁纸兼容层**：上游 Photos Color XR 补丁已适配当前 ASUS 前端并在 Linux 重建为独立 GPU bundle；当前 `26B8125` 与上游 `26C60` 都会启用受限 XR 路径，并以 CDHash 配套更新 trustcache，其他系统构建自动回退原路径。
- **暂缓引入的上游项**：Hexagon NPU/CDSP 仅在上游 `26C60`/27.3 构建中启用，当前 `26B8125` 不适用；26C60 实验内核配置和只适用于 Yoga 面板的 Dynamic Island/90 Hz 代码也暂缓。上游 `0047-dev-no-assertions` 在 ASUS 上两次进入 launchd 阶段后停滞，补丁保留在仓库中但默认不启用，需单独回归后再决定。
- `tools/stage5-wifi/build-supplicant-macos.sh`：在 Linux 交叉编译 macOS arm64 `wpa_supplicant`，并随 addon 提供离线安装脚本。
- `tools/stage1-kc/native-audio/hal/build-hal-linux.sh`：在 Linux 构建 universal `arm64 + arm64e` 的 `X1EAudio.driver`，并生成带 `Info.plist`/`CodeResources` 专用槽的 ad-hoc CodeDirectory。
- `tools/stage5-camera/build-macos.sh` 与 `cmio/build.sh`：在 Linux 交叉编译相机工具、查看器和 CMIO 扩展。
- 目标 macOS 内的 `codesign` 仅用于本机 ad-hoc 签名和系统扩展激活；不需要第二台 Mac。

音频 HAL 的 Linux 交叉构建已补上 `arm64e` slice，并修正了尾页哈希规则：XNU 与 Apple `codesign` 对最后一个不足一页的页只校验 `codeLimit` 以内的实际字节，不会先补零。实机已确认扬声器、摄像头的本地取流和 180° 方向校正；Photos 与壁纸兼容层也已在 `26B8125` 上通过验证。

## KC 布局与结构校验

macOS 不要求 `com.x1e.driver.*` 固定在某一组历史地址。firmware、XNU fileset
加载器和 `OSKext` 都读取每个 `LC_FILESET_ENTRY`、子 Mach-O 与 `kmod_info`
中的实际地址；旧地址只能作为启动快照指纹，不能作为源码约束。

无 Mac 构建链使用 `tools/stage1-kc/kc_build_x1e.py` 中的确定性槽位分配：

- `__TEXT_EXEC` 使用 256 KiB 粒度槽位，供代码体积变化使用；
- `__TEXT` 使用 16 KiB 粒度槽位；数据段按实际大小装入剩余空洞；
- 同一槽位内的编译变化不会推动后续 native kext；跨越槽位边界时由打包器自动重排；
- 源码中的布局 NOP、填充数组和靠日志字符串凑长度的做法不应再引入。

每次构建都会自动运行 `tools/stage1-kc/verify_fileset_layout.py`，并强制核对：

1. 顶层段与所有 fileset 子段不重叠、文件映射一致且位于可承载的顶层段内；
2. 每个 `LC_FILESET_ENTRY` 的 VA/file offset、Mach-O 类型与声明一致；
3. `kmod_info.address/size`、预链接加载地址及 native `start/stop` 指针有效；
4. 所有 chained fixup 目标位于真实 fileset 段，`__DATA`/`__DATA_CONST` 中没有未重绑定的集合内绝对地址；
5. 产物通过校验后才允许替换 ESP。

2026-12-19 的回归对照实际改动了两轮 `X1EGopDisplay` 代码体积：诊断探针使其
`__TEXT` 从 `0xf3c0` 增至 `0xf3e0`，恢复完整 R1 诊断后进一步增长到 `0xf5a0`，
`__TEXT_EXEC` 增长到 `0x848f0`；每次其余 11 个 native kext 的入口地址都保持不变，
没有新增 NOP、填充数组或调整日志长度。

仍应在写入前保留最后一份可进入 GPU Native 桌面的 KC/ADT/trustcache，并把备份放在
Linux 文件系统；这用于故障恢复，不是要求新旧构建地址逐字节相同。

## 安全边界与备份

| 范围 | 规则 |
| --- | --- |
| p1–p18 | Windows、Ubuntu、保留分区和原 ESP：不移动、不改写 |
| p19 | 仅 macOS APFS；写前确认 `detect-disk-layout.py` 区间 |
| p20 | 仅 iSC/日志环；尾部 512 KiB 为内核日志环 |
| ESP | 只新增/更新 `EFI/UniXNU/`；不覆盖 `EFI/ubuntu`、`EFI/Microsoft` |
| UEFI | 保留现有启动项；测试通过一次性 `BootNext` 启动 |
| 固件分区 | 永不写入 |
| `config/machine.env` | 不入库、不外传 |

备份放 Linux 文件系统，不要塞进空间紧张的 ESP。离线写 APFS 后，备份 Data 卷超级块和关键块，再执行 `cloneinfo` 修复。

## ASUS 本机 Ubuntu 工作流

### 分工

| 阶段 | 执行位置 |
| --- | --- |
| 开发与原生构建 | ASUS Ubuntu：aarch64 原生工具链、KC/ADT/bootloader、用户态组件和 QEMU 离线检查 |
| 磁盘与部署 | ASUS Ubuntu：ESP/p19/p20 写入、备份、回退和一次性 `BootNext` |
| 真机验证 | ASUS macOS：桌面功能、显示/输入/Wi‑Fi/音频/相机以及系统日志与崩溃报告 |
| 日志分析 | ASUS Ubuntu：p20 日志环与离线 APFS 文件的检查和修复 |

所有工作都在同一台 ASUS 的 Ubuntu 与 macOS 之间切换完成，不需要第二台 Linux 或 Mac 主机。

### 推荐闭环

1. 直接在 ASUS Ubuntu 的本地 fork 工作区修改和检查源码。
2. 在 ASUS Ubuntu 执行 aarch64 原生构建、相关宿主测试和 QEMU 离线装载链验证。
3. 写盘前把 ESP、KC/ADT/trustcache 和关键块备份到 Ubuntu 文件系统；只更新 `EFI/UniXNU/` 并设置一次性 `BootNext`。
4. 重启 ASUS 进入 macOS，完成桌面和硬件验证。
5. 重启回 ASUS Ubuntu，从 p20 提取上一轮内核日志环，再从 APFS 提取 DiagnosticReports 和系统偏好，继续分析。
6. 每个实验至少记录：提交、启动项、KC/ADT/trustcache SHA-256、p20 日志摘要、复现步骤和回退版本。

### 可复现性

仓库中的代码、文档、提交历史和脱敏日志摘要构成可复现的权威状态。每台机器都在自己的 Ubuntu 中生成 `config/machine.env`，不要提交或传播密码、私钥、IP、`machine.env`、固件或 IPSW。

## 下一步优先级

1. 修复 Fn/媒体键、屏幕亮度、音量和键盘背光控制。
2. 完成 BLE、睡眠/唤醒、USB-C×2、USB-A×2、TF、风扇/EC 回归，并建立 ASUS 自己的性能与流畅度基线。
3. 接入 PMK8350 RTC/UEFI `RTCInfo`，补齐无网络冷启动时的持久硬件时间。
4. 继续排查 WorkBuddy、天气等剩余应用的启动异常，并补做 Photo Booth/FaceTime 的 CMIO 回归。
5. **USB-C DP 4K 输出（待办，尚未实现）**，按以下顺序推进：
   - **第一阶段：4K60 镜像输出。** 目标输出 `3840×2160@60`，而不是当前自动降档的 `1920×1080`。EDID 已读到该模式，HBR2 4-lane 链路也能承载；需要解除 `desktopMirrorFits()` 和 `dp0MirrorCtl()` 的 `2560×1840` 软件上限，启用 wide bus、双 fetch、LM2+LM3 split/merge，并允许把内部 `2880×1620` 帧缓冲缩放到 `3840×2160`。同时修正当前镜像源高度 `2880×1615` 与活动高度 `2880×1620` 不一致的问题。此阶段只保证显示器收到完整画面的 4K60 信号，画面仍由内部 2880×1620 放大，不应当作真正的 4K 渲染细节。
   - **第二阶段：真正的 4K 渲染。** 让 WindowServer/IOMFB 生成 `3840×2160` 渲染表面，外接 DP 1:1 输出，内部 2880×1620 屏由 DPU 下采样显示。需要单独验证 4K 表面的 GPU/DPU 带宽、QSEED3 缩放、MDP/INTF 时序、刷新节拍和欠载计数。
   - **独立扩展屏不是镜像的等价替代。** 当前通用外接屏走镜像通路，只有特定 CYS 便携屏才启用第二 IOMFB head。若要把 4K 显示器作为独立扩展桌面，需要把通用第二 head 从固定 `2560×1600` 扩展为 4K，并完成独立 framebuffer、HPD、光标、显示排列与重启恢复回归。
   - **暂不以 4K120 为目标。** 当前 HBR2 4-lane、无 DSC 的方案以稳定 4K60 为边界；4K120 需要重新评估 DSC 或更高链路能力。
   - 验收至少覆盖：完整桌面不裁切、稳定 60 Hz、无 DPU underrun/SMMU fault、HPD 不反复重连、默认 1440×810 与 1600×900 内部模式无回归；USB-C 重新插拔和冷启动后能恢复。
