# Optional XR compatibility for Photos

[简体中文](README.md) · [繁體中文](README.zh-TW.md)

[Issue #5](https://github.com/sqlsec/Snapdragon-Hackintosh/issues/5) reports that Photos exits when setting an extended CAMetalLayer format on the built-in display with Color LCD. This fork ports the fix to a Linux-only build and enables it only for system Photos and WindowServer on macOS 27.2 build `26B8125` (current ASUS system) and upstream macOS 27.3 build `26C60`. Other builds fall back to the original path after checking `sysctl -n kern.osversion`.

## Build and rollback

Prepare NativeMetal and Mesa using the [installation guide](../../../docs/en/install.md). The ASUS workflow builds directly on Ubuntu without a second Mac. The two configurations use different output roots, but still back up the existing p19 plugin and trustcache before installing.

```bash
python3 tools/stage4-native-metal/build-bundle-linux.py --photos-xr
```

The output is `deps/native-metal/build-bundle-photos-xr/NativeAdrenoMetalV2.bundle`. The script checks the pinned ASUS v59 frontend hash and applies `frontend.patch` only to that snapshot; a mismatch stops the build. Install the matching trustcache update and reboot so Photos and WindowServer load the same plugin. To roll back, restore the saved plugin and trustcache, or rebuild without `--photos-xr`, reinstall, and reboot.

## Scope

- The opt-in build adds the XR capability query only in system Photos and WindowServer. Photos uses FP16 intermediate textures to write formats 552–555. WindowServer can test its own XR textures. Importing an external shared XR surface requires matching format, layout, write generation and seed, and permits reads only. Surface metadata provides consistency checks without authenticating the sender.
- After a validated 554 store, the gallery checks the built-in display window and layer. Rebinding requires a single visible matching target in the same window. It stops if the previous layer is still visible, the target is ambiguous or its properties differ. Turning Full HDR off withdraws the plugin’s EDR request while keeping the same layer under observation. Turning it back on triggers another check of the window, display and layer uniqueness. The plugin does not write preferences or change the display color profile.
- On ARM64, eligible Photos 554 stores use NEON for groups of eight pixels and scalar conversion for the tail. Fence waits, locking, seed validation and publication keep their ordering.

83ED is the test model. Runtime checks cover the kernel build, process identity and X1-85 chip. The synthetic Mac model is not used to identify the board. The renderer can compile Metal shaders before the gallery appears, so the Photos process on that device uses the Tier 2 argument-buffer compilation option across stages. The override excludes OpenCL and other applications. Only a missing Core Image name in a lookup without function constants can trigger an exact-name fallback in the original library.

Closing the window clears the gallery state. After resizing, the original layer can confirm its new dimensions or a new validated store can trigger matching. Periodic checks still verify foreground state, display, visibility and preferences. An unchanged layer that already owns the request skips the full layer-tree scan.

A frame awaiting writeback cannot be reused. Main and submit threads reject this conflict immediately. Other threads may wait up to 350 ms. Aborted writes are quarantined before their reservations are released. Each XR intermediate surface is capped at 128 MiB. Each command buffer can retain at most 128 MiB of XR copy staging in total. Concurrent surfaces and command buffers have separate limits.

When returning to the library from the sidebar, a window update or a matching FP16 draw can trigger an earlier check. Only the main thread can revalidate layer ownership and restore EDR. Duplicate notifications coalesce and stale callbacks expire. If the previous layer has detached, the plugin tries a same-size replacement early and keeps the original timed retries.

## Validation

On Linux, `test_pixels.cpp` covers both scalar and aarch64 NEON paths:

```bash
clang++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Itools/stage4-native-metal/photos \
  tools/stage4-native-metal/photos/test_pixels.cpp -o /tmp/test_photos_pixels
/tmp/test_photos_pixels
```

The full concurrency, gallery, cancelled-write and IOSurface tests still run with `bash tools/stage4-native-metal/photos/test.sh` on an Apple Silicon Mac with the macOS 27 SDK.

On the target, compare default and opt-in builds for Color LCD launch, thumbnails, repeated sidebar navigation, individual photos, editing and returning, toggling Full HDR off and back on in one window, and click response. Keep kernel, scaling, brightness and preferences fixed. The standalone `layer_formats.m` process does not have the Photos identity, so it cannot validate this path on its own. Follow the [benchmark protocol](../../../docs/en/benchmarks.md) for performance and pixel regression.
