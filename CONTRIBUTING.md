# 参与贡献

**简体中文** · [繁體中文](CONTRIBUTING.zh-TW.md) · [English](CONTRIBUTING.en.md)

感谢你愿意改进 Snapdragon Hackintosh！为了让每个改动都**可验证、可回退、可比较**，提交 PR 时请遵守下面的约定。

## PR 必须满足的条件

### 1. 附上跑分和优化前后的对比（必填）

**没有对比数据的 PR 不会被合并。** 即使改动看起来和性能无关（例如修驱动 bug），也要证明它没有让性能退步。

- 按 [docs/zh-CN/benchmarks.md](docs/zh-CN/benchmarks.md) 的方法，在**同一台机器、同一套条件**下，先测 `main`，再测你的分支。
- 每项至少跑 3 次，取中位数。
- 用下面的表格格式填写，附上 Geekbench Browser 链接，以及 `tools/perf-suite/run-full-benchmark.sh` 输出的原始文件（可以打包成附件，也可以放到 Gist）。

| 项目 | main（前） | 本 PR（后） | 变化 |
| --- | ---: | ---: | ---: |
| GB7 CPU 单核 | | | |
| GB7 CPU 多核 | | | |
| GB7 Metal | | | |
| GB7 OpenCL | | | |
| GPU 带宽 `BENCH_BW_VEC4`（GB/s） | | | |
| Safari 拖窗平均 FPS / 1% low | | | |
| 改动涉及的专项指标（如 Wi-Fi 吞吐、启动时间、功耗） | | | |

- 改动涉及 GPU 或显示时，还必须附上 `pixel_regression` 的结果（要求 21/21 通过）。
- 成绩下降超过 2% 时，必须说明原因和取舍（例如“换来了正确性或稳定性”）。

### 2. 写清楚测试环境

机型和内存、macOS 版本和 Build、使用的启动项和启动参数、提交号，以及测试时是否接了电源、刷新率是多少。

### 3. 保证安全

- 不能写入固件分区，不能改 BootOrder，不能扩大 NVMe 写白名单的范围。
- 涉及启动链或 NVMe 的改动，要说明出问题时用户怎么回退。

### 4. 不泄露隐私和机密

- **绝对不要提交** `config/machine.env`、序列号、MLB、ECID、卷 UUID、Wi-Fi 密码、SSH 密钥、内网 IP、个人路径。
- 日志和截图在上传前要打码。“关于本机”的截图会显示序列号，请务必遮住。

### 5. 遵守许可与净室规则

- Linux / Windows 驱动和 ACPI 表只能当作规格参考，**不要把它们的代码复制进 Darwin 源码**。
- 改写 MIT / BSD / APSL 代码时，保留原版权头，并注明出处。GPL 代码只能作为独立组件使用。
- 不要提交 Apple 系统文件（IPSW、kernelcache、KDK、dyld cache），也不要提交高通、联想或 ASUS 的固件。

### 6. 代码和提交

- 一个 PR 只做一件事。大改动先开 Issue 讨论。
- 新的启动参数写进 `config/unixnu.toml` 并在 PR 里说明，默认值必须保持原有行为。
- 能在宿主上做单元测试的逻辑（例如 `tools/stage1-kc/native-*/test_*.c*`），请补测试并用 ASan / UBSan 跑通。
- 内核改动以补丁形式放进 `patches/xnu-x1e/`，并加入 `series`。
- 改了用户可见的行为，请同步更新三种语言的文档（简体中文、繁體中文、English）。如果翻译有困难，可以在 PR 里请维护者帮忙。

## 提交 Issue

请使用 Issue 模板，附上机型、macOS 版本、启动项，以及 `sudo tools/fetch-xnu-log.sh` 输出的日志（**删去序列号和 UUID**）。

## 行为准则

友善交流，对事不对人。本项目是社区独立开展的非营利项目，与 Apple、高通、联想或 ASUS 均无隶属关系。
