# ASUS Vivobook S 15 macOS 验证清单

适用机型：ASUS Vivobook S 15 S5507QAD（Snapdragon X Elite X1E-78-100，32 GB，2880×1620，无触控屏）。

UniXNU 菜单第 1 项是默认的 Windows，第 2 项是 Ubuntu。验证 macOS 时选第 3 项 **macOS 27 (native GPU)**；如果这一步失败，再选第 4 项 **macOS 27 (CPU graphics, 60 Hz)** 做对照。每次只改变一个外部条件，方便定位问题。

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
- [ ] 原生 2880×1620（1×，无缩放）可用
- [ ] 1600×900（非整数 1.8×）、1366×768、1280×720 以及 2560×1440、2732×1536 非原生档位已移除
- [ ] 列表中不再出现 1920×1080、2048×1152 或 2304×1296
- [ ] `x1e-verify-all.command` 报告 1920×1080、2048×1152、2304×1296 及 1600×900 均不存在

终端复核：

```bash
/usr/local/libexec/x1e-builtin-display --list
```

## 3. TF 卡

- [ ] Finder 侧栏或“磁盘工具”中能够看到 TF 卡
- [ ] 可以浏览卡内目录，不需要写入测试
- [ ] 验证报告显示 4 个 `X1EUsbXhci` 控制器均已启动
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

## 5. 蓝牙

- [ ] 打开系统设置中的蓝牙，开关不会自动跳回关闭
- [ ] 系统信息中的蓝牙 `State` 为 `On`
- [ ] `Address` 不是 `NULL`
- [ ] 用一台已开启蓝牙的手机搜索这台电脑，或反过来搜索手机
- [ ] 至少完成一次设备扫描；配对不是本轮必须项

若蓝牙停留在 `State: Off`，先确认 `/usr/local/libexec/x1e-bluetool`、`/usr/local/libexec/x1e-bluetooth-boot.sh` 和两个 LaunchDaemon 已安装，并检查 `/private/var/log/x1e-bluetooth-boot.log`。正常状态应是 launchd 启用 `org.x1e.bluetool`、禁用 `com.apple.BlueTool`。如果仍失败，请保留验证包中的：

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

## 最终交付

- [ ] 把桌面上的本次 `x1e-verify-*.txt` 和 `x1e-verify-*.tar.gz` 带回
- [ ] 在消息中说明每项失败前执行了哪些操作
- [ ] 失败时记录是一开机就失败，还是运行一段时间后失败
- [ ] 如果某项通过，也请在清单中打勾，便于先提交已经稳定的修复
