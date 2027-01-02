# ASUS macOS 26C91：下一步怎么做

桌面只保留本说明和 `X1E工具` 文件夹：

1. `1-全面验证.command`
2. `2-启用NPU.command`

其他旧工具和完整清单在 `~/Documents/X1E-Archive/Desktop-20270102/`。

## 启动项

UniXNU 菜单现在是：

1. Windows
2. Ubuntu
3. `macOS 27.3.1 26C91 (native GPU, USB4/TB4)` —— 默认主力
4. `macOS 27.3.1 26C91 (CPU graphics 60 Hz)` —— 降级项，显式关闭 USB4
5. Exit
6. Restart

ASUS 的两个 USB4 口（Port 0/1）已经进入默认第 3 项，不再需要单独选 USB4 启动项。

## 第一轮：系统与 USB4

1. 重启，选择第 3 项并进入桌面。
2. 运行 `X1E工具 → 1-全面验证.command`。
3. 确认：
   - USB4 段落应显示 Port 0/1 已默认启用，且 `IOThunderbolt` 存在；
   - ASUS EC 应读到两个 RPM；
   - 蓝牙、Wi-Fi、相机仍正常。

TF 卡若还显示为无名字的 USB 设备，说明读卡器只枚举到一半；真正可用的读卡器应出现 Genesys `1507:1889` 和存储卷。

## 视频矩阵（不重启）

本机 `~/Movies/X1E-Video-Tests/` 放了无声音短样片。优先测试下面五个：

- `h264-1080p-cavlc.mp4`
- `h264-1080p-cabac.mp4`
- `h264-4k-novui.mp4`
- `h264-4k-nohrd.mp4`
- `h264-4k-videoformat5.mp4`

后三个是原失败视频的单变量 SPS 对照件：只移除 VUI、只移除 HRD、或只把 `video_format=2` 改成 5。用 QuickTime 逐个点击播放，每个约 3–5 秒即可，记录哪些能出画面。全部试过后重新运行 `1-全面验证.command`。

再播放一次之前能成功的 4K HEVC/Dolby Vision 文件，记录：

- 是否流畅；
- 是否仍显示 Dolby Vision；
- 活动监视器里 CPU 是否明显偏高。

## NPU 与 HEVC / Dolby Vision 对照

先保持上面那次 HEVC 播放作为“NPU 关闭”基线，然后：

1. 运行 `X1E工具 → 2-启用NPU.command`。
2. 等终端明确显示 `NPU is online and HMX is ready`。首次 CDSP RootPD 可能等待数秒，不要立刻另开终端查询。
3. 再等约 15 秒，让没有 NPU 调用时的临时频率投票自然撤销；此时另开终端查看 `/var/run/x1e-npud.stats` 应为 `perf_voted=0`。
4. 保持该窗口开启，再播放**同一个** HEVC/Dolby Vision 文件。
5. 记录卡顿、Dolby Vision/HDR 标识和 CPU。
6. 在 NPU 仍 online 时运行一次 `1-全面验证.command`，保存 `online/HMX` 和 perf 状态。
7. 回到 NPU 窗口按 `Ctrl-C` 停止 `x1e-npud`，不重启，再播放同一个文件。

如果停止 `x1e-npud` 后仍降级成 HDR，说明不是 NPU 导致；如果立即恢复，才按 NPU 资源竞争继续查。每次尝试的退出信息保存在：

```text
~/Library/Logs/X1E/npu-bringup-*.log
```

最后再运行一次 `1-全面验证.command`，把桌面生成的两份新报告带回来。
