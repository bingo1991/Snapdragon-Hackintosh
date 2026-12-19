# 照片的可选 XR 兼容模式

[繁體中文](README.zh-TW.md) · [English](README.en.md)

[问题 #5](https://github.com/sqlsec/Snapdragon-Hackintosh/issues/5) 记录了内屏使用 Color LCD 时，照片在设置 CAMetalLayer 扩展格式时退出的现象。本 fork 已将它移植到纯 Linux 构建链，仅对 macOS 27.2 `26B8125`（ASUS 当前系统）和上游 macOS 27.3 `26C60` 的系统照片与 WindowServer 启用。其他构建会按 `sysctl -n kern.osversion` 自动回到原路径。

## 构建和回退

按[安装文档](../../../docs/zh-CN/install.md)准备 NativeMetal 与 Mesa。ASUS 工作流直接在 Ubuntu 上构建，不依赖第二台 Mac；两次构建输出到不同目录，但安装前仍应备份 p19 现有插件和 trustcache。

```bash
python3 tools/stage4-native-metal/build-bundle-linux.py --photos-xr
```

输出位于 `deps/native-metal/build-bundle-photos-xr/NativeAdrenoMetalV2.bundle`。脚本检查固定的 ASUS v59 前端哈希，只在该快照上应用 `frontend.patch`；哈希不匹配时立即停止。安装后同步更新 trustcache 并重启，使照片和 WindowServer 使用同一版插件。回退时恢复先前保存的插件、trustcache，或不带 `--photos-xr` 重建并重新安装，然后重启。

## 适用范围

- 在启用的构建中，仅系统照片和 WindowServer 加入 XR 能力查询。照片通过 FP16 中间纹理写回 552–555 格式。WindowServer 可自检本地 XR 纹理，外部共享图面的 XR 导入须核对格式、布局、写入代次和种子，且只允许读取。图面标记用于一致性检查，不提供身份认证。
- 图库在一次有效的 554 写回后检查内屏窗口和图层。重新绑定要求同一窗口中唯一可见的匹配目标。原层仍可见、目标有歧义或属性不符时不切换。关闭完整 HDR 时，插件撤回自己的 EDR 请求并继续观察原图层。重新开启后会复核窗口、显示器和图层的唯一性。插件不写用户偏好，不改变显示器颜色描述文件。
- 在 ARM64 上，符合条件的照片 554 写回使用 NEON 处理完整的 8 像素组，尾部仍用标量转换。等待栅栏、锁、种子验证和发布顺序保留。

83ED 是测试机型。运行时检查系统构建号、应用身份与 X1-85 芯片，不根据虚拟机报告的 Mac 型号猜测主板。照片的 Metal 着色器在图库出现前就可能编译，因此该设备在照片进程中使用 Tier 2 参数缓冲区编译选项，不对 OpenCL 或其他应用启用。仅在不带函数常量的 Core Image 名称查询未命中时尝试从原库恢复同名函数。

窗口关闭会清除图库状态。调整大小后须由原图层确认新尺寸，或凭新的有效写回重新匹配。定时检查仍会核对前台状态、显示器、可见性和偏好，稳定的已接管图层不重复扫描整棵图层树。

未完成写回的同一帧不能被重用。主线程与提交线程直接拒绝这种冲突，其他线程最多等待 350 毫秒。写回中断时，插件会在释放预留前隔离未完成的写入。每个 XR 中间图面最多 128 MiB，每个命令缓冲区累计最多保留 128 MiB 的 XR 复制暂存。并发图面及命令缓冲区分别计费。

从侧栏返回图库时，窗口更新或匹配的 FP16 绘制可以提前触发检查。只有主线程能重新确认图层归属并恢复高光。重复通知会合并，过期回调会失效。若同尺寸图层已移除，插件会提前尝试绑定新图层，原有定时重试仍保留。

## 验证

Linux 上的 `test_pixels.cpp` 会同时覆盖标量与 aarch64 NEON 路径：

```bash
clang++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Itools/stage4-native-metal/photos \
  tools/stage4-native-metal/photos/test_pixels.cpp -o /tmp/test_photos_pixels
/tmp/test_photos_pixels
```

完整的并发、图库、写回取消和 IOSurface 测试仍需在带 macOS 27 SDK 的 Apple 芯片 Mac 上运行 `bash tools/stage4-native-metal/photos/test.sh`。

实机请比较默认版和启用版的 Color LCD 启动、缩略图、反复切换侧栏、单张查看、编辑与返回、同一窗口关闭再开启完整 HDR 及点击响应。保持同一内核、缩放、亮度和偏好。独立的 `layer_formats.m` 进程不具备照片的身份，不能单独验证本路径。性能和像素回归按[基准规范](../../../docs/zh-CN/benchmarks.md)测量。
