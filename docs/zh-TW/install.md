# 安裝教學（ASUS Vivobook S 15，Linux-only）

[简体中文](../zh-CN/install.md) · **繁體中文** · [English](../en/install.md)

本教學針對 **ASUS Vivobook S 15 S5507QAD（X1E-78-100，32 GB，2880×1620 OLED，無觸控螢幕，主動散熱）**。從解開 IPSW、建構系統碟、編譯開機程式與原生驅動，到離線寫入 APFS 與實機驗證，全部在 Linux 完成；**不需要第二台 Apple Silicon Mac**。

Lenovo Yoga Slim 7x 僅保留為上游參考與回歸基準，不是本教學的預設目標。硬體差異、證據等級與 ASUS 本機工作流程見 [ASUS 移植與 Linux-only 工作流程](asus-vivobook-s15.md)。

> [!WARNING]
> - 只在已備份的備用機實驗。修改 GPT、ESP 或離線 APFS 映像可能造成無法開機或資料遺失。
> - 不寫入韌體分割區、不移動或覆蓋既有 Windows/Ubuntu 分割區，也不在白名單外寫入。
> - 儲存庫政策是使用一次性 `BootNext`；不要為了測試改寫 `BootOrder`，必須保留 Ubuntu 與 Windows 開機項目。
> - 本專案不散布 IPSW、KDK、Apple 系統檔案或 Qualcomm/ASUS 韌體，請自行取得並在本機使用。

## 1. 環境與分割區

### 硬體與系統

- ASUS Vivobook S 15 S5507QAD，X1E-78-100，32 GB。
- 建置/維護環境：ASUS 自身的 aarch64 Ubuntu；在本機即可完成原生建置、部署、日誌擷取和 QEMU 驗證。
- macOS APFS 分割區建議至少 100 GiB，iSC 分割區 2 GiB。以下以新增 `p19`（APFS）與 `p20`（iSC）為例；**絕不能改動 p1–p18**。
- 另需約 60–100 GiB 暫存空間放 IPSW、解開元件、APFS 映像與建置輸出。空間不足時不要保留多份解壓副本。

### 韌體

韌體只從本機讀取，永不提交：

```text
<FWDIR>/qcom/gen70500_gmu.bin
<FWDIR>/qcom/gen70500_sqe.fw
<FWDIR>/qcom/x1e80100/ASUSTeK/vivobook-s15/qcdxkmsuc8380.mbn
<FWDIR>/qcom/x1e80100/ASUSTeK/vivobook-s15/...
<FWDIR>/ath12k/WCN7850/hw2.0/...
<FWDIR>/qca/...
```

可使用 `/lib/firmware` 或設定 `X1E_FW_ROOT=<路徑>`。ASUS 板級目錄必須是 `ASUSTeK/vivobook-s15`。

## 2. 備份

先確認 Ubuntu 與 Windows 都能正常開機，再備份 GPT、ESP 與 UEFI 項目：

```bash
sudo tools/backup-boot.sh
sudo sgdisk --backup=gpt-before.bin /dev/nvme0n1
efibootmgr -v > efibootmgr-before.txt
```

把備份複製到其他裝置。後續必須把 `/dev/nvme0n1` 與分割區編號換成你已確認的值。

## 3. Linux 工作區與相依套件

建議讓各倉庫位於同一層，腳本會自動尋找相鄰的 `xnulinux-dvm`：

```text
<WORKSPACE>/
  Snapdragon-Hackintosh/
  xnulinux-dvm/
  deps/firmware/
```

安裝 Linux 建置相依：

```bash
sudo apt-get install \
  clang-21 lld-21 llvm-21 llvm-21-tools \
  cmake ninja-build python3 git make patch \
  gptfdisk efibootmgr rsync zstd busybox \
  qemu-system-arm qemu-system-common \
  unifdef tcsh pax pkg-config libuuid1 uuid-dev
```

準備 DroidVM、macOS/iOS SDK、KDK 與完整的 Linux v7.3.8 原始碼。DVM 可依鎖定設定下載 SDK/KDK，也可把已驗證檔案放入其快取；這些都不入庫。參考組合為 macOS 27.2 元件 + KDK 26.5.2（25F84）與 MacOSX26.1 SDK；換版本時必須同步重新核對 DVM 輸入、KC 與 trustcache。

```bash
git clone https://github.com/Droid-VM/macOS-DroidVM.git "$WORKSPACE/xnulinux-dvm"
cd "$WORKSPACE/xnulinux-dvm"
python3 scripts/setup-env.py toolchain
python3 scripts/setup-env.py x12377
python3 scripts/setup-env.py sources
```

ASUS 的 aarch64 主機使用 DVM 的 `cctools-port-linux` 與 `bootstrap_cmds-linux` 建置原生 `toolchains/linux-aarch64/`。`tools/check-asus-env.sh` 會檢查本機架構的 Darwin 連結器。

## 4. 從 IPSW 準備 Apple 元件

自行下載相符的 UniversalMac IPSW 並放到 `deps/ipsw/`。先執行 DVM 輸入階段，按 Apple 清單驗證、解密並抽出所需成員：

```bash
cd "$WORKSPACE/xnulinux-dvm"
python3 scripts/product.py inputs
```

典型 `artifacts/27.2/` 產物：

- `os.raw`：IPSW 內的 OS 原始 APFS 容器；
- `dec/*.dmg`：解密後的 `Cryptex1,SystemOS`；
- `app-cryptex/*.dmg`：`Cryptex1,AppOS`；
- `root_hash/`：對應 root hash；
- `kernelcache.release.vma2`、`out/kc/kc27.bin` 等核心輸入。

產生專案使用的 trustcache：

```bash
cd "$WORKSPACE/Snapdragon-Hackintosh"
tools/build-trustcache.py --ipsw "$WORKSPACE/deps/ipsw/<your>.ipsw"
```

## 5. 產生 ASUS 設定

```bash
cp config/machine.env.example config/machine.env
tools/gen-identity.py --machine asus-vivobook-s15
```

確認 `config/machine.env` 含有本機獨立產生序號/MLB/ECID/MAC 前綴、`X1E_MACHINE=asus-vivobook-s15`、APFS 卷 UUID、NVMe 安全寫入區間與日誌環 LBA。**不要提交或分享 `config/machine.env`。**

分割完成並寫入 APFS/iSC 後執行：

```bash
sudo tools/detect-disk-layout.py /dev/nvme0n1 --write
```

工具會填入安全區間、日誌環 LBA 與 APFS 容器 UUID。NVMe 驅動只允許寫入這兩個 Apple 分割區內的安全範圍；其他區域必須保持唯讀。

## 6. 在 Linux 建構系統碟

此步取代上游的 `tart` 與 Apple 安裝器。完整流程見 [ASUS 文件的系統碟章節](asus-vivobook-s15.md#linux-only-系統碟建構)。

### 6.1 主 APFS 容器

把 `os.raw` 擴充到 55 GiB，並在 `System` 後加入 `Data`、`Preboot`、`VM`、`Update`：

```bash
cd "$WORKSPACE"
cp --sparse=always xnulinux-dvm/artifacts/27.2/os.raw deps/work/main.apfs
truncate -s 55G deps/work/main.apfs
python3 xnulinux-dvm/scripts/apfs-add-volumes.py add deps/work/main.apfs \
  --grow-to $((55 * 1024 * 1024 * 1024)) --group-with 0 \
  Data:D Preboot:B VM:V Update:E
```

把 System 卷的 `System/Library/Templates/Data/` 複製到 `Data`，保留數值擁有者。使用 `linux-apfs-rw` 時一次只掛一個卷；同時掛多個卷曾使宿主核心崩潰。

ASUS 上最終實測可開機的 cryptex 佈局：

- 將解密後的 `Cryptex1,SystemOS` 內容合併到 `System`，使 `/System/Library/dyld/` 在 ignition 前可見；
- `Preboot/Cryptexes/OS` 指向 `/`；
- `Cryptex1,AppOS` 放在 `Preboot/Cryptexes/App`；
- 建立 `Preboot/com.apple.security.cryptexd/Cryptexes`；
- 舊的 `Preboot/<BOOT_UUID>/cryptex1` 路徑停用。

早期只放 `Preboot/<BOOT_UUID>/cryptex1/current/os.dmg` 的佈局在 ASUS 以 `ignition boot failed: 19` 失敗（找不到 dyld shared cache），不要回退。

### 6.2 iSC 容器

先用 `mkapfs` 建 xART 空卷，再設定 role 並加入其餘兩卷：

```bash
cd "$WORKSPACE/deps/work"
truncate -s 1536M isc.apfs
unshare -r "$WORKSPACE/xnulinux-dvm/sources/apfsprogs/mkapfs/mkapfs" \
  -L xART isc.apfs 393216
python3 "$WORKSPACE/Snapdragon-Hackintosh/tools/apfs-set-role.py" isc.apfs xART 0x100
python3 "$WORKSPACE/xnulinux-dvm/scripts/apfs-add-volumes.py" add isc.apfs \
  iSCPreboot:B Hardware:H
"$WORKSPACE/xnulinux-dvm/sources/apfsprogs/apfsck/apfsck" isc.apfs
```

`apfsck` 必須回傳 0。iSC GPT 分割區建議 2 GiB：前 1536 MiB 放容器，尾部留給核心日誌環。

### 6.3 分割與寫入

只在新增空間建立兩個相鄰分割區：

```bash
sudo sgdisk -n 0:0:+253G -t 0:7C3457EF-0000-11AA-AA11-00306543ECAC -c 0:"macOS" /dev/nvme0n1
sudo sgdisk -n 0:0:+2G   -t 0:69646961-6700-11AA-AA11-00306543ECAC -c 0:"iSC" /dev/nvme0n1
```

再次核對 `lsblk`、`sgdisk -p` 與備份後，只把兩個容器寫到**新增的兩個分割區**。優先使用 `bs=16M iflag=fullblock oflag=direct conv=fsync`；也可先用 QEMU 工具修改稀疏映像再整塊寫入。不得覆蓋 Ubuntu/Windows 或 ESP。

## 7. 建置 UniXNU、DarwinBoot 與 KC

```bash
cd "$WORKSPACE/Snapdragon-Hackintosh"
export DVM_DIR="$WORKSPACE/xnulinux-dvm"
export X1E_FW_ROOT="$WORKSPACE/deps/firmware"
export X1E_CAMERA_LINUX="$WORKSPACE/linux-v7.3.8"

tools/fetch-refs.sh
tools/build-unixnu-efi.sh
tools/stage1-kernel/prepare-tree.sh
tools/stage5-wifi/prepare-ath12k.sh
export X1E_MACHINE=asus-vivobook-s15
tools/stage1-kc/build-kc-x1e.sh
```

- `X1E_CAMERA_LINUX` 僅作 ASUS 裝置樹與暫存器規格參考，不把 Linux 驅動程式碼複製進 Darwin。
- 本機 ASUS aarch64 Ubuntu 使用原生 `linux-aarch64` 工具鏈。
- 產物包括 `kc-x1e.macho`、`.adt`、`.trustcache`、`.gpuaddon`、`UniXNU.efi`、`DarwinBoot.efi`。
- 建置會自動執行 `verify_fileset_layout.py`，檢查 fileset 段包含/重疊、預連結資料、`kmod_info` 與 chained fixups。不要用 NOP、填充陣列或日誌長度維持歷史位址；前一份可開機 KC 僅作回滾備份。

## 8. 在 Linux 建置使用者空間並離線安裝

### GPU

```bash
tools/build-xnucpu-metal-linux.py
python3 tools/stage4-native-metal/build-bundle-linux.py --photos-xr
sudo tools/qemu-apfs-gpu-install.sh \
  --image /dev/nvme0n1p19 \
  --bundle deps/native-metal/build-bundle-photos-xr/NativeAdrenoMetalV2.bundle
python3 tools/add-gpu-bundle-trustcache.py \
  --bundle deps/native-metal/build-bundle-photos-xr/NativeAdrenoMetalV2.bundle \
  --original build/efi/kc-x1e.macho.trustcache \
  --output build/efi/kc-x1e.macho.trustcache.new
sudo tools/apfs-repair-cloneinfo.py /dev/nvme0n1p19 --repair
```

`build-bundle-linux.py` 從 NativeMetal `f884d7e` 匯出乾淨原始碼到建置目錄並整套套用 v59/compat/fix-*/weather 補丁，再重新產生 AIR/PM4/frontend 原始碼，透過 `deps/native-metal/tooling` 的 cargo + `llvm-objcopy` PAC 重新命名重建 arm64e `native-metal-v2-ffi` Rust 靜態庫，並用 Linux clang 編譯 C/C++/ObjC++ 單元；Mesa 只補缺失的 ir3/loop-fmad 修補並在變動時用 ninja 重編靜態庫。加上 `--photos-xr` 時會套用依 ASUS `&BGA/&RhA` 表面路徑調整的重新產生 Photos Color XR 修補。修補固定產生前端的 SHA-256 `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db`，輸入不符時直接停止。此模式只對 macOS 27.2 `26B8125` 與 macOS 27.3 `26C60` 的系統照片/WindowServer 啟用，其他版本維持原路徑。2026-12-23 ASUS 天氣深度 mip 建置得到 Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`（二進位 SHA-256 `cecf488d1f0ffa00981ffd1b61a5d85f2c45c3e13476baf824d53e96582cc294`）與 trustcache SHA-256 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`；上一版前端建置已由 WindowServer 在開機時載入且 GPU 重設為 0，而天氣建置的探針/啟動驗證在主機失聯後仍待完成。

安裝前先備份目標 macOS Data（主要工作區 p16）的舊外掛與 `build/efi/kc-x1e.macho.trustcache`。確認 `.trustcache.new` 保留全部舊模組且只新增新外掛 CDHash 後，才替換 `build/efi/kc-x1e.macho.trustcache` 並部署 ESP；舊外掛備份不要留在 ESP。`NativeAdrenoMetalV2.bundle` 安裝到主要區 Data 卷 `/Library/GPUBundles/`；`XnuCpuMetal.bundle` 要保留作 GPU 開機與診斷相依。

```bash
# 僅在核對模組數量與 CDHash 後執行
cp -f build/efi/kc-x1e.macho.trustcache.new build/efi/kc-x1e.macho.trustcache
sudo install -m 0644 build/efi/kc-x1e.macho.trustcache \
  /boot/efi/EFI/UniXNU/Payloads/kc-x1e.macho.trustcache
```

### 音訊 HAL

```bash
bash tools/stage1-kc/native-audio/hal/build-hal-linux.sh
sudo tools/qemu-apfs-install-files.py \
  --image /dev/nvme0n1p19 \
  --file build/stage5-audio/X1EAudio.driver/Contents/Info.plist=/Library/Audio/Plug-Ins/HAL/X1EAudio.driver/Contents/Info.plist:0644 \
  --file build/stage5-audio/X1EAudio.driver/Contents/MacOS/X1EAudio=/Library/Audio/Plug-Ins/HAL/X1EAudio.driver/Contents/MacOS/X1EAudio:0755
```

Linux 建置器現在產生 `arm64 + arm64e` universal HAL，並依 XNU 規則只對尾頁 `codeLimit` 內的實際位元組計算雜湊。實機已確認 ADSP/WSA 自測通過、CoreAudio 預設輸入/輸出裝置出現，揚聲器輸出正常。

### Wi-Fi 與相機

Wi-Fi supplicant 隨 KC addon 建置並離線安裝到 p19；相機使用者空間可在 Linux 交叉編譯：

```bash
bash tools/stage5-camera/build-macos.sh
bash tools/stage5-camera/cmio/build.sh
```

系統延伸功能需在 macOS 內本機簽署與核准；`tools/macos/x1e-camera-setup.sh` 只使用目標機內建 `codesign`，不需要另一台 Mac。

### 離線寫入後的必要修復

以 QEMU + `linux-apfs-rw` 寫入 Data 卷後可能留下落後的 `cloneinfo_xid`。每次離線寫 p19 後、開機進入 macOS 前執行：

```bash
sudo tools/apfs-repair-cloneinfo.py /dev/nvme0n1p19 --repair
```

## 9. 部署 ESP 並開機

內建 NVMe ESP 使用同時可鏈式啟動 Ubuntu 與 Windows 的 ASUS 選單：

```bash
sudo tools/install-nvme-esp.sh
```

腳本會備份舊 `EFI/UniXNU/`、校驗 SHA-256，並保留既有開機項目與 `BootOrder`。測試時用一次性 `BootNext`：

```bash
sudo efibootmgr --bootnext <UniXNU 四位編號>
```

重開機後：

1. 第 1 項 **Windows Boot Manager** 是預設選取項目。
2. 第 2 項 **Ubuntu Linux** 由原 ESP 檔案鏈式啟動。
3. 第 3 項 **macOS 27.3.1 26C91 (p16 primary, native GPU, USB4/TB4)** 是目前實機驗證的主要工作區；ASUS 板級預設值直接啟用 USB4 Port 0/1。
4. 第 4 項 **macOS 27.3.1 26C91 (p17 verification, native GPU, USB4/TB4)** 保留原 p17 27.3.1 容器，使用獨立 `.adt.2` 作版本升級對照。
5. 第 5/6 項為退出至韌體開機選單與重新啟動；目前內建選單不再提供 CPU 繪圖回退項。

若新 KC 進不到桌面，直接從 Linux 還原上一份穩定 KC/ADT/trustcache，不要反覆改寫其他分割區。

## 10. 進入 macOS 後的驗證

### 開機日誌

強制關機回到 Ubuntu，讀取 p20 尾部 512 KiB 日誌環：

```bash
sudo tools/fetch-xnu-log.sh
```

日誌可能含序號、UUID、MAC；對外分享前必須遮除。

### Wi-Fi

```bash
sysctl -n debug.x1e_wifi_status
sudo launchctl print system/org.x1e.wifi.supplicant
/sbin/ifconfig en0
```

`radio request failed: -19` 發生在 `en0` 註冊前，不是 Wi-Fi 最終判定。真正要看掃描、關聯、DHCP 與重開機自動重連。

### 音訊

`x1e-audio=1` 只讓引擎休眠。進桌面後手動執行：

```bash
sudo /usr/local/libexec/x1e-audio-bringup.sh
sysctl -n debug.x1e_audio_status
system_profiler SPAudioDataType
```

程式依 ASUS 單 WSA 匯流排、左右兩個 WSA884x、共用 GPIO12 重設與 2 聲道輸出實作。實機已確認 CoreAudio 預設輸入/輸出裝置存在（2 聲道、48 kHz），揚聲器輸出正常，並在 2026-12-23 修正 WCD9385 MIC BIAS3 後確認內建 DMIC 非零擷取（開機自測 `pk=577, nz=58367`；即時探測 `pk=345, nz=56372`）。

### 相機

```bash
sudo sysctl -w debug.x1e_camera=2
sysctl -n debug.x1e_camera_status
sudo sysctl -w debug.x1e_camera=3
sudo sysctl -w debug.x1e_camera_stream=1
/usr/local/bin/x1e-camsnap -s 4 -o ~/Desktop/x1e-camera-test.ppm
open "/Applications/X1E Camera.app"
sudo /usr/local/libexec/x1e-camera-setup.sh
/usr/local/bin/x1e-avcapture-test 5 /tmp/camera.png 720
```

目前 KC 已將 `X1ECamera` 作為最後一個 fileset 加入，p16 主要區與 p17 驗證項均以 `x1e-camera=3` 允許取流。驅動走 `OV02C10 → CSIPHY4 → CSID0 → IFE0`，不碰 Yoga 專用快門 GPIO99 與隱私燈 GPIO110，並以感測器 HFLIP/VFLIP 校正 ASUS 模組的 180° 安裝方向。實機取流與本機預覽已驗證；若使用 Photo Booth/FaceTime，仍須確認 `X1E Camera Extension` 已在「隱私與安全性」中核准。

### 藍牙

在 ASUS Ubuntu 主機上，將已驗證的 BlueTool 替代服務與開機 handoff 直接寫入離線 macOS 資料卷：

```bash
sudo tools/stage5-bt/deploy-offline.sh --image /dev/nvme0n1p19
```

指令碼會建置並簽署 `x1e-bluetool`，將替代服務的 plist 安裝至 `/usr/local/libexec/org.x1e.bluetool.plist`（**不放 `/Library/LaunchDaemons`**，避免 launchd 在開機早期自動載入而與 stock 端點衝突），並把舊的 `/Library/LaunchDaemons/org.x1e.bluetool.plist`（及閒置殘留 `/usr/local/etc/x1e-bluetool.plist`）改名為 `.disabled-20270101`。接著安裝 `x1e-bluetooth-boot.sh` 與 `/Library/LaunchDaemons/org.x1e.bluetooth-boot.plist`。開機作業先以 plist 形式 `launchctl bootout system /System/Library/LaunchDaemons/com.apple.BlueTool.plist` 卸載並確認 stock `com.apple.BlueTool` 端點已釋放，再等待 `/dev/cu.BLTH` 與 `debug.x1e_bt_stats` 的 `status=2 err=0`；隨後把替換 plist 暫存至 `/Library/LaunchDaemons/org.x1e.bluetool.plist` 執行 `launchctl bootstrap`（launchd 拒絕從 `/usr/local/libexec` 直接 bootstrap system job），成功後立即移出該副本，避免下次開機提前自動載入。之後等待替代 listener 穩定運行並重新啟動 `com.apple.bluetoothd`。只有 `debug.x1e_bt_stats` 出現 `tty: ... open=1`（bluetoothd 已透過替代服務開啟序列埠）才記錄成功；任一步失敗都會回滾並恢復 stock 服務，並記錄失敗原因。

手動於 macOS 安裝時：

```bash
sudo install -o root -g wheel -m 755 build/stage5-bt/x1e-bluetool /usr/local/libexec/x1e-bluetool
sudo install -o root -g wheel -m 644 tools/stage5-bt/org.x1e.bluetool.plist /usr/local/libexec/org.x1e.bluetool.plist
sudo install -o root -g wheel -m 755 tools/stage5-bt/x1e-bluetooth-boot.sh /usr/local/libexec/x1e-bluetooth-boot.sh
sudo install -o root -g wheel -m 644 tools/stage5-bt/org.x1e.bluetooth-boot.plist /Library/LaunchDaemons/org.x1e.bluetooth-boot.plist
sudo mv /Library/LaunchDaemons/org.x1e.bluetool.plist /Library/LaunchDaemons/org.x1e.bluetool.plist.disabled 2>/dev/null || true
sudo launchctl disable system/com.apple.BlueTool
sudo launchctl bootout system /System/Library/LaunchDaemons/com.apple.BlueTool.plist 2>/dev/null || true
sudo launchctl enable system/org.x1e.bluetool
sudo cp /usr/local/libexec/org.x1e.bluetool.plist /Library/LaunchDaemons/org.x1e.bluetool.plist
sudo launchctl bootstrap system /Library/LaunchDaemons/org.x1e.bluetool.plist
sudo mv /Library/LaunchDaemons/org.x1e.bluetool.plist /Library/LaunchDaemons/org.x1e.bluetool.plist.disabled
sudo launchctl kickstart -k system/com.apple.bluetoothd
```

ASUS 必須安裝 `x1e-bluetool` 替代服務：stock `BlueTool` 會讓控制器停在 `State: Off` / `Address: NULL`，即使核心驅動已載入韌體並提供 `/dev/cu.BLTH`。驗證：`launchctl print system/org.x1e.bluetool` 為 running，`sysctl debug.x1e_bt_stats` 的 `tty:` 行 `open=1`，`system_profiler SPBluetoothDataType` 為 `State: On` 且 `Address` 非空。舊的 `/private/var/log/x1e-bluetooth-boot.log` 成功行曾在 listener 被拒時誤報；修復後的內含 `registered com.apple.BlueTool; bluetoothd opened /dev/cu.BLTH`。

### 顯示預設值與模式

以 `tools/macos/make-display-override.py --machine asus-vivobook-s15 --out build/display-override/asus-vivobook-s15` 產生 ASUS 顯示 override，再將 `DisplayVendorID-610/*` 安裝到 `/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-610/`。將 `tools/macos/com.x1e.display-default.plist` 安裝為 `~/Library/LaunchAgents/com.x1e.display-default.plist`（預設 `--ensure 1440 810`）。目前暴露 `1440×810`（2880×1620 backing）、`1600×900`（3200×1800 backing）與原生 `2880×1620` 1×；1× 模式可能需在「系統設定 > 顯示器 > 進階…」開啟「顯示所有解析度」。修改 override 後需登出再登入（或重新開機）生效。

### 遠端診斷

在 macOS 啟用 Remote Login，之後可在本機 Terminal 或區域網路 SSH 用戶端取得日誌及執行唯讀診斷：

```bash
sudo /usr/local/libexec/x1e-enable-remote.sh
```

### 已知限制 / 尚未在預設建置驗證

- **Apple Account / App Store 登入**：已簽章的本機 MobileActivation 橋接（`x1e-absentd`，透過 `k27-deny-exec` 安裝）已進入預設建置，可使 `mobileactivationd` 保持執行；ASUS 已於 2026-12-22 實測互動式 Apple Account 登入成功並在本機啟用尋找我的 Mac（見 ASUS 狀態說明）。橋接對 BAA/DCRT/UCRT/證明請求回傳乾淨的本機錯誤，不是 SEP 繞過；App Store 登入也已驗證（可能有顯示/UI 類 bug，待排查），依賴 SEP/OIC 的進階啟用鎖/遺失模式證明仍不完整。
- **USB4 / Thunderbolt 4**：26C91 組合 KC 已用 `X1E_USB4=1` 編入 `X1EUsb4`；ASUS 預設啟用板級遮罩 `0x3`（SoC Port 0/1），26C91 已實測兩條 Thunderbolt/USB4 匯流排最高 40 Gb/s。主項原始 960 位元組，加最大動態 RTC 後為 986/1000 位元組；p17 驗證項為 966/992 位元組。
- **Hexagon NPU / CDSP**：26C91 組合 KC 已包含預設惰性的 `X1ECdspNpu`。Linux 的 `tools/cdsp-npu/build.sh` 同時建置 Hexagon v73 skeleton 與 `libcdsprpc.dylib`、`x1e-npud`、`x1e-ane-stat`、`x1e-aned`；host/autostart 與 QEMU 數值回歸通過，首次實機由桌面 `x1e-npu-bringup.command` 只啟動前景 `x1e-npud`。
- **上游新 Metal 前端功能**：AIR 編譯池、磁碟 pack 快取、動態 threadgroup 特化與 A740 blit/UCHE 改動已從合併後的 NativeMetal/Mesa 原始碼重建進 ASUS Linux GPU bundle（Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`），並在 `26B8125` 上由 WindowServer 載入；天氣深度 mip 重建加入 TILE6_3 深度/模板 mip 支援，5 級探針通過且天氣可正常啟動；已登入工作階段中的 Photos 圖庫/UI 驗證與 ASUS 效能跑分仍待完成。

## 11. 還原與疑難排解

- **黑畫面 / WindowServer 卡住**：回 Linux 還原穩定 KC/ADT/trustcache；可先進入第 4 項 p17 驗證區，確認既有的 26C91 根卷與使用者空間仍可用。
- **iSC/日誌環不可用**：重新檢查 `tools/detect-disk-layout.py`，確認 p20 為 iSC 類型且相鄰 APFS。
- **離線寫入後進不了使用者空間**：先在 Linux 執行 `tools/apfs-repair-cloneinfo.py --repair`。
- **還原 ESP/開機項目**：使用 `tools/backup-boot.sh` 產生的 `RESTORE.md`；還原備份內容，不要移動既有分割區。
- **移除實驗系統**：刪除 ESP 上的 `EFI/UniXNU/` 與獨立 UniXNU 項目，再只刪除你建立的 APFS/iSC 分割區；不要刪 p1–p18。

更完整的硬體狀態、風險與排錯流程見 [ASUS 移植與 Linux-only 工作流程](asus-vivobook-s15.md)。
