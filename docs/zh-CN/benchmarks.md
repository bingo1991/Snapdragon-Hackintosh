# 跑分与优化（上游 Yoga 参考）

**简体中文** · [繁體中文](../zh-TW/benchmarks.md) · [English](../en/benchmarks.md)

本页保留上游 **Lenovo Yoga Slim 7x** 的性能记录和测试方法，供 ASUS Vivobook S 15 移植做回归参考。这里的历史成绩**不是 ASUS 的实测结果**；ASUS 默认 1600×900 60 fps 路径已可用，但尚未发布自己的 GPU 基准成绩，不能用 Yoga 的 90 Hz 成绩代替。提交 ASUS 改动时，应在 ASUS 上按相同原则重新测量并附前后对比（见 [CONTRIBUTING.md](../../CONTRIBUTING.md)）。

## 历史最高成绩（截至 2026-12-14，macOS 27.3 26C60）

上游参考测试机：联想 Yoga Slim 7x 83ED，X1E-78-100，32 GB LPDDR5X-8448，接交流电源，90 Hz。

### Geekbench 7.1

| 项目 | macOS（本项目） | Windows 11 同机 | Linux 同机 |
| --- | ---: | ---: | ---: |
| CPU 单核 | **2,219** | 2,119 | — |
| CPU 多核 | **16,025** | 14,967 | 12,404 |
| GPU Metal | **20,999** | — | — |
| GPU OpenCL | **15,984** | 15,910 | — |

CPU 成绩实测于 12 月 12 日，GPU 成绩为 12 月 14 日不同构建的单次最高值。Metal 来自 5.52f，OpenCL 来自 5.52j（批处理关闭，期间曾短暂打开相机），比同机 Windows 高约 0.5%。

<a id="dec16"></a>

### 12 月 16 日实机进展

以下为 Yoga Slim 7x 83ED 32 GB 的分阶段实测，各项来自不同构建。

- **兼容内核**。5.57 使用 XNU 12377.121.6、Darwin 27.3.0 兼容接口和 26C60 驱动。首次启动后意外复位一次，原因待查。同包再次启动进入桌面，94 项加载记录与 KC 一致，像素回归 21/21。5.59 上实况文本两张样图各 6 次均匹配当时的基准。
- **电池**。5.55d 冷启动后健康状态正常、最大容量可读，`powerd` 重新下发 80% 停充、75% 恢复。启用 PowerLog 并关闭 SMC 轮询后，301 秒内 `PerfPowerServices` 平均占用 0.013% CPU，电量记录已写入。24 小时曲线及连续合盖唤醒待验。
- **摄像头**。实景 10 秒采集 294 帧。CMIO 扩展在 Photo Booth 和 FaceTime 中持续出帧，5.52k 在 Photo Booth 中连续两次拨动开关，关闭时传感器断电、指示灯熄灭并输出黑帧，打开后恢复。通话和画质待验。
- **Hexagon**。`cr_td` 文字检测阶段耗时 53.7 ms。加入 AIR 元数据缓存后，两张样图的实况文本热态中位数为 837 / 818 ms。再将 `cj_v3` 的 W450 和 W1000 路径迁到 NPU 后为 832 / 816 ms，两个结果都与逐字基准有差异，仍有错字。以上是混合执行的端到端耗时。

### 微基准与流畅度

| 指标 | 结果 | 参照 |
| --- | ---: | --- |
| GPU 显存带宽（`BENCH_BW_VEC4`） | **97.05 GB/s** | 同机 Linux Mesa 74.69 GB/s |
| CPU 内存带宽 | **115.2 GB/s** | 与 Win11 持平 |
| GPU SGEMM 1024 | **~97 GFLOPS** | — |
| Safari 毛玻璃窗口拖动（90 Hz） | **平均 90.02 FPS**，1% low 87.58 FPS，>16 ms 帧 0% | 满帧 90 FPS |
| 同时冷启动地图和照片时拖窗 | **平均 86.35 FPS** | — |
| 像素回归 `pixel_regression` | **21/21 通过** | 以 Apple M1 Max 的渲染结果为基准 |

## 主要优化历程

| 优化 | 前 | 后 | 提升 |
| --- | ---: | ---: | ---: |
| CPU 按簇调频 + TSENS 温控 + 内存延迟调优（多核） | 13,242 | 16,025 | +21% |
| CPU 单核 | 2,042 | 2,219 | +8.7% |
| 原生 Adreno Metal（替换 CPU 软件渲染）+ GMU 带宽投票 + GPU LLCC + SMMU ACTLR | Metal 4,641 | 13,226 | +185% |
| 修正 GMU LPDDR5x-8448 带宽投票 | GPU 带宽 49.72 GB/s | 81.31 GB/s | +63.5% |
| CPUCP SCMI MEMLAT 解锁内存带宽墙 | CPU 带宽 48.4 GB/s | 115.2 GB/s | +138% |
| 同上（GPU 侧收益） | GPU 带宽 81.31 GB/s | 97.05 GB/s | +19% |
| NativeAdrenoMetalV2 编译器与运行时（`v31`–`v59`：结构化控制流、原生 8 位访存、循环强度削减、UBO 除法特化、大块内存池、只读纹理循环展开） | Metal 13,226 | 20,619 | +55.9% |
| 同上（OpenCL） | OpenCL 10,212 | 15,427 | +51.1% |
| 显示提交路径与 CoreAnimation 节拍优化 | 冷启地图时拖窗掉帧 | 掉帧减少 70% | — |

## 测试方法

### 基本要求

1. 接交流电源，电量 > 80%。上表在 Yoga 的 90 Hz 条件下测得；ASUS 新测量使用当前已确认的 `macOS 27 (native GPU)` 60 Hz GOP 路径，并明确记录实际刷新率。
2. 开机进入桌面后**等待 5 分钟**，让 Spotlight 索引等后台任务先跑完。只保留终端，关闭其他 App。
3. 每个项目**至少跑 3 次，取中位数**。注明机型、内存、macOS 版本，以及本次改动的提交号。
4. 前后两组数据必须在**同一台机器、同一套条件**下测得：先测改动前（`main`），再测改动后（你的分支）。

### Geekbench 7

```bash
/Applications/Geekbench\ 7.app/Contents/Resources/geekbench7 --cpu
```

```bash
/Applications/Geekbench\ 7.app/Contents/Resources/geekbench7 --gpu Metal
```

```bash
/Applications/Geekbench\ 7.app/Contents/Resources/geekbench7 --gpu OpenCL
```

附上 Geekbench Browser 的结果链接。

### 一键测试套件

在 Linux 开发机上通过 SSH 跑完整套件（系统信息、GPU 微基准、HiDPI 模式、Safari 拖窗、可选 Geekbench）。目标机需要开启“远程登录”，并允许 `sudo -n sysctl`：

```bash
X1E_LAB_KEY=~/.ssh/id_ed25519 tools/perf-suite/run-full-benchmark.sh results/my-change --target user@asus.local --with-gb7
```

输出目录里的 `sysinfo.txt`、`microbench-*.txt` 和拖窗 JSON 就是 PR 需要附的原始数据。

### 流畅度（帧节拍）

- `tools/frame-pacing/`：在浏览器里测量帧间隔（`frame-pacing.html`）并生成报告（`report.py`）。
- `tools/perf-suite/ui_smoothness_6layer.py`：从输入到合成到显示，逐层统计 p50 / p95 / p99。
- 主要看**平均 FPS、1% low、超过 16 ms 的帧占比**。90 Hz 下每帧预算是 11.11 ms。

### 正确性

改动涉及 GPU 或显示时，必须同时跑 `tools/stage4-native-metal/probes/pixel_regression.m`，结果须为 21/21 通过。只提升跑分、但破坏渲染正确性的 PR 不会被接受。
