# 工作原理

**简体中文** · [繁體中文](../zh-TW/architecture.md) · [English](../en/architecture.md)

本分支的主目标是 **ASUS Vivobook S 15 S5507QAD**：X1E-78-100、32 GB、Adreno X1-85、2880×1620 OLED、无触摸屏、主动散热。Lenovo Yoga Slim 7x 是上游基线，只用于对照同一套通用代码和回归测试。

## 启动链

```text
按下电源
  └─ 原厂 UEFI（Gunyah 位于 EL2）
       └─ 内置 NVMe ESP：EFI/UniXNU/UniXNU.efi
            └─ DarwinBoot.efi
                 ├─ 加载 kc-x1e.macho
                 ├─ 加载 ASUS ADT
                 ├─ 加载 trustcache / GPU addon
                 └─ ExitBootServices
                      └─ XNU（EL1，12 核三簇 SMP）
                           └─ ASUS 原生 kext + Apple kext
                                └─ launchd → WindowServer → 桌面
```

UniXNU 菜单使用以下顺序：

1. `Windows Boot Manager`：默认项，继续链式启动原 ESP 上的 Windows 引导器。
2. `Ubuntu Linux`：继续链式启动原 ESP 上的 Ubuntu 引导器。
3. `macOS 27.3.1 26C91 (p16 primary, native GPU, USB4/TB4)`：当前 ASUS 主工作区。
4. `macOS 27.3.1 26C91 (p17 verification, native GPU, USB4/TB4)`：保留的升级验证区，使用独立 `.adt.2`。
5. 退出到固件启动管理器。
6. 重启。

## 机型适配层

`config/machine.env` 中的 `X1E_MACHINE=asus-vivobook-s15` 会在构建时驱动三处选择：

- `tools/stage1-kernel/build_x1e_adt.py`：生成 ASUS 的键盘、触控板和根 `compatible`，不生成触摸屏与 Yoga 刘海属性。
- `tools/stage1-kc/X1EMachineDefs.h`：选择 ASUS 的面板、固件目录和硬件能力宏。
- `tools/stage1-kc/build-kc-x1e.sh`：编译 ASUS 接线、固件路径和启动参数对应的 KC。

主要硬件差异：

| 子系统 | ASUS S5507QAD | 上游 Yoga 参考 |
| --- | --- | --- |
| 面板 | 2880×1620，340×190 mm，无刘海/触控 | 2944×1840，90 Hz，有触控 |
| 键盘 | GENI `0x00B94000`，I²C `0x3A`，0B05:4543，report `0x36/0x37` | GENI `0x00B80000`，I²C `0x3A`，048D:8987，`0x32/0x33` |
| 触控板 | GENI `0x00B80000`，I²C `0x15`，093A:3016 | GENI `0x00B80000`，I²C `0x2C` |
| USB | MP `0x0A400000`（右 A×2）、C `0x0A600000/0x0A800000`、TF `0x0A200000` | Yoga 三控制器表 |
| 音频 | 单 WSA 总线 `0x06B10000`，2× WSA884x，共用复位 GPIO12，2 声道 | 双 WSA 总线，4 扬声器 |
| 摄像头 | OV02C10 → CSIPHY4 → 完整 CSID0 → IFE0；无机械快门/LED | CSID-lite0 → IFE-lite0；有快照控制引脚 |

## 原生驱动

所有驱动仍是净室实现：Linux、Windows 驱动和 ACPI/设备树只作硬件规格参考，不把 GPL 驱动代码复制到 Darwin。

| 目录 | 驱动 | ASUS 状态 |
| --- | --- | --- |
| `native-nvme/` | X1ENVMeBlock | 实测：p16/p17 APFS、p18 iSC、写白名单与日志环 |
| `native-display/` | X1EGopDisplay | 实测：无刘海并进入桌面；默认 1440×810 精确 2× HiDPI 已通过；提供 1440×810、1600×900 与原生 2880×1620 三档 |
| `native-gpu/` | X1EAdreno* + NativeAdrenoMetalV2 | 实测：GPU Native 桌面与图形加速；Linux 重建的 Photos Color XR bundle 支持照片与 WindowServer |
| `native-input/` | X1EI2CHID | 实测：ASUS 基础键盘/指针可用；触控板手势、Fn 亮度/音量键与键盘背光已人工验证正常（2026-12-21） |
| `native-usb/` | X1EUsbXhci | 已实现 ASUS 拓扑，完整外设回归待验 |
| `native-wifi/` | X1EWifi | 实测：可扫描并关联 5 GHz；首次启动偶发 `en0`/radio 竞态 |
| `native-bt/` | X1EBluetooth | 启动参数已保留，实际使用待验 |
| `native-audio/` | X1EAudio + CoreAudio HAL | 实测：ASUS 单总线/双声道、universal HAL、CoreAudio 输入输出及扬声器输出正常 |
| `native-camera/` | X1ECamera + CMIO | 实测：ASUS 完整 CSID0/IFE0 取流正常；HFLIP/VFLIP 在传感器内校正 180° |
| `native-video/` | X1EVpu33 | 固件目录按 ASUS 路径构建；不改变当前主启动链 |
| `native-cdsp/` | X1ECdspNpu | 保留为上游实验路径 |
| `native-aes/` | X1ESoftwareAES、X1EEAN | 平台替换组件 |

## 无 Apple Silicon Mac 的构建与验证结构

```text
自备 IPSW
  ├─ DVM inputs ──► os.raw / SystemOS / AppOS / kernelcache / trustcache 输入
  ├─ DVM APFS 工具 + linux-apfs-rw
  │    ├─ 构造主 APFS 容器（System/Data/Preboot/VM/Update）
  │    ├─ 构造 iSC（xART/iSCPreboot/Hardware）
  │    └─ 合并 SystemOS cryptex、修复 cloneinfo_xid
  └─ Linux 编译链
       ├─ XNU + 原生 kext → KC/ADT/gpuaddon
       ├─ UniXNU + DarwinBoot → AArch64 PE/EFI
       ├─ cctools + 链接桩 → arm64e Metal 插件
       └─ clang/lld → arm64 HAL、supplicant、相机工具

离线目标修改：QEMU + linux-apfs-rw → p19/p20（不挂载宿主）
装载链验证：QEMU + AAVMF 读取真实 ESP → UniXNU → DarwinBoot → hand-off
硬件验证：ASUS 重启进入目标 KC；日志写 p20 尾部 512 KiB 环
```

Mac 不再是必需主机。目标 macOS 仅在进入桌面后使用系统自带的 `codesign` 激活本机系统扩展；这与“需要另一台 Mac 构建”是两件事。

## 安全设计

- `X1ENVMeBlock` 只允许写入 `X1E_NVME_SAFE_FIRST..X1E_NVME_SAFE_LAST` 内的 APFS/iSC 分区；找不到合格分区时整盘只读。
- 测试启动使用一次性 `BootNext`，保留 Ubuntu/Windows 启动项和文件。
- 离线写入工具（`qemu-apfs-install-files.py`、`qemu-apfs-gpu-install.sh`、seed 脚本）拒绝写入已挂载分区并校验结果；离线写 Data 卷后运行 `tools/apfs-repair-cloneinfo.py --repair`。
- `config/machine.env` 被 `.gitignore` 排除；每台机器必须独立生成身份与磁盘区间。
- native kext 在 KC 内使用确定性预留槽位；发布前的结构约束由 `verify_fileset_layout.py` 自动校验，不把历史绝对地址作为 ABI。
