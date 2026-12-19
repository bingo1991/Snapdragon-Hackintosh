# ASUS Vivobook S 15 macOS 验证清单

适用机型：ASUS Vivobook S 15 S5507QAD（Snapdragon X Elite X1E-78-100，32 GB，2880×1620，无触控屏）。

建议从默认启动项 **macOS 27 (native GPU)** 进入；如果这一步失败，再选中第 2 项 **macOS 27 (CPU graphics, 120 Hz)** 做对照。每次只改变一个外部条件，方便定位问题。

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

- [ ] 默认 native GPU 启动项能够进入桌面
- [ ] `-v` 跑码界面亮度明显降低，夜里看白字不刺眼
- [ ] 进入桌面后仍可通过系统亮度滑块正常调整亮度
- [ ] 登录后桌面图形加速正常，Dock、窗口拖动和动画基本可用
- [ ] 连续使用至少 5–10 分钟，没有 panic、自动重启或黑屏
- [ ] 键盘、触控板和鼠标输入正常
- [ ] 如果启动失败，记录卡住的最后一行，并改用第 2 项 CPU graphics 对照

启动跑码的默认白色文字在 XNU 颜色表中固定压到原亮度的 25%，只改常量数据，不增加内核代码，也不改 OLED/eDP 面板背光；该值由 `patches/xnu-x1e/0046-x1e-console-text-brightness.patch` 控制。

## 2. 分辨率

- [ ] 打开“系统设置 → 显示器”
- [ ] 默认 1440×810 仍可用
- [ ] 高于 1440×810 的档位只有 1600×900
- [ ] 列表中不再出现 1920×1080
- [ ] 列表中不再出现 2048×1152 或 2304×1296
- [ ] 常见的 1280×720、1366×768 仍可选择
- [ ] 切换到 1600×900 后画面稳定，没有闪屏或明显卡顿
- [ ] `x1e-verify-all.command` 报告 1920×1080、2048×1152、2304×1296 均不存在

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

### 4.1 USB-C DP 4K 输出（待办，尚未实现）

- [ ] 第一阶段：输出稳定的 `3840×2160@60` 镜像信号
  - [ ] EDID 首选 4K60 模式能被选中，不再自动降为 1920×1080
  - [ ] HBR2 4-lane、wide bus、LM2+LM3 split/merge 正常
  - [ ] 内部 `2880×1620` 完整帧缓冲缩放后铺满 4K，不裁切、不黑边
  - [ ] 明确记录：这是内部画面放大，不是真正的 4K 渲染细节
- [ ] 第二阶段：真正的 4K 渲染
  - [ ] WindowServer/IOMFB 分配并渲染 `3840×2160` 表面
  - [ ] 外接 DP 1:1 输出 4K，内部屏由 DPU 下采样到 2880×1620
  - [ ] 验证 GPU/DPU 带宽、QSEED3 缩放、温升、帧率和欠载计数
- [ ] 独立 4K 扩展屏（单独项目）
  - [ ] 把通用第二 IOMFB head 从固定 2560×1600 扩展到 4K
  - [ ] 验证 HPD、光标、显示排列、重新插拔和冷启动恢复

当前路线先以稳定 4K60 为边界，暂不把 4K120 列入本轮目标。上述项目尚未实现，不能勾选为已通过。

## 5. 蓝牙

- [ ] 打开系统设置中的蓝牙，开关不会自动跳回关闭
- [ ] 系统信息中的蓝牙 `State` 为 `On`
- [ ] `Address` 不是 `NULL`
- [ ] 用一台已开启蓝牙的手机搜索这台电脑，或反过来搜索手机
- [ ] 至少完成一次设备扫描；配对不是本轮必须项

当前蓝牙仍可能停留在 `State: Off`。如果失败，请保留验证包中的：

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

当前音频引擎自检中，麦克风图能启动，但采样仍为 `peak=0 mean=0 nz=0`。如果验证报告把麦克风标为 FAIL，请保留 `audio-log.txt` 和 `audio-sysctl.txt` 用于下一轮修复。

## 8. 本轮顺带回归

- [ ] Wi-Fi 能够自动连接并保持在线
- [ ] “系统设置 → 隐私与安全性”能够打开
- [ ] “照片”、壁纸设置等此前修复的项目没有回归
- [ ] USB-A 口仍能识别已插入设备
- [ ] `x1e-verify-all.command` 中新增性能项为 PASS：
  - [ ] CPUCP MEMLAT 已启用
  - [ ] Adreno GMU 有效上限为预期档位
  - [ ] GPU compute boost 会升到目标 OPP

Apple 账户验证请分两层记录：

- [x] 确认 `/usr/local/libexec/x1e-absentd` 是 `arm64e`，且最终签名修复后没有新的 `x1e-absentd-*.ips` dyld 崩溃报告
- [x] `/private/var/tmp/x1e-mobileactivationd-bridge.log` 中出现 `listener ready` 和 `getUCRTDEPEnrollmentState -> local Unenrolled`
- [x] `launchctl print system/com.apple.mobileactivationd` 显示 `state = running`、`last exit code = (never exited)`
- [x] 等 Wi-Fi 联网稳定后，在系统设置中完成 Apple 账户登录（2026-12-19 ASUS 实机通过）
- 本地 `mobileactivationd` 应已由签名桥接接替；系统设置不应再因 SEP/OIC 崩溃循环而卡死。
- 账号认证仍走 Apple 正常服务端路径。请只手动输入凭据，不把验证码、密码或令牌发到仓库或聊天中；可用桌面的 `x1e-apple-account-check.command` 留取本地回归日志。

若仍失败，请保留 `x1e-apple-account-*.txt` 和系统设置显示的错误文字或截图；这些日志只用于继续定位，不代表账号认证已经通过。

## 最终交付

- [ ] 把桌面上的本次 `x1e-verify-*.txt` 和 `x1e-verify-*.tar.gz` 带回
- [ ] 在消息中说明每项失败前执行了哪些操作
- [ ] 失败时记录是一开机就失败，还是运行一段时间后失败
- [ ] 如果某项通过，也请在清单中打勾，便于先提交已经稳定的修复
