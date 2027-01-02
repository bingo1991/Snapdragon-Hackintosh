<p align="center">
  <img src="docs/assets/elite-circuit.webp" alt="Snapdragon X Elite" width="100%">
</p>

<h1 align="center">Snapdragon Hackintosh — ASUS Vivobook S 15</h1>

<p align="center">
  <b>在 ASUS Vivobook S 15 上直接启动 macOS 27.3.1 (26C91)，全程只用 Linux，不需要 Apple Silicon Mac</b><br>
  S5507QAD · X1E-78-100 · 32 GB · Adreno X1-85 · 2880×1620 OLED · 无触摸屏 · 主动散热
</p>

<p align="center">
  <b>简体中文</b> · <a href="README.zh-TW.md">繁體中文</a> · <a href="README.en.md">English</a>
</p>

<p align="center">
  <a href="docs/zh-CN/install.md">安装教程</a> ·
  <a href="docs/zh-CN/asus-vivobook-s15.md">ASUS 移植与 Linux-only 工作流</a> ·
  <a href="docs/zh-CN/architecture.md">工作原理</a> ·
  <a href="docs/zh-CN/benchmarks.md">上游 Yoga 参考数据</a> ·
  <a href="docs/zh-CN/bringup-pitfalls.md">上游启动踩坑记录</a>
</p>

---

> [!WARNING]
> 这是实验性软件，按现状提供。修改分区表、ESP 或离线 APFS 镜像都可能导致系统无法启动或数据丢失。只在已备份的备用机上尝试。本仓库不包含或分发任何 Apple 系统文件、IPSW、KDK、Apple/Qualcomm/ASUS 固件或本机身份信息。

## 这个分支是什么

这是 [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh) 的 ASUS Vivobook S 15 移植分支。上游以联想 Yoga Slim 7x（83ED）为验证基线；本分支把目标改为 **ASUS Vivobook S 15 S5507QAD**，同时保留 Yoga 作为回归对照。

当前启动链：

```text
原厂 UEFI → 内置 NVMe ESP 上的 UniXNU → DarwinBoot → XNU（EL1）+ ASUS 原生驱动 → launchd → WindowServer → 桌面
```

主工作区位于内置 NVMe 的 p16（186.3 GiB APFS 26C91），p17（48.4 GiB）保留为版本升级验证区，p18 为 iSC，p19 为 Ubuntu；p16/p17 使用互不冲突的 APFS UUID。Ubuntu、Windows 及原有启动文件不被迁移或改写；脚本不自动修改 `BootOrder`。

## 核心特点：不依赖 Apple Silicon Mac

上游教程原本把“用 Apple 安装器制作系统盘”和若干用户态组件构建放在 Mac 上。本分支已经把它们改为 Linux 工作流：

1. 在 Linux 上直接解包自备 IPSW，构造 APFS System/Data/Preboot、iSC 和 cryptex 布局。
2. 在 ASUS 的 aarch64 Ubuntu 上用 DroidVM 的 Darwin 工具链原生构建 XNU、Kernel Collection、UniXNU 和 DarwinBoot。
3. 在 Linux 上构建 arm64/arm64e Metal 插件、音频 HAL、Wi-Fi supplicant 和相机用户态，并用链接桩与 ad-hoc CodeDirectory 处理目标签名需求。
4. 用 QEMU + `linux-apfs-rw` 离线检查、写入和修复未挂载的 APFS 卷；目标 macOS 自带 `codesign` 只用于在设备内激活扩展。
5. 用 QEMU 验证真实 ESP 的 UniXNU → DarwinBoot → KC/ADT/trustcache 装载链，再回到 ASUS 实机验证硬件。

完整的 Linux-only 步骤、边界和 ASUS 本机工作流见 [ASUS 移植与 Linux-only 工作流](docs/zh-CN/asus-vivobook-s15.md)。所有构建、部署、日志提取和 QEMU 验证都在 ASUS 自身的 Ubuntu 中完成。

## 双分区工作模型

- **p16（186.3 GiB）= 唯一主工作区**：日常构建、用户态更新、离线写入和硬件回归都落在这里，并允许后续 27.3.x 原位升级。
- **p17（48.4 GiB）= 升级验证分区**：保留已验证的 26C91 基线；自动部署视其为只读，只有明确升级验证并在 Linux 下完成整容器备份后才替换。
- **UUID 与引导隔离**：p16/p17 使用不同的 APFS container、System、Data 与卷组 UUID；共享同一套 KC/trustcache/GPU addon，主区使用 `.adt`，p17 验证项使用 `.adt.2`（`adt=2`）。
- **工作流程**：先在 p16 修改和验证；p17 用来确认基线可启动或在 p16 回归失败时对照。常规 KC 构建的默认环境指向 p16，p17 环境只用于验证项或正式升级。
- **自动约束检查**：`tools/check-asus-dual-target.py` 校验菜单顺序、`.adt`/`.adt.2` 绑定、UUID 家族不重叠以及 ADT 与受保护环境一致，输出不泄露 UUID。

## ASUS 当前状态

<p align="center">
  <img src=".images/info.png" alt="ASUS Vivobook S 15 实机运行 macOS 27.3.1 的关于本机与系统信息截图" width="100%">
</p>

<p align="center">
  <sub>ASUS Vivobook S 15 实机运行 macOS 27.3.1 26C91：产品名与 Qualcomm CPU 已显示；兼容性“名称”字段暂时保留 MacBook Pro。</sub>
</p>

标记含义：**实测** = ASUS 真机已验证；**构建/模拟** = 代码和宿主测试通过但尚未在 ASUS 硬件确认；**待验证** = 尚未完成；**未移植** = 需要后续开发。

| 功能 | 状态 | 说明 |
| --- | :---: | --- |
| Oryon CPU、3 簇 12 核 | 实测 | 已进入 macOS 用户态和 WindowServer |
| Adreno X1-85 GPU Native 启动 | 实测 | 菜单第 3 项（p16 主工作区）已稳定进入桌面，Native Metal 图形加速工作 |
| 32 GB 内存 | 实测 | 系统信息已识别 32 GB |
| 2880×1620 OLED 与显示模式 | 实测 | 物理面板 2880×1620@120；默认 1440×810 精确 2× HiDPI（2880×1620 backing），并保留 1600×900（3200×1800 backing）与原生 2880×1620 1×；1920×1080、2048×1152、2304×1296 不提供 |
| 可见设备名称与 CPU 品牌 | 实测 | “关于本机”大标题与系统信息“芯片”已显示 ASUS Vivobook S 15 / Qualcomm Snapdragon X Elite X1E-78-100；兼容性机型为无刘海的 MacBookPro17,1 |
| 键盘与指针基础输入 | 实测 | GENI I²C 流修复后 ASUS 0B05:4543 键盘和指针可用；触控板手势、Fn 亮度/音量键与键盘背光已人工验证正常（2026-12-21） |
| 内部 NVMe APFS/iSC 启动 | 实测 | p16 主工作区（26C91）、p17 升级验证区、p18 iSC/日志环、p19 Ubuntu；独立 APFS UUID |
| TimeSync / clocksyncd | 实测 | WindowServer/TimeSync 已正常初始化，联网后系统时间与时区可校准，状态栏时间正确；硬件 RTC 的冷启动持久写入仍未接入 |
| Wi-Fi（WCN7850） | 实测 | 可扫描并关联 5 GHz 网络；首次启动偶有 `en0`/radio 竞态，重启后可恢复 |
| 音频（2× WSA884x） | 实测 | 单 WSA 总线、2 声道与共享复位 GPIO12 已生效；CoreAudio 默认输入/输出可见（2 通道、48 kHz），实机扬声器有声；WCD9385 MIC BIAS3 已驱动，内置 DMIC 启动自检返回非零采样（`pk=577`、`nz=58367`） |
| OV02C10 前端摄像头 | 实测 | 完整 CSID0 → IFE0 路径已启用，传感器 HFLIP/VFLIP 校正 180°；实机取流和本地预览可用 |
| Photos / 壁纸设置 | 实测 | Photos Color XR 兼容层与壁纸设置在 macOS 27.3.1 `26C91` 下可用 |
| USB-C×2、USB-A×2、TF 控制器 | 部分实测 | USB-C DP 与 USB4 Port 0/1 已验证；TF 卡 PTN3222/Genesys `1507:1889` 枚举仍未打通，USB-A 外设回归待补 |
| ASUS 风扇/EC 遥测 | 实测 | `X1EI2CHID` 复用 0x00B94000 GENI I²C，只读查询 0x76 的 fan1/fan2；26C91 实测两组转速有效 |
| 隐私管理、定位、录屏授权 | 实测 | 去除对 `/usr/libexec/dasd` 的错误禁用后，隐私与安全性页面可直接打开，定位/录屏等权限项可管理 |
| WorkBuddy、天气等应用 | 待回归 | Photos 与壁纸链路已通过；其余第三方/系统应用需逐项复核 |
| 蓝牙（WCN7850） | 实测 | 安装 `x1e-bluetool` 替代 stock `BlueTool` 后，控制器 `State: On` 且地址有效，`bluetoothd` 打开 `/dev/cu.BLTH`，BLE/Classic 扫描可发现附近设备 |
| 睡眠/唤醒（s2idle） | 实测 | 2026-12-22 已实测合盖与定时器唤醒（`count=35 aborts=0`）；外接 USB/DP 唤醒待做 |
| 外接显示器（USB-C DP / HDMI） | USB-C 实测；HDMI 待测 | USB-C DP 已验证 `3840×2160@60`；HDMI 尚未完成外接显示实测 |
| Apple Account / App Store 登录 | 实测 | 已签名的 `x1e-absentd` 本地 MobileActivation 桥接已进入默认构建；ASUS 上交互式 Apple Account 登录成功并在本机启用查找我的 Mac（2026-12-22）；桥接仍仅限本地、不是 SEP 绕过，App Store 登录也已验证；SEP/OIC 证明仍受限，App Store 可能存在的显示类问题待排查；iOS/iPadOS App 启动仍受上游 FairPlay `-42004` 限制（#19） |
| USB4 / Thunderbolt、Native Metal | 实测 | ASUS 默认启用 SoC Port 0/1（掩码 `0x3`），26C91 实测两个 Thunderbolt/USB4 总线最高 40 Gb/s；Adreno Native Metal 与 USB-C DP 已在 p16 26C91 实机工作 |

> [!NOTE]
> `radio request failed: -19` 出现在系统过早请求打开 Wi‑Fi、`en0` 尚未注册时。驱动随后会进入 stage 4，实际 Wi‑Fi 扫描和关联已验证可用；该日志表示首次启动竞态，不是硬件失败。

## 快速开始

1. 准备一台已安装 aarch64 Ubuntu 的 ASUS；所有构建、部署、日志提取和验证都在该机的 Ubuntu 中完成，不需要第二台 Linux 或 Mac 主机。
2. 备份 GPT、ESP、现有启动项。不要写入固件分区，不要把 Yoga 的 `config/machine.env` 复制到 ASUS。
3. 把 DroidVM、macOS SDK、iOS SDK、KDK、自备 IPSW 和 ASUS 固件放到本机工作区；这些文件都不入库。
4. 生成独立身份并选择 ASUS 机型：

```bash
cp config/machine.env.example config/machine.env
tools/gen-identity.py --machine asus-vivobook-s15
tools/check-asus-env.sh
```

5. 在 Linux 上构造系统盘、构建引导器与 KC、构建用户态，并离线写入目标 APFS 分区。完整命令见 [安装教程](docs/zh-CN/install.md)。
6. 只向内部 NVMe ESP 写入 `EFI/UniXNU/`，创建或复用独立启动项，默认不修改 `BootOrder`。当前菜单顺序是 Windows（默认）、Ubuntu、macOS 26C91 p16 主区、macOS 26C91 p17 验证区、退出、重启。

## 仓库结构

| 路径 | 内容 |
| --- | --- |
| [docs/zh-CN/asus-vivobook-s15.md](docs/zh-CN/asus-vivobook-s15.md) | ASUS 硬件差异、当前进度、Linux-only 完整方法、验证命令和本机 Ubuntu 工作流 |
| [config/unixnu-asus-vivobook-s15-nvme.toml](config/unixnu-asus-vivobook-s15-nvme.toml) | ASUS 内盘 ESP 启动菜单（Windows 默认、Ubuntu、p16 主区、p17 验证区） |
| [config/unixnu-asus-vivobook-s15.toml](config/unixnu-asus-vivobook-s15.toml) | ASUS 独立介质/恢复菜单 |
| [config/machine.env.example](config/machine.env.example) | 本机配置模板；默认机型为 `asus-vivobook-s15` |
| [tools/stage1-kc/](tools/stage1-kc/) | X1E 原生 kext、ASUS 音频/相机/输入/USB 适配 |
| [tools/qemu-apfs-*.sh](tools/) | Linux 上经 QEMU 读写离线 APFS 的工具 |
| [tools/apfs-repair-cloneinfo.py](tools/apfs-repair-cloneinfo.py) | 修复离线写入后 Data 卷的 `cloneinfo_xid` |
| [tools/build-xnucpu-metal-linux.py](tools/build-xnucpu-metal-linux.py) | Linux 上构建 `XnuCpuMetal.bundle` 的 arm64/arm64e slice |
| [tools/stage4-native-metal/build-bundle-linux.py](tools/stage4-native-metal/build-bundle-linux.py) | Linux 上重建 Metal 前端并可选启用 Photos Color XR |
| [tools/stage4-native-metal/link-bundle-linux.py](tools/stage4-native-metal/link-bundle-linux.py) | Linux 上用 cctools + 链接桩链接并签名原生 Adreno Metal 插件 |
| [patches/](patches/) | XNU、驱动与 GPU 补丁 |

## 贡献与上游对照

提交改动时请注明证据等级（ASUS 实测、宿主模拟、上游参考或推断），附上涉及的启动项、SHA-256 和回退方法。GPU/显示相关改动必须说明是否仍保留已通过版本的可启动布局。三语文档需同步更新。

Yoga Slim 7x 的历史成绩与优化记录保留在 [benchmarks](docs/zh-CN/benchmarks.md) 中，仅作为上游参考；它们不是 ASUS Vivobook S 15 的实测结果。

## 联想上游同步

本分支已合入上游 `c0d3d98` 的更新，包括 SnapI2CHID 锁顺序修复、Photos XR/EDR 与 Metal 提交顺序修复、Hexagon NPU/CDSP 实验代码和[三语 NPU 文档](docs/zh-CN/npu.md)，以及按需 Dynamic Island 工具；同时带来可选的 3 口 USB4/雷电 4 驱动（`X1E_USB4=1`，启动参数 `x1e-usb4=7`）、圆角窗口工具以及 Metal AIR 编译池/磁盘 pack 缓存/A740 blit 改动。ASUS 内核 KC 已在真机启动验证（SHA-256 `a266af62e630f558046d726c4768f0f3dff123a12ed693c97d45c829885ae1b0`；当前含内置 DMIC 修复的 ASUS 构建为 `b38aaee9b7ecc67fd1478f1015074dc1eb3b37123cecf481461aa628e4bc171f`）。USB4 尚未在 ASUS 验证；上游新 Metal 前端功能已从合并后的 NativeMetal/Mesa 源码重建进 ASUS GPU bundle（Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`），并在 `26B8125` 由 WindowServer 加载；已登录会话中的 Photos/UI 验证与 ASUS 跑分仍待完成。动态岛和 NPU 的 Yoga 实测结论不能直接视为 ASUS 结果，仍需在本机单独验证。由于 ASUS 已使用 `0043`–`0046` 补丁编号，上游 `dev-no-assertions` 补丁按顺序重编号为 `0047-x1e-dev-no-assertions.patch`。

2026-12-30 继续同步至上游 `287888c`（自 `fb2a5dc` 起 73 个提交）到 `sync/upstream-287888c`：保留 ASUS Wi-Fi、DWC3/USB4 与 ADT 适配，并合入 Metal 用户态修复、运行时 CPU 拓扑/ADT 校验、电池策略、USB4 晚枚举/P0 方向、xHCI 接收策略和 `tools/update.py`。`build-bundle-linux.py` 现在从 NativeMetal `f884d7e` 导出干净源码到构建目录并整套打 v59/compat/fix-*/weather 补丁，Mesa 只补缺失的 ir3/loop-fmad 并在变化时重编；新前端 SHA-256 为 `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db`，Photos 补丁已针对它重建并验证 clean apply。`0026` 与 `dev-no-assertions` 仍不启用，`series` 新增上游 `0046-x1e-reboot-watchdog-intent.patch`。以上是源码合并与宿主测试结果；ASUS 上重打 KC/GPU bundle 与实机启动回归仍待完成。上游未合入的 `fix/panic-wait-and-user-pac`、`fix/gpu-firmware-required` 仍未纳入。

## 原仓库与致谢

本仓库 fork 自原仓库 [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh)，原仓库 Owner 是 [@sqlsec](https://github.com/sqlsec)。感谢原作者及上游贡献者提供的 Snapdragon X Elite macOS 启动、驱动和 Linux 构建基础。

本 fork 的源码树、构建脚本、文档和默认配置均以 **ASUS Vivobook S 15 S5507QAD** 为主目标，并保留 Linux-only 构建方式；Lenovo Yoga Slim 7x 仅作为上游参考和回归基线。

此外，本项目建立在 UniXNU、DarwinBoot、Snapintosh、macOS-DroidVM、xnulinux、NativeMetal、Mesa 和 Apple 开源 XNU 等工作的基础上；完整来源说明见 [NOTICE](NOTICE) 与 [tools/fetch-refs.sh](tools/fetch-refs.sh)。

本项目原创代码以 [MIT 许可证](LICENSE) 发布；第三方代码遵循各源文件声明的 MIT、BSD、APSL 或 GPL 许可。本仓库不包含任何 Apple、Qualcomm 或 ASUS 二进制文件。
