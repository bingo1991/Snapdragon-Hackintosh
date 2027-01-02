# ASUS macOS 26C91：下一步怎么做

桌面只保留了本说明和 `X1E工具` 文件夹。进入文件夹后只会看到两个按钮：

1. `1-全面验证.command`
2. `2-启用NPU.command`

其他旧工具和完整清单已移到：

```text
~/Documents/X1E-Archive/Desktop-20270102/
```

## 第一步：验证默认系统

1. 重启电脑。
2. 在 UniXNU 菜单选第 3 项：

   ```text
   macOS 27.3.1 26C91 (native GPU)
   ```

3. 进入桌面后，双击：

   ```text
   X1E工具 → 1-全面验证.command
   ```

4. 等脚本跑完。桌面会生成 `x1e-verify-时间.txt` 和同名 `.tar.gz`，把这两个文件带回来。

这一步只收集状态，不改设置。重点看：

- `awdl0` 是否存在；
- `X1ECdspNpu is loaded`；
- 默认启动项是否显示 `X1EUsb4 is loaded inert`；
- ASUS EC 风扇转速（`fan1`、`fan2`）和 SoC 最高温度；
- Wi-Fi、蓝牙、相机是否仍正常。

## 视频验证（不重启）

先在 QuickTime Player 打开一个 H.264 文件并尝试播放；关闭错误提示后，再打开一个 HEVC 文件并尝试播放。两种都试过后，再双击一次：

```text
X1E工具 → 1-全面验证.command
```

不用重启。脚本会抓取刚才这次播放对应的 `x1e-vt-encoderd` 日志和 VPU 计数：先看是否创建 `avc1` / `hvc1` 解码会话，再看是否有 `decoded status=0`。如果某个文件直接提示无法打开，也照样再运行一次，让日志记录下来。

## 第二步：启用 NPU

只有第一步通过、系统稳定后再做。

1. 双击：

   ```text
   X1E工具 → 2-启用NPU.command
   ```

2. 如果提示 VPU 未就绪，先打开一个本地视频播放约 10 秒，关闭视频后重新运行。
3. 脚本成功后会保持一个终端窗口运行 `x1e-npud`，不要关闭它。
4. 另开一个终端执行：

   ```bash
   /usr/local/bin/x1e-ane-stat
   ```

   应看到 `online` 和 `hmx=1`。确认后回到运行 `x1e-npud` 的终端按 `Ctrl-C` 停止。

第一次只验证前台 NPU，不自动替换 Apple 的 ANE 服务。

## 第三步：USB4 / Thunderbolt 4

默认第 3 项稳定后再做。

1. 重启，在 UniXNU 菜单选第 5 项：

   ```text
   macOS 27.3.1 26C91 (native GPU, USB4/TB4)
   ```

2. 再运行 `X1E工具 → 1-全面验证.command`。
3. 这一项会启用 ASUS 的两个 USB4 SoC 端口（Port 0/1）。需要同时回归：

   - 普通 USB-C DP 显示器；
   - Wi-Fi 和蓝牙；
   - 已接入的 USB4 NVMe 或 Thunderbolt 设备。

如果第 5 项不能进入桌面，强制关机后回到 Ubuntu；不要反复连续尝试。
