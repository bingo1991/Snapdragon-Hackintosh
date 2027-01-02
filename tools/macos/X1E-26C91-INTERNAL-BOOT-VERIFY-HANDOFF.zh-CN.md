# ASUS Vivobook S 15 · 26C91 内置 NVMe 最终交接

更新时间：2027-01-02 12:56（Asia/Shanghai）

当前状态：**内置 26C91 Native GPU 已首次启动成功并跑完验收脚本，
结果为 38 PASS / 9 FAIL。`X1ECamera` 缺失已定位为构建时漏传
`X1E_CAMERA_LINUX`，相机 KC 已重建并写入 ESP，等待下一次启动验证。**

首次验收报告：

- `macOS 27.3.1 (26C91)`、Darwin 27.3.0；
- NativeAdrenoMetalV2 已加载，GPU DCVS 可升 OPP11（1250 MHz 级）；
- Wi-Fi 已关联、蓝牙 On 且地址有效、麦克风采样非零；
- CPU 3.4176 GHz、MEMLAT、RTC、电池/SMC/PowerLog、四个 xHCI 控制器正常；
- 显示仅保留 1440x810 2x、1600x900 2x、2880x1620 1x；
- 无 tracked crash report；
- 验收包为桌面 `x1e-verify-20270102-010758.txt/.tar.gz`。

视频验收里的 VPU FAIL 是空会话采样：同一 daemon 日志已有历史
4K HEVC 10-bit `submitted -> decoded status=0` 记录；需播放已知样片时重跑。

## 1. 最终磁盘布局

`diskutil` 重排了 GPT 条目顺序，因此 Linux 设备编号与之前不同。当前真实布局：

| 设备 | 大小 | 用途 |
| --- | ---: | --- |
| `nvme0n1p12` | 260 MiB | 内部 EFI/UniXNU、Windows、Ubuntu 引导 |
| `nvme0n1p14` | 310.1 GiB | Windows OS |
| `nvme0n1p15` | 189.7 GiB | Windows Data |
| `nvme0n1p16` | 186.3 GiB | 保留的原 macOS 27.2 APFS 容器 |
| `nvme0n1p17` | 48.4 GiB | 完整 26C91 APFS 容器（当前默认 macOS 根盘） |
| `nvme0n1p18` | 2 GiB | 原 iSC 容器（保留共享） |
| `nvme0n1p19` | 195.3 GiB | Ubuntu btrfs，当前正常挂载 `/` |
| `nvme0n1p20` | 950 MiB | Windows RECOVERY（从 GPT 备份恢复） |
| `nvme0n1p21` | 260 MiB | Windows MYASUS（从 GPT 备份恢复） |

**以后不要再把 `/dev/nvme0n1p19` 当成 macOS 或 iSC。** 它是 Ubuntu 根盘。

## 2. 已完成与已验证

### 2.1 GPT 与数据保全

- 原 27.2 APFS 分区由 macOS 原生 `diskutil apfs resizeContainer`
  从 254.5 GiB 缩到 186.3 GiB；
- 新 APFS 分区为 48.4 GiB；
- GPT 审计：修改前 20 个分区中 19 个除编号外逐字段一致；
  唯一改变的是原 macOS APFS 分区大小，并新增 `X1E26C91`；
- Windows OS/Data、Ubuntu、iSC、RECOVERY、MYASUS 的起始扇区、
  UUID、类型和属性均保留；
- Ubuntu 当前从自身分区正常挂载运行。

### 2.2 26C91 系统盘

`main-26C91.apfs` 的 48 GiB 内容已完整写入 `/dev/nvme0n1p17`。

整分区回读 SHA-256：

```text
6c995dadf1810283f0840374332c1e8a622c8403161c5feed2b983ef267ad50e
```

与原镜像记录一致。APFS 卷：

- System `Macintosh HD` UUID `F0E48403-...`
- Data UUID / Volume Group `638D99DB-...`
- Preboot、VM、Update 均存在；
- `apfs-repair-cloneinfo.py`：原 27.2 与新 26C91 均为 `CLONEINFO_OK`。

26C91 当前使用 48 GiB 容器位于 48.4 GiB 分区内；后续可安全扩展 APFS
容器使用剩余几百 MiB，不影响启动。

### 2.3 内部 UniXNU

内部 ESP 已更新为：

- DarwinBoot SHA-256
  `e9bfe57d65ac489d991a1a9d6fe3d9af8289280db98925b6b11a9d5621d45443`；
  每次启动从 UEFI `RTCInfo` payload 动态计算 RTC 偏移；
- 首次启动成功 KC SHA-256
  `67912c310c483b3473d030371280ad592c2c265c2650403ad2fe212c532df700`；
- 当前已写入的 camera KC SHA-256
  `a9cc89271259564dda552cb6b9d90738ad8f1d25f00cf158b887e24584dd8a7a`
  （107 fileset / 12 native kexts，待下一次启动验证）；
- 26C91 ADT SHA-256
  `43396a66812f4fcb9a0a8fff3d28ff947f3b9ec6581f3e397ddcb5963c07f83f`；
- trustcache/gpuaddon 已与 26C91 KC 配套；
- KC 无 GPT 维护权限标记；只允许写安全范围内的 APFS/iSC 分区；
- KC 白名单扩展到 4 段，可同时覆盖 p16 27.2、p17 26C91 和 p18 iSC；
- `verify_fileset_layout` PASS：106 fileset members、11 native kexts；
- KPI 27.3.0、APFS 3288.60.11、IOSurface 403.1.3；
- ESP `fsck.fat -n` 已执行，文件数量正常；仅有 EFI 分区 FAT 主/备 boot
  sector 的既有差异提示（offset 65），未自动修改；
- 启动参数：Native GPU 968/1000 字节，最长动态 RTC 后 994/1000；
  CPU 回退 677/1000，动态后 703/1000。

### 2.4 启动菜单顺序

内部 UniXNU 当前顺序：

1. `Windows Boot Manager`（第一且默认）
2. `Ubuntu Linux`（第二）
3. `macOS 27.3.1 26C91 (native GPU)`（第一 macOS 项）
4. `macOS 27.3.1 26C91 (CPU graphics 60 Hz)`（降级回退）
5. Exit / Restart

没有修改 UEFI `BootOrder`。

## 3. 下一次验证

1. 拔掉外置 U 盘。
2. 重启并进入内部 NVMe 的 UniXNU 菜单。
3. 选择第三项：

```text
macOS 27.3.1 26C91 (native GPU)
```

首次启动已经证明这条链路成功；本次只验证新增 `X1ECamera`：

- 打开 `X1E Camera Viewer.app`，确认 `X1ECamera` 服务出现和画面正常；
- 如使用相机扩展，运行 `x1e-camera-refresh.command`；
- 播放已知 4K HEVC/H.264 文件时重新运行 `x1e-verify-all.command`，
  不要把“无播放帧的空会话”当成解码失败。

进入桌面后建议运行：

```text
~/Desktop/x1e-verify-all.command
```

以及按需查看：

```text
~/Desktop/checklist.md
```

## 4. 失败时如何取证

从 Ubuntu 读取内部日志环：

```bash
X1E_MACHINE_ENV=/home/user/ASUS_Snapdragon_Hackintosh/x1e-27.3.1-26C91/full-usb/machine-26C91-usb.env \
sudo -E bash /home/user/ASUS_Snapdragon_Hackintosh/Snapdragon-Hackintosh-26C91-full-usb/tools/fetch-xnu-log.sh
```

日志环的物理 LBA 未变，因此设备编号变化不会影响该脚本。

不要重新运行旧的分区准备脚本；它已经完成任务。

## 5. 备份位置

Linux 文件系统：

```text
/home/user/ASUS_Snapdragon_Hackintosh/x1e-27.3.1-26C91/backups/internal-27.2-pre-26c91-20270102/
```

包含：

- 修改前 GPT：`nvme0n1-gpt.txt`
- 缩容后、恢复尾部条目前 GPT：
  `nvme0n1-gpt-after-shrink-before-tail-restore.txt`
- 最终 GPT：`nvme0n1-gpt-final-26c91.txt`
- 原 27.2 ESP：`EFI-UniXNU-27.2.tar.gz`
- 缩容后 27.2 ESP：`EFI-UniXNU-post-shrink-27.2.tar.gz`
- p20（现 p18）iSC 的完整 qcow2 备份
- 原正常 27.2 KC 与一次性 GPT 维护 KC（维护权限当前已从 ESP 移除）

## 6. 禁止事项

- 不要把 `/dev/nvme0n1p19` 当作 macOS：它是 Ubuntu；
- 不要再运行 `x1e-create-internal-26c91-partition.command --apply`；
- 不要把一次性 GPT 维护 KC 部署回日常 ESP；
- 不要改 Windows、Ubuntu、iSC 或恢复分区；
- 不要自动修改 `BootOrder` 或自动重启。

## 7. 一句话交接

内置 26C91 已完成，Windows/Ubuntu/27.2/iSC/恢复分区均已审计保留；请拔掉
U 盘，从内部 UniXNU 第三项 `macOS 27.3.1 26C91 (native GPU)` 手动启动验证。
