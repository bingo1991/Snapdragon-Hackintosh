#!/bin/sh
# Read-only macOS-side diagnostics for IOGPU's Metal plugin discovery.
# Installed as a one-shot LaunchDaemon; output is read back from the Data volume.
set -u

LOG=/private/var/tmp/x1e-gpu-probe.log
exec >"$LOG" 2>&1

echo "=== x1e-gpu-probe $(/bin/date) ==="
echo "uname: $(/usr/bin/uname -a 2>&1)"
echo "boot-args: $(/usr/sbin/nvram -p 2>&1)"

echo "=== IOAccelerator / XnuCpuMetalAccelerator ==="
/usr/sbin/ioreg -r -c XnuCpuMetalAccelerator -l 2>&1 || true
/usr/sbin/ioreg -r -c IOAccelerator -l 2>&1 || true
/usr/sbin/ioreg -r -c NativeAdrenoGpuPublished -l 2>&1 || true

echo "=== Bundle metadata ==="
for path in \
  /Library/GPUBundles \
  /Library/GPUBundles/NativeAdrenoMetal.publish \
  /Library/GPUBundles/XnuCpuMetal.bundle \
  /Library/GPUBundles/XnuCpuMetal.bundle/Contents \
  /Library/GPUBundles/XnuCpuMetal.bundle/Contents/MacOS/XnuCpuMetal \
  /Library/GPUBundles/NativeAdrenoMetalV2.bundle \
  /Library/GPUBundles/NativeAdrenoMetalV2.bundle/Contents \
  /Library/GPUBundles/NativeAdrenoMetalV2.bundle/Contents/Info.plist \
  /Library/GPUBundles/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2 \
  /Library/GPUBundles/NativeAdrenoMetalV2.bundle/Contents/_CodeSignature \
  /Library/GPUBundles/NativeAdrenoMetalV2.bundle/Contents/_CodeSignature/CodeResources
do
  echo "--- $path"
  /bin/ls -ledO@ "$path" 2>&1 || true
  if [ -x /usr/bin/xattr ]; then
    /usr/bin/xattr -l "$path" 2>&1 || true
  fi
done

echo "=== Info.plist ==="
/usr/bin/plutil -p /Library/GPUBundles/NativeAdrenoMetalV2.bundle/Contents/Info.plist 2>&1 || true

echo "=== codesign: Native ==="
/usr/bin/codesign --verify --deep --strict --verbose=4 \
  /Library/GPUBundles/NativeAdrenoMetalV2.bundle 2>&1
echo "verify_rc=$?"
/usr/bin/codesign -dvvv \
  /Library/GPUBundles/NativeAdrenoMetalV2.bundle 2>&1 || true

echo "=== codesign: CPU reference ==="
/usr/bin/codesign --verify --deep --strict --verbose=4 \
  /Library/GPUBundles/XnuCpuMetal.bundle 2>&1
echo "verify_rc=$?"

echo "=== filesystem mount/firmlink ==="
/bin/df -P /Library/GPUBundles 2>&1 || true
/sbin/mount | /usr/bin/grep -E ' on /(System/Volumes/)?(Data|Library|System) ' 2>&1 || true

sleep 25
echo "=== unified log: Metal / GPUBundles / WindowServer ==="
/usr/bin/log show --last 5m --style compact --predicate \
  'process == "WindowServer" AND (eventMessage CONTAINS[c] "Metal" OR eventMessage CONTAINS[c] "GPUMetal" OR eventMessage CONTAINS[c] "GPUBundles" OR eventMessage CONTAINS[c] "bundle" OR eventMessage CONTAINS[c] "plugin" OR eventMessage CONTAINS[c] "accelerator")' \
  2>&1 | /usr/bin/tail -n 300 || true

echo "=== done ==="
