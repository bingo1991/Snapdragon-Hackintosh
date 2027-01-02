# ASUS Vivobook S 15 移植与 Linux-only 工作流

**简体中文** · [繁體中文](../zh-TW/asus-vivobook-s15.md) · [English](../en/asus-vivobook-s15.md)

状态日期：2027-01-02。目标机：**ASUS Vivobook S 15 S5507QAD / X1E-78-100 / 32 GB / 2880×1620 OLED / 无触摸屏 / 主动散热**。

本分支的核心优化点是：**从系统盘构造到用户态构建都不依赖额外的 Apple Silicon Mac**。本页只把在 ASUS 或 Linux 宿主上验证过的结果标为“实测”，把“已构建/宿主模拟通过”和“未移植”明确区分开。

> **2027-01-02 当前基线**：内置 NVMe 已运行完整 macOS 27.3.1 `26C91`。当前 Linux 布局为 p12 ESP、p14/p15 Windows、**p16 主工作区（186.3 GiB）、p17 版本升级验证区（48.4 GiB）、p18 iSC、p19 Ubuntu**、p20/p21 恢复分区；p16 使用独立 APFS container/volume UUID，与 p17 不冲突。菜单为 Windows（默认）、Ubuntu、p16 主系统、p17 验证系统、退出、重启，不再保留 CPU 渲染项；下文的 p19/p20 历史记录把旧 27.2 分区编号沿用了下来，不能当作现布局。
>
> SoC 级优先项已进入同一组合 KC（`109 fileset / 14 native kexts`；关机修复后最新 SHA-256 `f955791a...`）：软件 AWDL 由 `awdl=1` 启用；`X1ECdspNpu` 配合前台 `x1e-npud` 已在 p16 实机 online/HMX；`X1EUsb4` 已编入并在 ASUS 默认项启用板级掩码 `0x3`（SoC Port 0/1）。ASUS EC 只读风扇遥测复用 `X1EI2CHID` 的 0x00B94000 GENI I²C 总线，实测 fan1/fan2 两组转速有效。USB-C DP 已实测 `3840×2160@60`，USB4 枚举两条 Thunderbolt/USB4 总线；p16 主工作区已完成 `x1e-verify-all`。GUI 关机现按 IOPM System Shutdown 意图转入 `PSCI SYSTEM_OFF`，关机兜底 12 秒，待下一次实机关机确认。

## 双分区工作模型（固定方案）

| 角色 | 分区 | 固化规则 |
| --- | --- | --- |
| 主工作区 | p16，186.3 GiB，26C91 | 所有日常修改、构建用户态、离线写入和回归都在 p16 进行；允许被下一版 27.3.x 原位升级 |
| 升级验证区 | p17，48.4 GiB，26C91 | 保留已验证的系统状态；自动化部署默认只读使用，只有明确升级验证时才允许整容器备份后替换 |
| 引导隔离 | ESP `EFI/UniXNU` | p16 与 p17 使用不同 APFS container/System/Data/卷组 UUID；两者共享同一 KC/trustcache/GPU addon，以主 `.adt` 与验证 `.adt.2`（`adt=2`）分别匹配 |

每次修改先在 p16 验证；p17 用于确认基线可启动或在 p16 回归失败时对照。常规 KC 构建默认读取 p16 的受保护环境文件，p17 的受保护环境文件只用于验证项或版本升级。此机制不改变 Windows/Ubuntu、GPT 或 `BootOrder`。

## 1. 当前结论

<p align="center">
  <img src="../../.images/info.png" alt="ASUS Vivobook S 15 实机运行 macOS 27 的关于本机与系统信息截图" width="100%">
</p>

<p align="center">
  <sub>ASUS Vivobook S 15 实机运行 macOS 27：产品名与 Qualcomm CPU 已显示；兼容性“名称”字段暂时保留 MacBook Pro。</sub>
</p>

| 项目 | 证据等级 | 当前结论 |
| --- | :---: | --- |
| GPU Native 进桌面 | ASUS 实测 | 菜单第 3 项（p16 主工作区）已进入桌面，Native Metal 图形加速工作 |
| 32 GB 内存 | ASUS 实测 | 系统信息识别 32 GB |
| 2880×1620 OLED 与显示模式 | ASUS 实测 | 物理面板 2880×1620@120；保留三档：默认 1440×810 精确 2× HiDPI（2880×1620 backing）、1600×900（3200×1800 backing）与原生 2880×1620 1×（不缩放，可能需在「系统设置 > 显示器 > 高级…」勾选「显示所有分辨率」）；1920×1080、2048×1152、2304×1296 及 1366×768/1280×720/2560×1440/2732×1536 不提供；LaunchAgent 默认值为 `--ensure 1440 810` |
| 可见设备名称与 CPU 品牌 | ASUS 实测 | “关于本机”大标题与系统信息“芯片”已显示 ASUS Vivobook S 15 / Qualcomm Snapdragon X Elite X1E-78-100；兼容性机型为无刘海的 MacBookPro17,1 |
| 内部 NVMe p16/p17/p18 启动 | ASUS 实测 | p16 为 186.3 GiB 26C91 主工作区，p17 为原 48.4 GiB 升级验证区，p18 为 iSC/日志环；p16/p17 UUID 独立 |
| 键盘与指针 | ASUS 实测 | GENI I²C 流修复后基础键盘与指针可用；触控板手势已手动验证正常；Fn 亮度/音量键与键盘背光已手动验证正常 |
| TimeSync / clocksyncd | ASUS 实测 | WindowServer/TimeSync 正常初始化；联网后系统时间、时区与状态栏时间正确。冷启动通过 PMK8350 `RTC_RW` 计数 + UEFI `RTCInfo` 偏移只读获取时间（缺失/非法时回退 2026-12-02 UTC 固定基准） |
| 电池健康 | ASUS 实测 | `system_profiler SPPowerDataType` 显示 `Condition: Normal`、`Maximum Capacity: 84%`、循环 54；`powerd` 可无写入错误地把 `02:battery-health` 写入易失 CHRP NVRAM 代理。跨启动持久化仍需 `IONVRAMController` |
| Wi-Fi | ASUS 实测 | 可扫描并关联 5 GHz 网络；首次启动偶有 `en0`/radio 竞态，重启后恢复。LQM 发布路径现报告 `LinkQuality : 100` |
| 音频 | ASUS 实测 | 单 WSA 总线、2× WSA884x、GPIO12 复位与 2 声道已生效；CoreAudio 默认输入/输出可见（2 通道、48 kHz），扬声器实机有声；WCD9385 MIC BIAS3 已驱动内置 DMIC 对，启动自检返回非零采样（`pk=577`，`nz=58367`） |
| 摄像头 | ASUS 实测 | OV02C10 → CSIPHY4 → CSID0 → IFE0 实机取流正常；传感器 HFLIP/VFLIP 将画面校正 180°，本地预览正向；X1E Camera CMIO 扩展已批准（`[activated enabled]`），`system_profiler SPCameraDataType` 列出 `X1E FaceTime HD Camera`（OV02C10），Photo Booth / AVFoundation 预览已于 2026-12-21 手动验证正常，`x1e-camsnap` 直采约 4 秒 ~60 帧（~15 fps，AE 正常）；FaceTime 本身尚未单独测试 |
| Photos / 壁纸设置 | ASUS 实测 | Photos Color XR GPU bundle 已从合并后的 NativeMetal/Mesa 源码带重新生成的 Photos XR 补丁重建（cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`），并安装到 p19 `/Library/GPUBundles/NativeAdrenoMetalV2.bundle`；trustcache 已更新，保留旧模块并仅加入新 CDHash；WindowServer 已在 `26B8125` 加载新 bundle 且 GPU 重置为 0，已登录会话中的图库缩略图视觉验证仍待完成 |
| USB-C×2 / USB-A×2 / TF | 部分实测 | USB4 默认启用 Port 0/1，实机显示两条 Thunderbolt/USB4 总线并最高标示 40 Gb/s；USB-C DP 已验证 `3840×2160@60`。TF 只到未命名的 `UsbEnumerationState=1` 节点，未完成 Genesys `1507:1889` 枚举；USB-A 外设回归待补 |
| ASUS 风扇/EC | 硬件读取已通过，稳定修正已编入 | Linux 通过 `/dev/i2c-7` 读取 I2C `0x76` EC；macOS 日志反复报告风扇 1≈2580–2640 RPM、风扇 2≈2280–2340 RPM。约半数轮询出现短暂 NACK，最新 KC 已接入合并逻辑：保留最近有效值两个失败拍，第三拍才过期。`debug.x1e_ec_fans` 与键盘/触控板仍需重启回归 |
| 隐私管理、定位、录屏权限 | ASUS 实测 | 移除对 `/usr/libexec/dasd` 的错误禁用后，隐私与安全性页面可直接打开，定位/录屏等权限项可管理。2026-12-23 locationd 日志显示系统级定位服务被关闭；备份 `/tmp/locationd-backup-093123` 后，向 `/var/db/locationd/Library/Preferences/ByHost/com.apple.locationd.<locationd-UUID>.plist` 写入 `LocationServicesEnabled=true` 并重启 locationd，天气从 `denied` 变为 `notDetermined` 并弹出定位授权提示。2026-12-23 10:29 已部署并验证 Apple80211 事件 15 扫描缓存修复：locationd 记录 `scanCache resultCount 25` 和 `@ClxWifi Fix ... acc 40.00`（此前为 `usableAps=0`/`nofix`）；天气应用层权限仍需登录桌面授予 |
| WorkBuddy、天气等 App | 部分处理 | Photos 可启动并保持运行；天气的 VFX 深度 mip 崩溃已由 TILE6_3 深度/模板 mip GPU bundle 修复，天气可启动并保持运行（探针 5 级 mip 全部通过）；天气定位方面，已开启系统级定位服务，天气现弹出 `notDetermined` 定位授权提示；Apple80211 事件 15 扫描缓存修复已构建、部署并验证（locationd 记录 `scanCache resultCount 25`、`usableAps 11`、`@ClxWifi Fix ... acc 40.00`）；天气应用层权限仍需登录桌面授予；本 ASUS 镜像未安装 WorkBuddy |
| Apple Account / App Store 登录 | ASUS 实测 | 2026-12-22 交互式 Apple Account 登录成功（`LinkQuality : 100`，`apsd` 收到 APNs 推送，`akd`/`accountsd` 保存账户），并在本机启用了查找我的 Mac（`findmydeviced` 保存 FMM 账户与 token，`CP_IsActivationLockAllowed = 1`）。`k27-deny-exec` 保留已签名的本地桥接 `/usr/local/libexec/x1e-absentd` 提供 MobileActivation 状态并返回干净的本地 `com.apple.MobileActivation.ErrorDomain` 错误；这不是 SEP 绕过，App Store 登录也已验证（可能存在界面显示类 bug，待排查），依赖 SEP/OIC 的 BAA/激活锁证明仍不完整 |
| 蓝牙 | ASUS 实测 | 安装 `x1e-bluetool` 替代 `com.apple.BlueTool` 并禁用 stock `BlueTool` 后，控制器报告 `State: On` 和有效地址；`bluetoothd` 已打开 `/dev/cu.BLTH`，BLE/Classic 扫描可发现附近设备。内核固件加载和 `/dev/cu.BLTH` 在用户态修复前已正常；Broadcom 多广播 VSC `0xFD4A`/`0xFD4B`/`0xFD4D` 已转换为标准 LE 广播 HCI，`bluetoothd` 广播启动成功 |
| 睡眠/唤醒 | ASUS 实测 | 2026-12-22 已实测 s2idle：合盖进入 s2idle，开盖或 30 秒定时器可唤醒回桌面；`machdep.x1e_sleep` 达到 `count=35 aborts=0 last_reason=lid(3)`（实测 `last_ms=6302`，定时唤醒 `30010 ms`）。默认参数启用 `x1e-sleep=1` 与 `idle-psci=0`；外设唤醒尚未覆盖 |
| 启动速度 / 失败恢复 | ASUS 实测 | `cs-native4k-skip=1` 与软件/SBSA watchdog 保持启用。当前 p16 主项参数为 986/1000 字节（含最大动态 RTC），p17 验证项为 992/1000 字节 |
| 外接显示 | USB-C 实测；HDMI 待测 | USB-C DP 已验证 `3840×2160@60`；HDMI 尚未完成外接显示实测 |

> [!NOTE]
> `radio request failed: -19` 是系统第一次请求开启无线电时 `en0` 还没注册的启动竞态。驱动之后仍会打印 `radio on applied` 并进入 stage 4；它不是 Wi‑Fi 硬件已损坏的证据。

2026-12-19 的关键启动修复：`timesync_local=0` 已让 `IOTimeSyncClockManager` 完成注册，但 `MacBookPro17,1` 的 `target-type=J293` 会被 Apple `IOgPTPPlugin` 映射到不存在的 `PMU tdev7` HID 温度传感器，导致 `IOTimeSyncgPTPManager::start` 中止。构建时清空该机型的 `TemperatureSensor` 映射后，gPTP/clocksyncd 正常注册并进入桌面；联网后 macOS 会校正日期、时区与状态栏时间。

2026-12-21 的 RTC、电池健康与文字控制台修复：`ArmDTPlatform::getGMTTimeOfDay()` 现在通过只读 PMK8350 `RTC_RW` 计数 + `x1e-rtc-offset=` 指定的 UEFI `RTCInfo` 偏移获取时间（p20 实测：APID 51，count + 1785720245 得到正确 UTC；缺失或非法时回退 2026-12-02 UTC 固定基准）。电池健康改用 `ArmDTPlatform::excludeList() = "('options')"`，让 `IODeviceTree:/options` 唯一解析为 `IODTNVRAM` 而不再被 `IOPlatformDevice` 遮蔽；`AppleSmartBatteryPack` 在同步注册前发布完整 `BatteryData`（`FullyCharged`、`Temperature`/`VirtualTemperature`、`StateOfCharge`、`FullChargeCapacity`、`AppleRawCurrentCapacity`、`InstantAmperage`、`AvgTimeToEmpty`）并设置 `BankCount=0`。ASUS 实测（KC SHA-256 `9c8cab161f1f13d0a919bb7679e23f4ce284abd9c1866d9cad191df0c4fd1e26`）：`system_profiler SPPowerDataType` 显示 `Condition: Normal`、`Maximum Capacity: 84%`（循环 54），`powerd` 可无错误写入易失 CHRP NVRAM 代理中的 `battery-health`；跨启动持久化仍需要 `IONVRAMController`。另外，XNU 补丁 `0049-x1e-vc-no-paint.patch` 与 `vc-no-paint=1` 保留 p20 日志环但跳过 framebuffer 文字绘制，避免 verbose 控制台绘制卡死；同时移除了在关中断上下文运行的 XHCI 寄存器钩子中的调试 `IOLog`。

2026-12-21 的热重启启动修复：Ubuntu 通过一次性 `BootNext` 热重启进入 macOS 时，DWC_usb3 控制器 `usb-host-tf` 偶发卡在 `AppleUSBXHCI::start`。`X1EUsbXhci` 现在在移交前执行 halt + HCRST（校验 HCRST 与 USBSTS.CNR 清零），对 `GSNPSID` 为 `0x5533` 的 DWC_usb3 核心补做 `GCTL` core soft reset，并修复轮询中断在 AppleUSBXHCI 反注册/重注册窗口提前清掉 `IMAN.IP` 的竞态；若 `start` 超时，看门狗会把控制器寄存器状态写入 p20 日志环。该构建（KC SHA-256 `3a4ad67f83aab487486369938eb53ee6869be8b2ab6725dd4fe28be2f22cf20b`）已在 ASUS 实测：Ubuntu 热重启后进入 macOS 桌面并可 SSH 登录。

2026-12-23 上游 USB4 第二阶段同步与 ASUS 适配：合并上游 `f8f8f0b`（下游 USB4 Router 发现、隧道 NVMe 块设备、ThunderboltIP E2E/2032 字节分片、EDID 驱动 DP 训练与交接、USB 存储占位）、`a8c95a6`（Wi-Fi 恢复保护）和 `fb2a5dc` 文档。ASUS DT 显示两个 USB-C 口正好对应 X1E80100 的 USB4 Port 0/1（PS8830 `0xB8C000`/`0xB9C000`、QMP `0xFD5000`/`0xFDA000`、DP0/DP1）；Port 2（`usb@a000000`、Router `0x15500000`）在 ASUS 上禁用。ASUS 的 `QcUsb4Filter8380.sys` 通过上游固件提取校验（40816 字节，SHA-256 `cd4f5929...`）。适配新增 `X1EUsb4Board.h`（`kBoardPortMask=0x3` 与板级设备名），把掩码校验限制到板级端口，允许 ASUS legacy 27.2 选择性构建，并在菜单新增 `macos-usb4` 项（`x1e-usb4=3`，955/1000 字节；默认仍为 `macos`）。`X1E_USB4=1` 构建成功（108 个 fileset 成员 / 13 个 native kext，`verify_fileset_layout PASS`）；默认与 ASUS 宏下的宿主测试均通过。已部署 KC SHA-256 `d37d86bccd19e0e81b762071b1e0997daa992bd2ed91f507829df645513293f5`、ADT `f70b0113c12cc1ce7acaad94518de05af2750054ff2b2faa477a4a5a35b1749f`、addon `3a0b69d50ae15d6df7e642a446c9d801f34e6b7e89390186bc636ae271a6942b`；备份 `build/esp-backup/full-ESP-20261223-105841`、`gpt-20261223-105841.bin`、`UniXNU-20261223-105841`。默认启动验证：`com.x1e.driver.Usb4` 已加载，`X1EUsb4RawMask=0`/`AllowedMask=0`，`debug.x1e_usb4_status boot_mask=0x0`，GPU 重置 0，显示/SSH/Wi-Fi 正常；`macos-usb4` 与真实 USB4 NVMe/DP/雷电硬件仍需设备验证。NPU 方面，上游 NPU 提交在 `c0d3d98` 已全部包含且之后无新提交；ASUS CDSP 硬件/固件一致（`qccdsp8380.mbn`/`cdsp_dtbs.elf` 及 Windows `CDSP/` dsp 文件），固件路径已适配到板级目录，但运行时仍限定 27.3/26C60，当前 27.2 未启用。

2026-12-21 的上游同步：将 `sqlsec/Snapdragon-Hackintosh` 的 `c0d3d98`（新增 35 个提交）合并到本地 `dev`；据此构建的 KC SHA-256 为 `a266af62e630f558046d726c4768f0f3dff123a12ed693c97d45c829885ae1b0`，已在 ASUS 实机启动验证。本次同步带来可选的 3 端口 USB4/Thunderbolt 4 驱动（`X1E_USB4=1`，启动参数 `x1e-usb4=7`）、圆角工具，以及上游 Metal AIR 编译器 pool/pack cache/A740 blit 改动；USB4 尚未在 ASUS 实机验证。新的上游用户态 Metal 前端功能随后已从合并后的 NativeMetal/Mesa 源码重建到 ASUS Linux GPU bundle，并在 ASUS 上由 WindowServer 加载（见下方 2026-12-23 Metal bundle 记录）。

2026-12-22 s2idle 睡眠/唤醒：`0050-x1e-root-powerchangedone-override.patch` 对 `IOPMrootDomain` 强制设置 `fPCDFunctionOverride=true`，因为 `OSMemberFunctionCast` 虚函数 override 探测在 clang arm64e/ptrauth 下会折叠成相等；此前它导致 `powerChangeDone()` 与 `sleepKernel()` 从未被调用。`0051-x1e-s2idle-wake-and-parking-fixes.patch` 修复 12 CPU 越界循环（`cpu_datap()` 断言）、为停靠线程增加迁移重试与原始 SPI IPI/SEV、在轮询循环期间屏蔽并清除全部 GIC SPI 且唤醒后恢复，并在进入睡眠和唤醒时刷新 p20 日志环。默认启动参数新增 `idle-psci=0`（让 secondary CPU 以 WFI 空闲并可被 IPI 唤醒）和 `x1e-sleep=1`（999/1000 字节；CPU 安全回退项保持不启用睡眠）。ASUS 2026-12-22 实测：`machdep.x1e_sleep` 达到 `count=35 aborts=0 last_reason=lid(3) last_ms=6302 total_ms=978373 last_irq=1023`；`pmset` 与内核日志显示多次 30 秒定时器唤醒（`30010 ms`）和开盖唤醒（`6302 ms`），唤醒后 `en0` 保持在线。最终清理构建（KC SHA-256 `702c94489434fbfed03faa8a07bf07847fac0691cee904475d2a741a3cfa8e6f`）默认启用 `x1e-sleep=1` 启动，并完成一次 9.403 s 的 s2idle 循环（`count=1 aborts=0 last_reason=keyboard(4)`）。当前唤醒源为轮询的合盖开关、电源键、内置键盘/触控板以及可选的定时器（`debug.x1e_sleep_max`）；s2idle 期间 SPI 被屏蔽，因此外接 USB/DP 唤醒及外接显示回归仍待完成。开盖后立即要求解锁属于本机 Lock Screen 设置；Wi-Fi 菜单/`networksetup` 可能在 `en0` 地址正常时仍报告未关联 SSID（Apple80211 关联状态上报限制）。

2026-12-22 启动速度与失败恢复修复：`0053-x1e-cs-native4k-threads-and-skip.patch`、`0054-x1e-cs-native4k-skip-published-only.patch`（来自 UniXNU-piano k27 0067/0070）新增 `cs-native4k-skip=1`，并且只标记由该跳过路径发布的签名。p20 实测：`map_and_slide_2_np pid=1 files=83 mappings=104 enter` 从 `t=27.72 s` 提前到 `t=3.28 s`；launchd boot-mode 为 05:04:13.438，内核 `boottime` 为 21:04:11（约 2.4 s），SSH 约在 `boottime` 后 20 s 可达；p20 报告 `code-signature pre-hash skipped (cs-native4k-skip=1): 452 files, 7131 MiB not hashed (110194 4 KiB pages accepted without a hash so far)`。代价：这些文件的 4 KiB 页内容不再与 16 KiB 页签名哈希比对；code directory、cdhash 与 trust-cache 校验仍执行，移除 `cs-native4k-skip=1` 或改用 `cs-native4k-threads=6` 可恢复完整校验。为压进 997/1000 字节默认 `macos` 参数，移除了默认值已为 1 的 `x1e-wifi`、`x1e-wifi-irq`、`x1e-bt-irq`。`0052-x1e-boot-hardware-watchdog.patch` 让 `x1e-boot-wdog=<secs>` 在 `EARLY_BOOT` 同时武装原有 PSCI 定时器与 ARM SBSA GWDT（refresh `0x1C840000` / control `0x1C850000`，45 s offset），并每 5 秒由内核心跳续期；macOS 侧安装 `tools/stage1-kc/native-display/x1e-display-ready.sh` 与 `org.x1e.display-ready.plist` 到 `/usr/local/libexec` 和 `/Library/LaunchDaemons`，daemon 最多等待 30 秒让 `debug.x1e_boot_wdog` 就绪，要求 WindowServer/DPU flip 连续 5 次、每次间隔 5 秒稳定，再写 `debug.x1e_boot_wdog=0` 同时解除软件与硬件 watchdog。正常启动实测日志：`GWDT armed (offset=45 s, ...)`，随后 `GWDT disarmed` 与 `disarmed cleanly (was 300 s)`；失败测试使用 `x1e-boot-wdog=60 x1e-boot-wdog-hold=1`，日志记录 `[x1e-boot-wdog] TIMEOUT (60 s) without disarm -> flushing klog & PSCI SYSTEM_RESET`，随后自动回到 Ubuntu（`BootCurrent: 0002`、`BootOrder: 0002,0001`、无 `BootNext`）。最终干净 KC SHA-256：`7e943c7a3c46c1bd18403ea5812cbea25039d8c0c26a6b46ab619c316aee753b`。该机制覆盖 XNU `EARLY_BOOT` 之后的卡死（包括 dyld、launchd、WindowServer）；`EARLY_BOOT` 之前或固件/DarwinBoot 阶段的卡死仍依赖固件/硬件看门狗复位或回退启动项。

2026-12-22 PerfPowerServices 与快速启动音频自动拉起修复：ASUS 的 Data 卷缺少 `/Library/Preferences/com.apple.powerlogd.plist` 中的 `SMCMonitorCadence=0`，导致 `PerfPowerServices` 卡在 `PLSMCMetricsAgent getAllKeys -> SMCGetKeyFromIndex` 自旋（实测 99.6% CPU，30 秒观测时累计 CPU 时间约 12:43）。写入 `SMCMonitorCadence=0` 并重启该 job 后，30 秒平均 CPU 降至 0.067%；`tools/macos/x1e-powerlog.sh enable` 现在会对运行中的 job 执行 kickstart，`x1e-powerlog.sh guard 8 4` 实测平均 CPU 为 0.00%。快速启动时 LaunchDaemon 可能在 `X1EGopDisplay` 注册 `debug.x1e_adsp_pas` 之前运行，导致 `x1e-audio-auto.sh` 报 `unknown oid`；现在最多等待 30 秒，下一次启动已自动把音频拉到 `st=70 hal=1`（exit 0）。实测备注：尚无控制台用户登录时，`audiomxd` 可能以高 CPU 重试 `BTAudioRoutingRequest`（`No user logged in`）；自动登录/控制台会话注册后，它与 `audioaccessoryd` 同步，并在 10 秒观测窗口内降到 0% CPU，`configd` 与 `PerfPowerServices` 同期也为 0%。

2026-12-22 Apple Account 与查找我的 Mac：ASUS macOS 27.2 上交互式 Apple Account 登录成功（实测 `LinkQuality : 100`、`apsd` 收到 APNs 推送、`akd`/`accountsd` 保存账户）。`k27-deny-exec=/usr/libexec/mobileactivationd,...` 将 `mobileactivationd` 映射到已签名的本地桥接 `/usr/local/libexec/x1e-absentd`（`launchctl print system/com.apple.mobileactivationd` 显示 `state = running`、`runs = 1`、`last exit code = (never exited)`）；桥接对 `issueClientCertificateWithReferenceKey:options:completion:`、`issueDCRT`/`issueUCRT` 与证明请求返回干净的本地 `com.apple.MobileActivation.ErrorDomain` `-1` 错误，避免 NSXPC 丢弃回复。这只是本地 MobileActivation 状态桥接，不是 SEP/激活绕过；由于缺少 SEP/BAA，高级激活锁/丢失模式抹除证明仍可能不完整，查找我的 Mac 不应作为唯一防盗手段。查找我的 Mac 于 22:52:16 启用：`findmydeviced` 记录 `Enabling Find My Mac`，保存 FMM 账户与 token，并报告 `FMMCanBeEnabled returning TRUE` / `CP_IsActivationLockAllowed = 1`；之后没有禁用或移除账户记录。此前本地 `ODRecordVerifyPassword` 失败属于本机 Mac 账户认证检查，未阻止启用查找我的 Mac，也不是 Apple 服务器认证导致。App Store 登录也已验证；是否存在界面显示类 bug 仍待排查。`tools/macos/x1e-apple-account-check.command` 用于收集用户侧验证所需状态和日志。

2026-12-23 启动画面清理：`patches/efi/darwinboot-quiet-handoff.patch` 避免 DarwinBoot 正常路径的 `Print`/`DEBUG` 文本出现在 UEFI 控制台（启动参数 `x1e-dboot-log=1` 可恢复），并从 `Entry.S` 移除交接绿色条；XNU `0055-x1e-quiet-early-boot-screen.patch` 默认关闭早期 framebuffer 进度条（`x1e-early-fb-progress=1` 可开启 C 侧进度条）并保留早期崩溃画面；`X1EGopDisplay` 将启动 framebuffer 清屏从深蓝色改为黑色。ASUS 实测（DarwinBoot SHA-256 `d731b329b0180032454b8a1efe0197671f101c28872000e3ba9354e526f06658`，KC SHA-256 `ee1e66261a7263596fdd951e1898f374a9b833ff23b1b47e231611a95dc92f0d`）：启动顺序为 UniXNU 菜单 → 黑屏 → Apple 启动页，不再出现交接文字、彩色色带、蓝屏或绿色条。这是画面清理，不是启动提速（从重启到 SSH 实测约 22–26 秒，含 UniXNU 8 秒菜单超时）。保留 macOS 登录时自动恢复应用窗口时，登录过程中仍可能短暂闪出一个被恢复的应用窗口；关闭登录自动恢复可消除该闪现，本次按要求未修改。

2026-12-23 ASUS 内置 DMIC 采集修复：此前 VA macro 只采到纯零，因为 WCD9385 MIC BIAS3 供电和 SoundWire CSR 接口从未启用。`X1EAudioEngine.h` 现在会投票 `bobb1`（`vreg_bob1`）3.6 V HPM 电源，配置 LPI TX/RX SoundWire 引脚（gpio0-5），通过 `lpasscc` TX CGCR 复位（`0x06EA0000 + 0xC010`）拉起 TX macro `0x06AE0000` 与 `swr2` `0x06D30000`，在 TLMM GPIO191 上给 WCD938x 复位脉冲，执行 WCD938x `io_init` 和 1.8 V MIC BIAS3 使能序列，并补上缺失的采集 MFC（`0x6031`）模块/配置以及 VA-SWR 分频/复位和 DMIC 时钟/PGA 顺序。ASUS 2026-12-23 实测（KC SHA-256 `b38aaee9b7ecc67fd1478f1015074dc1eb3b37123cecf481461aa628e4bc171f`，ADT `552e18f857844fba8c8fd5ee26ae347bfb6b0c748978757ad277ee6730652463`）：`wcd(dev=1,id=0x1170223,err=0,bias=1,swr=0x4)`、`gs=0x3ff`、`rail=0xf`，启动自检 `mic(ok=1,rd=65/61,pk=577,mn=71,nz=58367)`，实时 `debug.x1e_audio_ctrl=2` 探测 `mic(ok=1,rd=128/120,pk=345,mn=51,nz=56372)`，`periodErr=0`，GPR 读超时为 0。

2026-12-23 上游 Metal 前端 bundle：已刷新并重建 NativeMetal `f884d7e` + 当前 `NativeMetal-x1e-v59.patch`（补齐末尾缺失的 hunk 上下文）+ `NativeMetal-x1e-compat.patch`，以及 Mesa `85fda3b` + 当前 `mesa-85fda3b-x1e-ir3.patch`。`build-bundle-linux.py` 现在在 Linux 上重新生成 AIR/PM4/frontend 源码，编译 AIR 编译池、pack cache、动态 threadgroup 特化和 A740 blit 改动并链接 bundle；Photos XR 补丁已针对新生成的前端重新生成（SHA-256 `77510bcda14448f3c557326f7edcacb9fe80399c02d910f88646f695d4d2c08d`）。已安装 Photos XR bundle cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`（二进制 SHA-256 `cecf488d1f0ffa00981ffd1b61a5d85f2c45c3e13476baf824d53e96582cc294`），trustcache SHA-256 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`（保留旧模块并新增 CDHash）；非 XR 构建 cdhash `0f80311dafd44e07ffb8bdfaaf24b3ecde73fd9c`。ASUS `26B8125` 启动验证：WindowServer 已加载新 bundle，日志出现 `CA_FORCE_TRIPLE_BUFFERED_LATENCY set`、`nmv2-cache-init mode=dir`、`nmv2-air-cache ... cold=30`、`nmv2-pass-emit submits=1536`，且 `X1EGpuResets=0`、`X1EGpuRecoveryFailures=0`、`X1EGpuPoisoned=No`、`X1EPresentLatch timeouts=0`、`X1EDpuUnderrunCount=0`；登录窗口阶段启动检查的 GPU 重置为 0；控制台登录并启动 Photos/Safari/Codex 后，WindowServer 继续正常渲染，观察到 1 次已自愈的 GPU 抢占超时（`X1EGpuResets=1`、`X1EGpuRecoveryFailures=0`、`X1EGpuPoisoned=No`、`X1EGpuPreempt dead=1 tmo=1`、`X1EPresentLatch timeouts=0`、`X1EDpuUnderrunCount=0`），随后数分钟无崩溃、无新增重置；已登录会话中的 Photos 图库目视确认及 ASUS Metal 跑分仍待完成。

2026-12-23 天气深度/模板 mip 修复：Weather 创建 16x16 四级 mip 的 `Depth32Float_Stencil8` TILE6_3 纹理时崩溃（`newTextureWithDescriptor:` 返回 nil 并报 `tiled63_depth_mips_unsupported`，随后 VFX `TexturePool.swift:62` fatal error）。`NativeMetal-x1e-weather-depth-mips.patch` 增加 TILE6_3 深度/模板 mip 布局、D32F/S8 分平面视图和逐 mip 深度附件定位，并放宽 Rust 视图校验以接受子级 D32F/X32_Stencil8 分平面视图；`build-bundle-linux.py` 现在通过 Linux Rust 工具链从源码重建 `native-metal-v2-ffi`。重新生成的 Photos XR 补丁固定前端 SHA-256 `77510bcda14448f3c557326f7edcacb9fe80399c02d910f88646f695d4d2c08d`。已部署 bundle cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`（二进制 SHA-256 `cecf488d1f0ffa00981ffd1b61a5d85f2c45c3e13476baf824d53e96582cc294`），trustcache SHA-256 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`。首个探针（bundle cdhash `c7b3bca9050c42db7a17a31298d85eb41f9b6fec`）已验证 16x16 D32S8 mip 纹理创建、D32F/X32_Stencil8 分平面视图及合并深度+模板 mip0 渲染通道，但 mip1 子视图仍被 Rust 校验拒绝。带 Rust 修复的构建与 `06095ac` bundle 已于 02:47 部署；之后重启主机失联，最终探针及 Weather 启动验证仍待完成。 下一次启动并登录控制台后（2026-12-23 09:07），对 bundle cdhash `06095ac` 的最终探针通过全部 5 级 mip（16x16、8x8、4x4、2x2、1x1；所有命令缓冲 `rc=0`），Weather 启动并持续运行超过 2 分钟，未产生新的 DiagnosticReports 崩溃报告。Weather 仍会记录非致命的 `MTLBinaryArchive is unsupported`（-5）/ renderbox precondition 故障，与上游 main 相同。

2026-12-30 上游同步（源码与宿主验证；ASUS 实机重打待做）：fork 在已合并 PR #1（`4069455`）的基础上，将上游 `287888c`（相对 `fb2a5dc` 的 73 个提交）合入 `sync/upstream-287888c`。合并保留本分支的 Wi-Fi 事件 15/55、ASUS USB xHCI/DWC3 拓扑、ADT identity 与固件路径，以及不启用 XNU `0026` 和 `dev-no-assertions` 的选择；同时纳入 Metal 修复（Bitcode v1、HEIC 预览、bicubic→LINEAR、非对齐行拷贝、资源完成/缓存/GL 深度与 `loop-fmad`）、运行时 CPU 拓扑与 ADT 校验、电池策略、USB4 晚枚举/P0 方向与 xHCI 接收策略。`build-bundle-linux.py` 现在从 NativeMetal `f884d7e` 导出干净源码到构建目录并整套打 v59/compat/fix-*/weather 补丁，Mesa 只补缺失的 ir3/loop-fmad 并在变化时重编；新生成前端 SHA-256 为 `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db`，Photos 补丁已基于该真实前端重建并 clean-apply 验证。`tools/update.py` 事务化更新工具已合入，但对 ASUS 多启动项布局仍需先只读预览验证。宿主测试通过：CPU 拓扑、电池策略、Type-C DP、USB poll/Rx、P0 方向（非 ASan 30/30）、Wi-Fi 三组、GPU route/2m/slumber、`tools/test_update.py`、NVMe 晚枚举模拟、free-wakeup；`test_memlat` 需要 aarch64 宿主，`test_p0_orientation` 的 ASan 运行存在环境性偶发段错误。以上均为源码合并和宿主验证，尚未在 ASUS 上重打 KC/GPU bundle 或实机启动；上游未合入的 `fix/panic-wait-and-user-pac` 与 `fix/gpu-firmware-required` 仍作为后续项（后者须改造成尊重 `FWDIR/FW_BOARD_DIR`）。

2026-12-31 ASUS 整合构建：以 fork `main`（`18ac4fe`）为基础，合入 15 个适用的通用上游修复，并保留本地独有改动。UniXNU 菜单顺序为 Windows、Ubuntu、GPU Native、CPU 60 Hz、可选 USB4；IOResources 与 NVMe 逐请求日志改为显式开关，蓝牙按已验证方案在内核发布 `/dev/cu.BLTH` 后由 `org.x1e.bluetool` 接替。重新构建的 KC 已包含 `X1ECamera`（SHA-256 `c31da5384146860291c1143e59d733af7b748fcb654f3c1ff71bd01b79c91344`，106 个 fileset 成员、12 个 native kext），ADT 使用 `lp-sip0=2051`（SHA-256 `03ee0766b7cefb1844120792c7a78a6940ce6fd96ff1ceb146fea2b21831f5b4`），`verify_fileset_layout` 通过。KC、ADT、菜单以及匹配的 BlueTool、MobileActivation、显示 watchdog 和音频自动拉起用户态已备份后写入内置 ESP 与 p19；为保证首次启动回归稳定，保留现有 GPU bundle。ASUS 实机启动验证待执行。

## 2. ASUS 与上游 Yoga 的硬件差异

| 子系统 | ASUS S5507QAD | 上游 Yoga Slim 7x |
| --- | --- | --- |
| 面板 | 2880×1620，340×190 mm，无刘海、无触控；提供 1440×810、1600×900 与原生 2880×1620 三档（原生模式可能需勾选「显示所有分辨率」） | 2944×1840，90 Hz，有触控与刘海 |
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
- `tools/stage4-native-metal/build-bundle-linux.py`：从 NativeMetal `f884d7e` 导出干净源码到构建目录并整套打 v59/compat/fix-*/weather 补丁，再重新生成 AIR/PM4/frontend 源码，通过 `deps/native-metal/tooling` 的 cargo + `llvm-objcopy` PAC 重命名重建 arm64e `native-metal-v2-ffi` Rust 静态库，用 Linux clang 编译 C/C++/ObjC++ 单元并通过 `link-bundle-linux.py` 链接 `NativeAdrenoMetalV2`；Mesa 只补缺失的 ir3/loop-fmad 并在变化时重编。`--photos-xr` 时应用针对新前端（SHA-256 `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db`）重新生成、适配 ASUS `&BGA/&RhA` 表面路径的 Photos Color XR 补丁，并在 `26B8125`/`26C60` 对系统照片和 WindowServer 启用 XR 表面。
- `tools/stage4-native-metal/link-bundle-linux.py`：用 cctools、Mesa 静态库和精确符号桩链接 `NativeAdrenoMetalV2.bundle`，再刷新 ad-hoc CodeDirectory。
- `tools/add-gpu-bundle-trustcache.py`：把 bundle 中所有 Mach-O slice 的 CDHash 加入 KC trustcache 的本地模块。

### 音频、Wi-Fi 与相机

- **上游同步基线**：`sqlsec/Snapdragon-Hackintosh` 的 `c0d3d98`（35 个新提交已合并到本地 `dev`；ASUS 启动验证 KC SHA-256 `a266af62e630f558046d726c4768f0f3dff123a12ed693c97d45c829885ae1b0`）。本 fork 沿用其 HID 锁序修复、Metal 前端提交/回调修复、Adreno CP 修复、电池/SMC 脚本、可选的 3 端口 USB4/Thunderbolt 4 驱动（`X1E_USB4=1`、启动参数 `x1e-usb4=7`）、圆角工具以及 Metal AIR 编译器 pool/pack cache/A740 blit 改动；USB4 尚未在 ASUS 实机验证；新的上游 Metal 前端功能已于 2026-12-23 重建进 ASUS GPU bundle 并由 WindowServer 加载（见下方 Metal bundle 条目）。音频、显示和相机则保留上游实现，同时把 ASUS 的硬件差异隔离在机器配置宏中，避免维护一份分叉协议栈。
- **已按 ASUS 适配并纳入 KC 的模块**：`X1ECamera` 使用 OV02C10、CSIPHY4、完整 CSID0→IFE0 路径、单个 2.8 V 供电轨，并移除 Yoga 的机械快门/LED 假设；ASUS 模组相对 Yoga 旋转 180°，驱动在传感器内同时启用 HFLIP/VFLIP（`XWin=2/YWin=2/0x3820=0xB0`），因此预览、CMIO 与 AVFoundation 共用正确方向且 Bayer 相位不变。宿主测试在 Yoga 与 ASUS 配置下均为 `30/30 passed`。相机作为最后一个 native fileset；地址由确定性槽位分配器决定，不再要求与历史构建逐地址一致。p16 主区与 p17 验证项均启用 `x1e-camera=3`。
- **已移植的 Photos/壁纸兼容层**：上游 Photos Color XR 补丁已针对合并后源码生成的 ASUS 前端重新生成，并在 Linux 重建为独立 GPU bundle（Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`），安装到 p19 `/Library/GPUBundles/NativeAdrenoMetalV2.bundle`；trustcache 已更新，保留旧模块并仅加入新 CDHash。当前 `26B8125` 与上游 `26C60` 都会启用受限 XR 路径，其他系统构建自动回退原路径。WindowServer 已在启动时加载该 bundle 且 GPU 重置为 0；已登录会话中的 Photos 图库缩略图视觉验证仍待完成。
- **暂缓引入的上游项**：Hexagon NPU/CDSP 运行时仍仅适用于上游 `26C60`/27.3（`X1ECdspService.cpp` 校验 26C60 内核 banner/IOSurfaceRoot 布局，脚本要求 build 26C60），因此未在当前 27.2 `26B8125` KC 中启用；ASUS 的 CDSP 固件路径适配（`ASUSTeK/vivobook-s15` 与 Windows `CDSP/` dsp 文件）已准备好，供未来 27.3 构建使用。26C60 实验内核配置和只适用于 Yoga 面板的 Dynamic Island/90 Hz 代码也暂缓。上游 `0047-dev-no-assertions` 在 ASUS 上两次进入 launchd 阶段后停滞，补丁保留在仓库中但默认不启用，需单独回归后再决定。
- `tools/stage5-wifi/build-supplicant-macos.sh`：在 Linux 交叉编译 macOS arm64 `wpa_supplicant`，并随 addon 提供离线安装脚本。
- `tools/stage1-kc/native-audio/hal/build-hal-linux.sh`：在 Linux 构建 universal `arm64 + arm64e` 的 `X1EAudio.driver`，并生成带 `Info.plist`/`CodeResources` 专用槽的 ad-hoc CodeDirectory。
- `tools/stage5-camera/build-macos.sh` 与 `cmio/build.sh`：在 Linux 交叉编译相机工具、查看器和 CMIO 扩展。
- 目标 macOS 内的 `codesign` 仅用于本机 ad-hoc 签名和系统扩展激活；不需要第二台 Mac。

音频 HAL 的 Linux 交叉构建已补上 `arm64e` slice，并修正了尾页哈希规则：XNU 与 Apple `codesign` 对最后一个不足一页的页只校验 `codeLimit` 以内的实际字节，不会先补零。实机已确认扬声器、内置麦克风非零采集、摄像头本地取流和 180° 方向校正；重建后的 Photos XR bundle 已在 `26B8125` 由 WindowServer 加载，已登录会话中的图库缩略图验证仍待完成。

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

上游新增的 `tools/update.py` 可事务化更新 ESP 与 macOS 用户态组件，默认只读预览；在 ASUS 上先核对它保留 `unixnu-asus-vivobook-s15*.toml`、Ubuntu/Windows 启动项和一次性 `BootNext`，确认后再加 `--execute`。

### 可复现性

仓库中的代码、文档、提交历史和脱敏日志摘要构成可复现的权威状态。每台机器都在自己的 Ubuntu 中生成 `config/machine.env`，不要提交或传播密码、私钥、IP、`machine.env`、固件或 IPSW。

## 已知未修问题（2026-12-23）

- **登录时闪一下已恢复的应用窗口**：保留 macOS 应用窗口自动恢复时，登录会恢复上次运行的 13 个应用（`~/Library/Group Containers/group.com.apple.loginwindow.persistent-apps/persistantApps`），某个已恢复窗口（例如网易云音乐）可能被提前置前约 1.5 秒，随后才被 `WindowManager` 移回桌面后面。GPU 重置为 0，这是 macOS 登录/TAL 恢复顺序行为，不是启动画面补丁导致。用户选择保留应用恢复，因此问题保持未修；可选方案（隐藏启动已恢复应用或关闭登录自动恢复）均未采用。
- **调度中心小组件闪烁与液态玻璃残留**：三指上滑进入调度中心时，桌面左侧三个小组件（日历、天气、照片回忆）会一闪一闪；下滑退出后仍停留在半透明液态玻璃状态，轻点桌面触发重绘后才恢复正常。ASUS 2026-12-23 实测：GPU 重置 0、`X1EGpuPoisoned = No`、NotificationCenter/GPU 无报错；怀疑是退出 Exposé 后 `WindowManager`/SkyLight 的 backdrop 或重绘状态问题，仍待修复。
- **App Store 界面显示问题（待补充）**：ASUS 上 App Store 已验证可以登录，但可能还存在界面显示类 bug；目前缺少截图/复现描述，待进一步定位。
- **天气深度/模板 mip 修复、定位与权限（2026-12-23）**：Weather 的 VFX 崩溃（`tiled63_depth_mips_unsupported` -> `TexturePool.swift:62`）已由 `NativeMetal-x1e-weather-depth-mips.patch` 和 bundle `06095ac` 修复；无头探针全部 5 级 mip 通过（`rc=0`），Weather 启动并持续运行超过 2 分钟且无新崩溃报告。Weather 仍记录非致命的 `MTLBinaryArchive is unsupported` / renderbox precondition 故障。定位服务此前被系统级关闭（locationd 拒绝可执行文件）；备份 `/tmp/locationd-backup-093123` 后，向 `/var/db/locationd/Library/Preferences/ByHost/com.apple.locationd.<locationd-UUID>.plist` 写入 `LocationServicesEnabled=true` 并重启 locationd，Weather 从 `denied` 变为 `notDetermined`，现已弹出定位授权提示。更深的实测原因：`airportd` 的实时扫描以 `error=0` 完成并更新自身扫描缓存，`locationd` 也记录 `WifiScan, executed ... n 17/18`，但之后 `locationd` 从未收到 `com.apple.coreWLAN.notification.scanCache`，也从未执行 `WifiLoc, processScanResult`/`@WifiFlow`（初始为 `@WifiFlow aps in 0 ... usableAps 0 ... nofix`），复现上游 issue #77。上游 OPPO Pad Mini PR #13（macOS 27.3 / IO80211 26C5035r）发现 `airportd` 单独处理 Apple80211 事件 15（`SCAN_CACHE_UPDATED`），并在成功扫描且 BSS 刷新后先发事件 10 再发事件 15、且只在完成时计入扫描覆盖，从而修复 Maps/Weather。该修复已移植到 `tools/stage1-kc/native-wifi/X1EApple80211.cpp`，并把事件 15 延后 100 ms（`e6cbc57`）发送，确保 `airportd` 先读完 `kScanResult` 刷新 CoreWLAN 缓存再通知 locationd。已部署 KC SHA-256 `8a923aeccde404cd482f116515cc419c4c7f0c37cf8186727fff45ae48cf35bf`、ADT `16271623be37b02f43d135699ec7eaa42c32a3f08ecbec78ba9852b6a63884f5`，trustcache 未变 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`；ESP/GPT 备份 `build/esp-backup/full-ESP-20261223-102819`、`gpt-20261223-102819.bin`、`UniXNU-20261223-102820`。**ASUS 2026-12-23 10:29 实测通过**：内核环出现 `a80211: event 15 (0 bytes) -> 0`；`airportd` 记录 `_bsd_80211_event_callback: SCAN_CACHE_UPDATED/15 (en0)`；`locationd` 记录 `WifiService, event ... scanCache, resultCount, 25`、`WifiLoc, processScanResult, aps, 25`、`@WifiFlow aps in 25 cleaned 25 usableAps 11 maxAge 20.1`、`compute 11 hacc 40.0 conf 80`、`@ClxWifi Fix 1 ... acc 40.00` 和 `outcome fix`；更早一次 `resultCount 1` 的通知也给出了 `acc 60.00` fix。本次启动没有新的 `locationd` 崩溃。Weather 的应用层定位权限仍需登录桌面点 Allow；用户已恢复自动加入，重启后已自动连上 B0514。
- **启动时 Wi-Fi 自动加入竞态（2026-12-23 分析）**：02:47 启动时 `X1EWifi` 已挂载 `en0` 并在 02:47:57 达到 stage=4，但 airportd 在 02:48:01/10/13 的自动加入尝试均以 `error=(37 'driver not available'), reason=DriverUnavailable` 中止；02:49:01 的 60 秒后台扫描成功（41–49 个结果）却未重新触发加入，02:58:21 的息屏重试也以 `DriverUnavailable` 中止。更早的 02:34 和 02:41 启动在 airportd 启动约 8–9 秒后成功自动加入 B0514，因此这是首次启动时自动加入/驱动就绪的时序竞争。此外 `/Library/Preferences/com.apple.wifi.known-networks.plist` 当前为 B0514 保存了 `AutoJoinDisabled => true`（airportd 在 09:05:57 记录 `Auto-join disabled state changed`），因此在 Wi-Fi 设置中重新开启“自动加入”之前，B0514 不会自动连接。
- **登录后 GPU 抢占超时自愈（2026-12-23）**：登录窗口阶段的启动检查为 `X1EGpuResets=0`；控制台登录并启动 Photos、Safari、Codex 后发生 1 次 GPU 抢占超时（`X1EGpuPreempt dead=1 tmo=1`），自愈后为 `X1EGpuResets=1`、`X1EGpuRecoveryFailures=0`、`X1EGpuPoisoned=No`；WindowServer 继续渲染，`X1EPresentLatch timeouts=0`、`X1EDpuUnderrunCount=0`，之后重置计数保持 1。这与上游 Yoga 曾出现的已自愈抢占超时属于同类现象；继续观察重建后的 Metal bundle 是否复发。

## 下一步优先级

首先在 ASUS 上重打 KC/GPU bundle，并用一次性 `BootNext` 验证本次上游合并，再继续以下硬件项。

1. 完成 USB-C×2、USB-A×2、TF 与 DP 回归，并移植 ASUS EC/风扇遥测。
2. 排查关机卡住问题，并建立 `swap_wait` 与 ASUS 性能/流畅度基线。
3. 实现 `IONVRAMController`，补齐跨启动 NVRAM 持久化（含电池健康）。
4. 登录桌面，授予天气定位权限并验证深度 mip 与 CoreLocation 修复后的启动/定位行为；运行 ASUS Metal 跑分并完成 Photos 图库缩略图验证；单独验证 FaceTime，并跟踪上游 CoreLocation issue #77。
5. 保留本地 MobileActivation 桥接（`x1e-absentd`）；Apple Account 登录与查找我的 Mac 已验证，而依赖 SEP/OIC 的 BAA/证明、高级激活锁仍不完整，App Store 可能存在的显示类问题也待排查。
