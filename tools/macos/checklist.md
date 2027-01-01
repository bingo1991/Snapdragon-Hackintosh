# ASUS Vivobook S 15 macOS 验证清单

适用机型：ASUS Vivobook S 15 S5507QAD（Snapdragon X Elite X1E-78-100，32 GB，2880×1620，无触控屏）。

UniXNU 菜单第 1 项是默认的 Windows，第 2 项是 Ubuntu。验证 macOS 时选第 3 项 **macOS 27 (native GPU)**；如果这一步失败，再选第 4 项 **macOS 27 (CPU graphics, 60 Hz)** 做对照。每次只改变一个外部条件，方便定位问题。

> 本清单是后续对照与推进的唯一跟踪文档：先看第 0 节确认与上游 Yoga 的差距，再按 0.1 的优先级推进；每完成一轮实机验证，更新对应勾选与状态。

## 0. 与上游 Yoga Slim 7x 的功能对照

基线为上游 sqlsec/Snapdragon-Hackintosh 的 Yoga Slim 7x（83ED，32 GB）。标记：✅ 实测可用 · 🔧 调试中/部分可用 · ⏳ 未验证 · ➖ 无此硬件。“ASUS 特有”表示上游没有对应硬件或路径。

| 功能 | 上游 Yoga（基线） | ASUS 现状 | 说明 / 优先级 |
| --- | :---: | :---: | --- |
| Oryon CPU（3 簇 12 核） | ✅ | ✅ | 一致 |
| Adreno X1-85 GPU Native | ✅ | ✅ | 新 KC + 15 个上游补丁 2027-01-01 实机 PASS（进桌面、WindowServer + NM-V2 合成、约 21 分钟无 panic）；后续做长时稳定性复验（P0） |
| 32 GB 内存 | ✅ | ✅ | 一致 |
| 内建 OLED | ✅ 2944×1840 90 Hz，触控+刘海 | ✅ 2880×1620 120 Hz，无触控/无刘海 | ASUS 特有面板；目标是 1440×810（精确 2×）、1600×900（2× backing）与原生 2880×1620（1×）三档；1920×1080、2048×1152、2304×1296 不再恢复 |
| 键盘 / 触控板 | ✅ | ✅ | ASUS 特有 GENI 地址；Fn 亮度/音量与背光可用 |
| 触摸屏 | ✅ | ➖ | 本 SKU 无触摸屏 |
| NVMe / APFS 启动 | ✅ | ✅ | p19 根盘 + p20 iSC/日志环 |
| USB（xHCI） | ✅ | 🔧 | 2027-01-01 实测 4 个 X1E xHCI 全部启动；TF 卡未枚举、无 USB 设备记录（P1）；USB-A×2 待插设备回归 |
| Wi-Fi（WCN7850） | ✅ WPA2/WPA3 + 自动连接 | ✅ 扫描/关联可用 | 2027-01-01 实测开机后已自动关联（DHCP BOUND、FT_PSK）；WPA3 待回归（P1） |
| 蓝牙（WCN7850） | ✅ | 🔧 | 接管与扫描已实测可用；配对 iPhone 后不能连接。CW-0021 未在采集窗口看到任何 Connect/Pair XPC，且 `STATUS 712` 多实例 LE 广播错误 7516 次；已构建 debug plist 关闭该路径，待重启后全流程抓取“配对→断开→重连”（P1） |
| 隔空投送 AirDrop | ✅ | 🔧 | 2027-01-01 实测 `awdl0` 缺失，不可用（P2） |
| 扬声器 / 麦克风 | ✅ 四扬声器 + 麦克风 | ✅ 2 扬声器 / ✅ 麦克风 | 单 WSA 总线 2 声道（ASUS 特有）；麦克风非零采样与扬声器发声已实测。视频播放期另有 `HALS_IOThread ... workgroup -1`，需与画面失败分开取证，不能仅凭该行判定无声（P1） |
| 电池 | ✅ 健康/循环/80% 上限 | ✅ 健康/循环 | 2027-01-01 实测电池/SMC/80% 上限/PowerLog PASS；RTC 跨启动持久化待冷启动验证（P2） |
| OV02C10 摄像头 | ✅ Photo Booth + FaceTime | ✅ Photo Booth / AVFoundation | 无快门/隐私灯 GPIO；FaceTime 未单独测试（P2） |
| Hexagon NPU | 🔧 | ⏳ blocked | 当前 27.2 legacy KC 根本不构建/加载 `X1ECdspNpu`，且缺 `dsp/` 固件、用户态 daemon 与 27.3/26C60 前提；保持 blocked（P3） |
| 4K 视频硬解 | ✅ H.264/HEVC/VP9/AV1 | 🔧 | 解码器已产帧（`DEC closed ... ebd=131 fbd=138`），黑屏发生在 Metal 合成：`mtlFmt=543 RGB10_420_2P` 无纹理。已移植上游 `d61a2d6` HDR 两平面补丁并重建 bundle/trustcache，待部署后播放本地 HDR 与 SDR 视频验证（P0） |
| USB-C DP 外接显示 | ✅ 三口 4K/144 Hz | ✅ | 用户确认 USB-C DP 显示正常；剩余问题是稳定性、内容完整性与外部 4K/DPU 2560×1840 上限，另开待办（P2） |
| HDMI（PS185HDM / DP2） | ➖（Yoga 无） | ⏳ | ASUS 特有：DP2 接 Parade PS185HDM，HPD 为 GPIO126。已加入 passthrough 与 HPD 监控并编入 KC；需接 HDMI 显示器做首轮实机验证（P1） |
| 单线触控显示器 | ✅ | ➖/⏳ | 无触控硬件；外接触控未测（P3） |
| 雷电 / USB4 | 🔧 40 Gb/s | ⏳ | KC 未启用 `X1E_USB4`；2027-01-01 实测 tunnel 服务不存在（符合预期，P2） |
| 睡眠 / 唤醒 | ⏳ | ✅ s2idle | 2026-12-22 实测合盖/定时唤醒；2027-01-01 本轮未做睡眠测试（s2idle count=0）；外接 USB/DP 唤醒待做（P2） |
| iPhone 镜像 / 随航 / 接力 | ⏳ | ⏳ | 未验证（P3） |
| iOS/iPadOS App Store | ⏳ FairPlay `-42004` | ⏳ 同样受限 | 上游 #19（P3） |
| ASUS 风扇 / EC | ➖（Yoga EC 已验证） | 🔧 Ubuntu 用户态可用 | macOS 内核 EC 驱动未移植；2027-01-01 实测 macOS 侧无 EC ready 记录/无风扇遥测（符合预期，P1，ASUS 特有） |
| TF 卡控制器 | ➖（Yoga 无） | 🔧 | ASUS 特有。根因是 TF 卡走 Genesys `05e3:0761` 的 xHCI 路且需释放 PTN3222 redriver `GPIO7`；修复已编入 KC，待插入 TF 卡验证枚举（P1） |
| USB-A ×2 | ➖（Yoga 无） | 🔧 待回归 | ASUS 特有 |
| 隐私 / 定位 / 录屏 | 未列 | ✅ | 已修复，需回归 |
| Apple Account / App Store | 未列 | 🔧 | FairPlay KC 已消除旧 `-43004/-8004`；当前直接登录在本地 token-key 阶段失败（`-7007`、`continuation-key token is missing`），续期 401；BAA `Code=-1` 是本地无 SEP bridge 的必然结果，不得绕过认证。先抓登录全过程并核对钥匙串/Data Protection（P1） |
| Photos / 壁纸 | ✅ Photos XR 可选 | ✅ | 图库缩略图视觉确认待做（P2）；2027-01-01 本轮保留旧 GPU bundle，出现 Weather 崩溃与 nsattributedstringagent 异常，待重建新 bundle 验证 |
| Fn 热键 / 键盘背光 | 未列 | ✅ | F1–F6 与背光可用 |

独立审查记录：[CW-0021](../../../co-work/log/CW-0021-20270101-103928-workbuddy-six-issues-audit.md)（键盘 / Apple 账号 / 视频音频 / 显示 / 蓝牙 / NPU）。该报告纠正了“旧验证快照可代表播放态”等误判；硬件结论仍以部署后的下一轮实机日志为准。

## 0.1 待完善项优先级

优先级定义：**P0** 阻塞日常使用或本轮必须先验证；**P1** 核心硬件可用性；**P2** 上游对齐/体验；**P3** 锦上添花或已知限制。

| 优先级 | 项目 | 当前状态 | 下一步 / 验收 |
| :---: | --- | --- | --- |
| P0 | GPU Native 新 KC 回归 | **2027-01-01 实机 PASS**：新 KC + 15 补丁进桌面，WindowServer + NM-V2 GPU 合成，约 21 分钟无 panic，正常重启 | 已通过；后续轮次做长时稳定性复验（多应用/长时） |
| P0 | 本地 HDR/SDR 视频播放 | 解码成功但 HDR 两平面格式未进 GPU 合成；HDR 两平面补丁、GPU bundle 和更新 trustcache 已构建，待离线部署。WebKit 另有 GPU sandbox 拒绝 VTPV 的独立问题 | 播放本地 4K HEVC 10bit HDR 与 1080p H.264，播放中再运行验证；确认 `mtlFmt=543`/`nm_v2_batch_commit failed` 消失、画面与声音正常。网页路径单独记录 |
| P1 | 蓝牙配对、持久化与重连 | 接管/扫描可用；配对 iPhone 不能连接。当前证据窗口没有 Connect/Pair XPC，`0 stored link keys` 与 `STATUS 712` ×7516 需要下一轮定界 | 部署 `LE.SupportsMultipleAdvertising=false`；重启后先开 `log stream`，执行“配对→断开→重连”，验收 Connected 与 LinkKey；若仍无 Connect XPC 则查 BluetoothUI→bluetoothd，而非继续盲改 HCI |
| P1 | USB 控制器回归（A×2 / TF / C×2） | 4 个 xHCI 已启动；TF 卡因 PTN3222 GPIO7 未释放导致 HSE/命令循环；修复已编入 KC，待部署 | 插 TF 卡验证 Genesys 读卡器枚举与可浏览；同时插入 USB-A/C 设备做回归 |
| P1 | ASUS HDMI（DP2 / PS185HDM） | DP2 passthrough 与 GPIO126 HPD 监控已编入 KC，尚无实机证据 | 接 HDMI 显示器，验证 `[x1e-hdmi]` HPD、外部 scanout 与显示内容；记录当前 DPU 最大 2560×1840 限制 |
| P1 | Apple Account 登录与持久化 | FairPlay 已加载且 `-43004/-8004` 消失；直接登录在本地 token-key 阶段失败（`-7007`、continuation-key missing）并收到续期 401。BAA `Code=-1` 是本地 bridge 设计结果 | 先抓 `akd/appleaccountd/SecurityAgent/AuthKit/AppleAccount` live log，核对 `diskutil apfs list`、`fdesetup status`、`security list-keychains/default-keychain` 与 keychain/Data Protection 写失败；不得伪造身份或绕过认证 |
| P1 | USB-C DP 外接显示 | 已实测可用；用户确认显示正常 | 仅做稳定性与内容完整性回归；单独评估解除 2560×1840 DPU 上限以支持 4K |
| P1 | 麦克风 | **2027-01-01 实机 PASS**：脚本捕获到非零采样，CoreAudio 设备可见 | 已通过；建议在 QuickTime/语音备忘录做一次用户侧听感确认 |
| P1 | ASUS 风扇/EC（macOS） | 仅 Ubuntu 用户态读取转速；2027-01-01 实测 macOS 侧无 EC ready 记录/无风扇遥测 | 先做只读温度/转速；再评估 EC 驱动或用户态守护 |
| P2 | 睡眠外设唤醒 | s2idle 已实测（`count=35 aborts=0`）；2027-01-01 本轮未做睡眠测试（count=0） | 外接 USB/DP 唤醒与外接显示回归 |
| P1 | 键盘 Setup Assistant 每次启动弹出 | CW-0021 确认旧 plist 缺 Rapoo `4104-9390-33`、`6267-9390-*` 与 country=0/反向键；新生成器补齐 4 个键盘服务并保持三域部署方案，待部署 | 以“本机启动后 KSA 进程未运行、启动后日志无 KeyboardSetupAssistant、再次启动读回键未丢”为验收，不再把 `writeKeyboardType success` 当修复 |
| P1 | Wi-Fi 自动连接 / WPA3 | 2027-01-01 实测开机后已自动关联已知网络（DHCP BOUND、FT_PSK） | WPA3 回归；保留 `wifi-summary.txt` |
| P1 | macOS 27.3.1 (26C91) 离线升级 | 当前 27.2（26B8125）为已验证基线；系统提示 27.3.1（26C91，不是 26C60/26C62）。**禁止在 macOS 内直接 OTA**。已交 WorkBuddy 独立离线升级线（CW-0024） | WorkBuddy 先产出 26C91 DVM/源码/补丁与完整 artifact bundle；本地执行者仅在 human-owner 明确授权后备份 ESP/p19 并切换、实机回归 |
| P2 | AirDrop / AWDL | 2027-01-01 实测 `awdl0` 缺失（FAIL） | 与 Mac 互传；检查 `awdl0` |
| P2 | 视频声音 workgroup | 播放/系统音期间 `HALS_IOThread.mm:796 Failed to start the workgroup -1` 持续出现；当前未找到可审慎套用的 HAL 修复，扬声器本身此前可发声 | 下一轮在真实播放中采集音频 diag、workgroup 计数与听感；确认是否为独立阻断后再做单变量 HAL/KC 实验 |
| P2 | USB4 / TB4 | 未启用；2027-01-01 实测 tunnel 服务不存在（符合预期） | 用 `X1E_USB4=1` 构建 + 40 Gb/s 设备 |
| P2 | 电池 RTC 持久化 | 健康可读，跨启动写入未接；2027-01-01 电池/SMC/80% 上限 PASS，RTC 待冷启动验证 | 接 `IONVRAMController` 或等价方案 |
| P2 | FaceTime | 未单独测试；2027-01-01 实测 X1ECamera 服务存在 | 用 X1E Camera 跑 FaceTime |
| P2 | Photos 图库缩略图 | 照片/壁纸已通过；旧 GPU bundle 期间出现 Weather 崩溃与 `nsattributedstringagent` 异常；新 HDR bundle 已构建 | 部署新 bundle 后同时验证 HDR 视频、Weather 与 Photos 缩略图，避免多轮重启 |
| P2 | 显示模式收敛（多余档位） | 新 override 生成 1440×810（2×）、1600×900（2×）与 2880×1620（1×），不包含 1920×1080 / 2048×1152 / 2304×1296；待离线部署 | 重启验证 `x1e-builtin-display --list` 恰好三档且默认 1440×810 |
| P2 | 新 GPU bundle 重建与部署 | 已基于 f884 源码 + 上游 `d61a2d6` HDR 补丁重建 `NativeAdrenoMetalV2.bundle`，新 cdhash 已加入 trustcache；待部署 | 部署 bundle 与 trustcache 后验证 HDR 视频、Weather、Photos 缩略图 |
| P3 | NPU / CDSP | **blocked**：当前 27.2 legacy KC 不构建/加载 `X1ECdspNpu`（门槛 27.3/26C60），runtime 只支持 26C*，缺 `dsp/` 与用户态 daemon | 先按 D-016 做 27.3/26C60 离线升级并单独回归；不从 27.2 主线里混做（路线 2 移植风险高） |
| P3 | iPhone 镜像 / 随航 / 接力 | 未验证 | 登录 Apple Account 后测试 |
| P3 | iOS/iPadOS App Store | FairPlay `-42004` | 跟上游 #19 |
| P3 | 单线触控显示器 | 无触控硬件 | 外接触控屏可选 |
| P3 | 键盘背光 HUD | 背光可用，无 HUD | 可选 |
| P3 | WorkBuddy 等第三方 App | 天气已修；WorkBuddy 未安装 | 逐项回归 |

推进规则：每轮只改一个变量；验证后先更新本表状态，再决定下一项；P0 未通过前不推进 P1 以下的体验项。

## 开始前

- [ ] TF 卡已经插入机身卡槽
- [ ] 支持 DP Alt Mode 的显示器已经接到左侧 USB-C 口
- [ ] macOS 已登录，蓝牙保持开启
- [ ] 记录本次测试时间，方便检查日志

## 一键收集

- [ ] 双击桌面的 `x1e-verify-all.command`，或在 Terminal 运行：

  ```bash
  ~/Desktop/x1e-verify-all.command
  ```

- [ ] 确认桌面生成了本次报告：

  ```text
  ~/Desktop/x1e-verify-YYYYMMDD-HHMMSS.txt
  ~/Desktop/x1e-verify-YYYYMMDD-HHMMSS.tar.gz
  ```

- [ ] 将本次 `.txt` 和 `.tar.gz` 一起带回分析；不要只截取 Summary。

## 1. 启动与基础稳定性

- [ ] 第 3 项 GPU Native 启动项能够进入桌面
- [ ] `-v` 跑码界面亮度明显降低，夜里看白字不刺眼
- [ ] 进入桌面后仍可通过系统亮度滑块正常调整亮度
- [ ] 登录后桌面图形加速正常，Dock、窗口拖动和动画基本可用
- [ ] 连续使用至少 5–10 分钟，没有 panic、自动重启或黑屏
- [ ] 键盘、触控板和鼠标输入正常
- [ ] 如果启动失败，记录卡住的最后一行，并改用第 4 项 CPU graphics (60 Hz) 对照

启动跑码的默认白色文字在 XNU 颜色表中固定压到原亮度的 25%，只改常量数据，不增加内核代码，也不改 OLED/eDP 面板背光；该值由 `patches/xnu-x1e/0046-x1e-console-text-brightness.patch` 控制。

## 2. 分辨率

- [ ] 打开“系统设置 → 显示器”
- [ ] 默认 1440×810（精确 2×，backing 2880×1620）可用且字体清晰
- [ ] 1600×900（backing 3200×1800）可选且可保持
- [ ] 原生 2880×1620（1×，无缩放）可用
- [ ] 1366×768、1280×720 以及 2560×1440、2732×1536 等非目标档位已移除
- [ ] 列表中不再出现 1920×1080、2048×1152 或 2304×1296
- [ ] `x1e-verify-all.command` 报告恰好存在 1440×810、1600×900、2880×1620，且 1920×1080、2048×1152、2304×1296 不存在

终端复核：

```bash
/usr/local/libexec/x1e-builtin-display --list
```

## 3. TF 卡

- [ ] Finder 侧栏或“磁盘工具”中能够看到 TF 卡
- [ ] 可以浏览卡内目录，不需要写入测试
- [ ] 验证报告显示 4 个 `X1EUsbXhci` 控制器均已启动
- [ ] 日志出现 `ASUS TF PTN3222 reset GPIO7 released` 与 `ASUS TF redriver release ok`
- [ ] xHCI 日志中不再反复出现 `Host System Error` / `command failure`
- [ ] 日志中能看到虚拟化 MaxIntrs 的记录：

  ```text
  [x1e-usb] virtualize HCSPARAMS1.MaxIntrs 1 -> 3
  ```

- [ ] 测试结束后在 Finder 中正常推出 TF 卡

如果仍不识别，在报告包中保留 `usb.txt`、`usb-ioreg.txt`、`usb-x1e-log.txt` 和 `disks.txt`。

## 4. USB-C DP 外接显示器

- [ ] 显示器接到支持 DP Alt Mode 的 USB-C 口
- [ ] 登录后等待约 30 秒，外接显示器能够点亮
- [ ] “系统设置 → 显示器”中能看到第二块显示器
- [ ] 可以设置外接显示器的分辨率和排列方式

若仍无输出，执行并保留结果：

```bash
sysctl debug.x1e_dp0_status debug.x1e_dp0_port debug.x1e_dp0_changes debug.x1e_dp0_auto
tail -n 100 /var/log/x1e-dp0.log
```

## 4.1 HDMI（ASUS 特有 DP2 / PS185HDM）

- [ ] HDMI 显示器接到机身 HDMI 口并保持通电
- [ ] 验证包中的 `hdmi-log.txt` 出现 `[x1e-hdmi] ASUS PS185HDM HPD=1`
- [ ] `AppleParavirtDisplay@1` 的 `X1EExternalFetch = Yes`，外接画面可见
- [ ] 记录实际可用分辨率；当前外部 DPU 通路明确限制在 2560×1840 以内

## 5. 蓝牙

- [ ] 打开系统设置中的蓝牙，开关不会自动跳回关闭
- [ ] 系统信息中的蓝牙 `State` 为 `On`
- [ ] `Address` 不是 `NULL`
- [ ] `bt-status712-count.txt` 为 `0`，不再循环打印不可用的多实例 LE 广播
- [ ] 用一台已开启蓝牙的手机搜索这台电脑，或反过来搜索手机
- [ ] 重新配对 iPhone，断开后再点连接，确认能保持 Connected
- [ ] 配对前先启动 `log stream`，完整保留“配对 → 断开 → 重连”的日志

若蓝牙停留在 `State: Off`，先确认 `/usr/local/libexec/x1e-bluetool`、`/usr/local/libexec/x1e-bluetooth-boot.sh` 和两个 LaunchDaemon 已安装，并检查 `/private/var/log/x1e-bluetooth-boot.log`。正常状态应是 launchd 启用 `org.x1e.bluetool`、禁用 `com.apple.BlueTool`。如果仍失败，请保留验证包中的：

> 2027-01-01 实测失败模式（P0-02）：`/private/var/log/x1e-bluetooth-boot.log` 打印了 `org.x1e.bluetool owns com.apple.BlueTool`，但统一日志显示 `launchd` 拒绝 `x1e-bluetool` 注册 `com.apple.BlueTool`（`failed activation ... error = 1: Operation not permitted`，前一次启动为 `already registered by owner: com.apple.BlueTool`），`bluetoothd` 报 `BlueTool timed out running boot script!`，控制器停在 `State: Off` / `Address: NULL` / `Firmware v0 c0`。该成功行只是脚本只检查了 PID，属假阳性；不要仅凭该行判断蓝牙已接管。

```text
bt-x1e-stats.txt
bt-x1e-log.txt
bluetooth.txt
log-bluetooth.txt
```

## 6. X1E Camera 与图标

- [ ] “应用程序”、Launchpad 或 Finder 中显示新的 macOS 风格相机图标
- [ ] `X1E Camera Viewer.app` 能以 `X1E Camera` 名称正常启动
- [ ] 摄像头预览能够出画面
- [ ] 画面方向正确，不再上下颠倒

`X1E Camera Extension.app` 只是向 `sysextd` 提交激活请求的宿主，不是第二个相机应用。新版把它放在 `/Applications/.X1E Camera Extension.app`，并由 `x1e-camera-setup.sh` 把旧的可见副本移出应用程序目录。

如果 Finder、Launchpad 或 Dock 仍显示旧图标，重新构建并覆盖安装 `X1E Camera Viewer.app`，然后执行：

```bash
killall Dock Finder iconservicesagent
```

也可以直接双击桌面上的 `x1e-camera-refresh.command`：它会隐藏旧的 Extension 宿主、更新 Viewer 的版本元数据并重新签名，然后刷新 LaunchServices 和 IconServices 缓存。

## 6.1 USB-C DP

`x1e-dp0d` 必须由 macOS 侧 `codesign` 重新签名；纯 Linux 的 linker-signed 二进制会被 AMFI 以缺少 CMS slot 拒绝。双击桌面上的 `x1e-dp0-refresh.command` 可完成签名并重新加载 `org.x1e.dp0`。

## 7. 键盘、HUD 和声音

- [ ] F1：静音
- [ ] F2：音量减小
- [ ] F3：音量增大
- [ ] F4：循环切换键盘背光亮度
- [ ] F5：屏幕亮度降低，并显示 macOS 原生亮度 HUD
- [ ] F6：屏幕亮度升高，并显示 macOS 原生亮度 HUD
- [ ] 按住 Ctrl、Alt 或 Command 时，原始 F1–F6 不被错误转换
- [ ] 扬声器有声音
- [ ] 麦克风能够输入

2026-12-23 修复 WCD9385 MIC BIAS3 后，自检应返回非零采样（ASUS 实测启动自检 `pk=577 mn=71 nz=58367`，实时探测 `pk=345 mn=51 nz=56372`）。若仍为 `peak=0 mean=0 nz=0`，请保留 `audio-log.txt` 和 `audio-sysctl.txt` 继续排查。

## 8. 本轮顺带回归

- [ ] Wi-Fi 能够自动连接并保持在线
- [ ] “系统设置 → 隐私与安全性”能够打开
- [ ] “照片”、壁纸设置等此前修复的项目没有回归
- [ ] USB-A 口仍能识别已插入设备
- [ ] `x1e-verify-all.command` 中新增性能项为 PASS：
  - [ ] CPUCP MEMLAT 已启用
  - [ ] Adreno GMU 有效上限为预期档位
  - [ ] GPU compute boost 会升到目标 OPP

已安装签名的本地 MobileActivation 桥接（`x1e-absentd`），可让 `mobileactivationd` 正常启动；但它不是 SEP/激活绕过，实际 Apple Account 交互式登录仍需用户验证，SEP/OIC 限制仍在。不要仅凭桥接运行就判登录 PASS；请保留验证报告中的 Apple Account 日志。

## 9. 视频与音频播放

- [ ] 本地播放 4K HEVC 10bit HDR 文件，画面正常且无 `mtlFmt=543` / `nm_v2_batch_commit failed`
- [ ] 本地播放 1080p H.264 文件，画面正常
- [ ] 播放中再运行一次 `x1e-verify-all.command`，记录真实播放态的 VPU 帧数与声音结果
- [ ] 若画面正常但无声，同时保留 `audio-sysctl.txt`、`audio-log.txt`、`audio-workgroup-failures.txt`；不要把 `workgroup` 警告与 HDR 纹理失败混为同一根因
- [ ] 网页视频单独记录 WebKit GPU sandbox 是否仍拒绝 `AppleVideoToolboxParavirtualizationDriver`

## 最终交付

- [ ] 把桌面上的本次 `x1e-verify-*.txt` 和 `x1e-verify-*.tar.gz` 带回
- [ ] 在消息中说明每项失败前执行了哪些操作
- [ ] 失败时记录是一开机就失败，还是运行一段时间后失败
- [ ] 如果某项通过，也请在清单中打勾，便于先提交已经稳定的修复
