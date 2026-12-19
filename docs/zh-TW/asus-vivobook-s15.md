# ASUS Vivobook S 15 移植與 Linux-only 工作流程

[简体中文](../zh-CN/asus-vivobook-s15.md) · **繁體中文** · [English](../en/asus-vivobook-s15.md)

狀態日期：2026-12-19。目標機：**ASUS Vivobook S 15 S5507QAD / X1E-78-100 / 32 GB / 2880×1620 OLED / 無觸控螢幕 / 主動散熱**。

本分支的核心最佳化是：**從系統碟建構到使用者空間編譯都不需要另一台 Apple Silicon Mac**。以下只有已在 ASUS 或其 Linux 宿主確認的結果才標為「實測」，並區分「已建置/宿主模擬」與「未移植」。

## 1. 目前狀態

<p align="center">
  <img src="../../.images/info.png" alt="ASUS Vivobook S 15 實機執行 macOS 27 的關於本機與系統資訊截圖" width="100%">
</p>

<p align="center">
  <sub>ASUS Vivobook S 15 實機執行 macOS 27：產品名稱與 Qualcomm CPU 已顯示；相容性「名稱」欄位暫時保留 MacBook Pro。</sub>
</p>

| 項目 | 證據 | 結論 |
| --- | :---: | --- |
| GPU Native 進桌面 | ASUS 實測 | 預設第 1 項可進桌面，圖形加速正常 |
| 32 GB 記憶體 | ASUS 實測 | 系統資訊顯示 32 GB |
| 2880×1620 OLED 與顯示模式 | 部分實測 | 面板與 120 Hz 已實測；新的專用 ProductID、預設 1920×1080 與 16:9 HiDPI Override 已實作並部署，待重開驗證 |
| 可見裝置名稱與 CPU 品牌 | 部分實測 | 「關於本機」大標題與系統資訊「晶片」已顯示 ASUS Vivobook S 15 / Qualcomm Snapdragon X Elite X1E-78-100；相容性「名稱」仍顯示 MacBook Pro，內部身分保留 MacBookPro17,1 |
| 內建 NVMe p19/p20 | ASUS 實測 | p19 APFS 根卷、p20 iSC；p1–p18 未移動 |
| 鍵盤與指標 | ASUS 實測 | 修正 GENI I²C 串流後，基本鍵盤與指標可用；Fn/多媒體鍵、亮度與音量鍵、鍵盤背光仍待修 |
| TimeSync / clocksyncd | ASUS 實測 | 設定 `timesync_local=0` 並清除不存在的 Apple PMU 溫度感測器映射後，WindowServer 正常初始化；硬體 RTC 持久時間未接入 |
| Wi-Fi | ASUS 實測 | 可掃描並關聯 5 GHz 網路；首次開機偶有 `en0`/radio 競態，重新啟動後恢復 |
| 音訊 | 尚不可用 | 單 WSA 匯流排、2× WSA884x、共用 GPIO12 與 2 聲道已適配；macOS 實機仍無音訊輸出 |
| 相機 | 尚不可用 | OV02C10 → CSIPHY4 → 完整 CSID0 → IFE0 已適配並經宿主模擬；穩定 KC 尚未啟用實機取流與 CMIO |
| USB-C×2 / USB-A×2 / TF | 已建置 | ASUS DWC3 拓撲已實作；完整周邊回歸未完成 |
| 多檔 16:9 顯示模式 | 待驗證 | 預設邏輯 1920×1080，並提供 1024×576 到 2880×1620 的常用 16:9 HiDPI 檔位；待系統設定頁實測 |
| ASUS 風扇/EC | 未移植 | 已停用 Yoga EC，未讀取 ASUS 風扇 |
| 隱私管理、定位、螢幕錄製權限 | 尚不可用（已定位） | SecurityPrivacyExtension 啟動後同步等待 `com.apple.communicationtrustd.service`，主執行緒卡在 `mach_msg2_trap`；TCC 資料庫與 `tccd` 運作正常 |
| WorkBuddy、天氣等 App | 尚未排查完 | 仍有啟動崩潰，已保留日誌待後續處理 |
| 藍牙、睡眠/喚醒、外接顯示 | 待驗 | 不在目前確認主路徑內 |

> [!NOTE]
> `radio request failed: -19` 是系統第一次要求開啟無線電時 `en0` 尚未註冊的競態；驅動之後仍會到 `radio on applied` 與 stage 4，不是 Wi-Fi 硬體失敗。

2026-12-19 的關鍵開機修正：`timesync_local=0` 已讓 `IOTimeSyncClockManager` 完成註冊，但 `MacBookPro17,1` 的 `target-type=J293` 被 Apple `IOgPTPPlugin` 對應到不存在的 `PMU tdev7` HID 溫度感測器，導致 `IOTimeSyncgPTPManager::start` 中止。建置時清除此機型的 `TemperatureSensor` 對應後，gPTP/clocksyncd 可正常註冊，GPU Native 預設項成功進桌面。目前仍使用固定時間種子，PMK8350 RTC 與 UEFI `RTCInfo` offset 的持久時間修正尚未接入。

## 2. 與上游 Yoga 的硬體差異

| 子系統 | ASUS S5507QAD | 上游 Yoga Slim 7x |
| --- | --- | --- |
| 面板 | 2880×1620，340×190 mm，無瀏海/觸控；多檔 HiDPI 已實作，待重開確認 | 2944×1840，90 Hz，有觸控與瀏海 |
| 鍵盤 | GENI `0x00B94000`、位址 `0x3A`、0B05:4543、report `0x36/0x37` | GENI `0x00B80000`、048D:8987、`0x32/0x33` |
| 觸控板 | GENI `0x00B80000`、位址 `0x15`、093A:3016、desc `0x01` | 同位址匯流排、`0x2C`、desc `0x20` |
| 觸控螢幕 | 此 SKU 沒有，ADT 不產生節點 | Goodix 27C6:0123 |
| USB | MP `0x0A400000`（右 A×2）、C0 `0x0A600000`、C1 `0x0A800000`、TF `0x0A200000` | 上游三控制器表 |
| 音訊 | 單 WSA `0x06B10000`；WSA884x dev2=左、dev1=右；共用低有效重設 GPIO12；mask `0x3` | 雙 WSA、4 聲道 |
| 相機 | OV02C10 經 CCI1/i2c1 `0x36` → CSIPHY4 → 完整 CSID0 → IFE0；無 GPIO99/GPIO110 | CSID-lite0 → IFE-lite0，有快門/LED |
| 韌體路徑 | `qcom/x1e80100/ASUSTeK/vivobook-s15/` | `LENOVO/83ED/` |
| 散熱 | 有主動風扇，但 ASUS EC 協定未移植 | Yoga EC 讀取已驗證 |

ASUS 資料位於 `tools/stage1-kernel/build_x1e_adt.py` 的 `MACHINES["asus-vivobook-s15"]`；編譯巨集位於 `tools/stage1-kc/X1EMachineDefs.h`；以 `X1E_MACHINE=asus-vivobook-s15` 選擇。

## Linux-only 系統碟建構

上游需要 Mac 的真正原因是「以 Apple 安裝器產生 iSC/Preboot/Data」。本分支把此步拆成可審計的 Linux 操作；以下方法已用 27.2 元件於 ASUS 實測開機到使用者空間。

### 輸入與邊界

需要：

- 自備且已校驗的 UniversalMac IPSW；
- DVM `scripts/product.py inputs` 產物；
- `apfsprogs`、`linux-apfs-rw`、QEMU 與可執行 `linux-apfs-rw` 的 Linux 核心；
- 只在未掛載映像或專用 APFS/iSC 分割區操作。

不要同時在宿主 `linux-apfs-rw` 掛多個磁碟區寫入；ASUS 建置採 QEMU 內 `linux-apfs-rw`，一次只掛一個磁碟區。

### 1. 元件與 trustcache

```bash
cd "$WORKSPACE/xnulinux-dvm"
python3 scripts/product.py inputs

cd "$WORKSPACE/Snapdragon-Hackintosh"
tools/build-trustcache.py --ipsw "$WORKSPACE/deps/ipsw/<your>.ipsw"
```

`artifacts/27.2/` 需有 `os.raw`、解密 SystemOS/AppOS DMG 與 root hash。trustcache 必須與最終系統碟版本一致。

### 2. 主 APFS 容器

以 OS 原始容器擴充到 55 GiB，加入同組 Data 與 Preboot、VM、Update：

```bash
cd "$WORKSPACE"
cp --sparse=always xnulinux-dvm/artifacts/27.2/os.raw deps/work/main.apfs
truncate -s 55G deps/work/main.apfs
python3 xnulinux-dvm/scripts/apfs-add-volumes.py add deps/work/main.apfs \
  --grow-to $((55 * 1024 * 1024 * 1024)) --group-with 0 \
  Data:D Preboot:B VM:V Update:E
```

把 `System/Library/Templates/Data/` 複製到 Data，保留數值擁有者 `0:0`/`0:80` 與權限。其餘由 QEMU APFS 工具離線加入。

### 3. 實際可開機的 cryptex 佈局

只把 SystemOS 放在 `Preboot/<BOOT_UUID>/cryptex1/current/os.dmg` 在 ASUS 失敗：

```text
shared cache not found: root = system volume, path = System/Library/dyld/
ignition boot failed: 19
```

ASUS 可開機佈局：

1. 將解密 `Cryptex1,SystemOS` 合併進 `System`，讓 `/System/Library/dyld/` 在 ignition 前存在。
2. 建立 `Preboot/Cryptexes/OS -> /`。
3. 把 `Cryptex1,AppOS` 放到 `Preboot/Cryptexes/App`。
4. 建立 `Preboot/com.apple.security.cryptexd/Cryptexes`。
5. 將舊 `Preboot/<BOOT_UUID>/cryptex1` 改名為 `cryptex1.disabled`。

最後用 `apfsck` 檢查。此為 ASUS 實測；換 macOS 版本後必須重新核對 ignition。

### 4. iSC 容器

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

iSC GPT 分割區用 2 GiB：前 1536 MiB 放容器，剩餘空間包含尾部 1 MiB 核心日誌環。`apfsck` 必須回傳 0。

### 5. GPT 與寫入

目前 ASUS 磁碟保留 p1–p18，只使用新增空間：

- p19：Apple APFS，253 GiB；
- p20：Apple Silicon boot/iSC，2 GiB。

核對 `sgdisk -p`、備份與 `lsblk` 後再寫入：

```bash
sudo dd if="$IMAGE" of="$TARGET_PARTITION" bs=16M \
  iflag=fullblock oflag=direct conv=fsync status=progress
```

再執行 `sudo tools/detect-disk-layout.py /dev/nvme0n1 --write`，使白名單、日誌環 LBA 與 UUID 匹配。

### 6. 離線修改與 QEMU 閉環

QEMU APFS 工具把目標分割區視為未掛載區塊裝置，不依賴宿主 APFS：

- `tools/qemu-apfs-inspect.sh`：唯讀列出/擷取；
- `tools/qemu-apfs-install-files.py`：保留 mode/uid/gid 複製檔案；
- `tools/qemu-apfs-gpu-install.sh`：安裝 GPU bundle；
- `tools/qemu-apfs-seed-user.py`：建立自動登入使用者，`--password` 必須明示提供；
- `tools/apfs-repair-cloneinfo.py --repair`：修復離線寫後的 `cloneinfo_xid`。

**硬規則：** 每次經 QEMU/linux-apfs-rw 寫 p19 後，在開機 macOS 前執行：

```bash
sudo tools/apfs-repair-cloneinfo.py /dev/nvme0n1p19 --repair
```

第一次離線安裝 GPU bundle 後，此問題曾使系統停在 `/sbin/launchd` 前；修復 Data 卷 superblock 的 `cloneinfo_xid` 後恢復。

### 7. QEMU 能證明與不能證明什麼

QEMU + AAVMF 唯讀接上真實 ESP 可驗證：

- `UniXNU.efi` 載入選單 TOML；
- `DarwinBoot.efi` 驗證參數並載入 KC/ADT/trustcache/addon；
- `ExitBootServices` 與 hand-off 到核心。

QEMU `virt` 沒有 ASUS GIC/DWC3/SMMU/顯示硬體，不能取代真機 APFS、使用者空間、GPU、Wi-Fi、音訊與相機驗證。

## 為什麼 Linux 編譯鏈足夠

### DVM 與 XNU/KC

```bash
export DVM_DIR="$WORKSPACE/xnulinux-dvm"
export X1E_FW_ROOT="$WORKSPACE/deps/firmware"
export X1E_CAMERA_LINUX="$WORKSPACE/linux-v7.3.8"
export X1E_MACHINE=asus-vivobook-s15

tools/fetch-refs.sh
tools/build-unixnu-efi.sh
tools/stage1-kernel/prepare-tree.sh
tools/stage5-wifi/prepare-ath12k.sh
tools/stage1-kc/build-kc-x1e.sh
```

ASUS 的 aarch64 Ubuntu 主機使用 DVM 原生 `toolchains/linux-aarch64`；EDK2 `GenFw` 亦按本機 aarch64 架構重建。

### GPU 外掛

- `tools/build-xnucpu-metal-linux.py`：以 LLVM 21 與 cctools 建 `XnuCpuMetal.bundle` arm64/arm64e slice，並為 arm64e Objective-C metadata 建連結樁。
- `tools/stage4-native-metal/link-bundle-linux.py`：以 cctools、Mesa 靜態庫與精確符號樁連結 `NativeAdrenoMetalV2.bundle`，再更新 ad-hoc CodeDirectory。
- `tools/add-gpu-bundle-trustcache.py`：把所有 Mach-O slice CDHash 加入 KC trustcache 本機模組。

### 音訊、Wi-Fi 與相機

- `tools/stage5-wifi/build-supplicant-macos.sh`：Linux 交叉編譯 macOS arm64 `wpa_supplicant`，隨 addon 離線安裝。
- `tools/stage1-kc/native-audio/hal/build-hal-linux.sh`：在 Linux 建置 arm64 `X1EAudio.driver`。
- `tools/stage5-camera/build-macos.sh` 與 `cmio/build.sh`：在 Linux 交叉編譯相機工具、檢視器與 CMIO。
- 目標 macOS 內建 `codesign` 只用於本機 ad-hoc 簽署與延伸功能啟用，不需要第二台 Mac。

目前主要簽署風險是音訊 HAL 僅有 arm64 slice。若 ASUS `coreaudiod` 强制要求 arm64e，應在 Linux 以 cctools + 系統連結樁補 slice，而不是增加 Mac。

## KC 佈局防回歸

新增相機 kext 或改動 `X1EAudioEngine.h` 造成程式大小改變後，後續 kext 位址偏移可能使 GPU Native 無法啟動。目前以 `X1EGopDisplay.cpp` 215 條 NOP 維持：

- `GopDisplay.__TEXT = 0xf530`
- `GopDisplay.__TEXT_EXEC = 0x83eb0`
- `GopDisplay.__text = 0x83ea8`

每次修改或新增 kext 後：

1. 保留最後一份可進 GPU Native 桌面的 KC/ADT/trustcache。
2. 比對 `kc-x1e.natives.json`/符號表，所有既有 kext header 位址必須相同。
3. 新 kext 只能位於全部舊 kext 之後。
4. 核對三個區段大小。
5. 通過後才替換 ESP；備份放 Linux 檔案系統。

2026-12-18 穩定 GPU Native 備份雜湊：

- KC：`57f02958ac2610133c45ae9e24e57524401fd73d801c1ec5982f066b8a7c5f7a`
- ADT：`6f6a7adb698212f0cb86e5d1effc63b68ba00759a473c83c207fafbb1d8cca50`
- trustcache：`e12db1f110a2187510057b003dd229df1c94620c6d1528b22c73e80ce31fb74d`

加入 ASUS 音訊/相機後的建置仍保持全部舊 kext 位址，只在末尾新增 `com.x1e.driver.Camera`。

## 安全邊界與備份

| 範圍 | 規則 |
| --- | --- |
| p1–p18 | Windows、Ubuntu 與原 ESP：不移動、不改寫 |
| p19 | 僅 macOS APFS；核對白名單區間 |
| p20 | 僅 iSC/日誌環；尾部 512 KiB 為核心日誌環 |
| ESP | 只新增/更新 `EFI/UniXNU/`；保留 `EFI/ubuntu`、`EFI/Microsoft` |
| UEFI | 保留既有項目；測試用一次性 `BootNext` |
| 韌體 | 永不寫入 |
| `config/machine.env` | 不入庫、不外傳 |

備份放在 Linux，不要塞滿 ESP。離線修改後先備份 Data 關鍵區塊，再修復 `cloneinfo_xid`。

## ASUS 本機 Ubuntu 工作流程

### 分工

| 階段 | 執行位置 |
| --- | --- |
| 開發與原生建置 | ASUS Ubuntu：aarch64 原生工具鏈、KC/ADT/bootloader、使用者空間元件與 QEMU 離線檢查 |
| 磁碟與部署 | ASUS Ubuntu：ESP/p19/p20 寫入、備份、回退與一次性 `BootNext` |
| 真機驗證 | ASUS macOS：桌面功能、顯示/輸入/Wi-Fi/音訊/相機以及系統日誌與崩潰報告 |
| 日誌分析 | ASUS Ubuntu：p20 日誌環與離線 APFS 檔案的檢查與修復 |

所有工作都在同一台 ASUS 的 Ubuntu 與 macOS 之間切換完成，不需要第二台 Linux 或 Mac 主機。

### 建議閉環

1. 直接在 ASUS Ubuntu 的本機 fork 工作區修改和檢查原始碼。
2. 在 ASUS Ubuntu 執行 aarch64 原生建置、相關宿主測試與 QEMU 離線載入鏈驗證。
3. 寫入前把 ESP、KC/ADT/trustcache 與關鍵區塊備份到 Ubuntu 檔案系統；只更新 `EFI/UniXNU/` 並設定一次性 `BootNext`。
4. 重開 ASUS 進入 macOS，完成桌面與硬體驗證。
5. 重開回 ASUS Ubuntu，從 p20 取得上一輪核心日誌環，再從 APFS 取得 DiagnosticReports 與系統偏好，繼續分析。
6. 每次實驗至少記錄：提交、開機項、KC/ADT/trustcache SHA-256、p20 日誌摘要、重現步驟與回退版本。

### 可重現性

儲存庫中的程式、文件、提交史與脫敏日誌摘要構成可重現的權威狀態。每台機器都在自己的 Ubuntu 中產生 `config/machine.env`；不要提交或傳播密碼、私鑰、IP、`machine.env`、韌體或 IPSW。

## 後續優先順序

1. 執行 `x1e-audio-bringup.sh` 並檢查 `debug.x1e_audio_status`，修通 WSA884x/SoundWire 與 macOS 音訊 HAL；必要時在 Linux 補 arm64e slice。
2. 重開驗證專用 `a550` ProductID、預設 1920×1080 以及 2560×1440/2880×1620 等 16:9 檔位，並複測穩定合成。
3. 接入 PMK8350 RTC 與 UEFI `RTCInfo` offset，替換固定開機時間。
4. 修正 Fn/多媒體鍵、亮度、音量與鍵盤背光控制。
5. 修復 `communicationtrustd` XPC 阻塞、恢復「隱私與安全性」面板，並繼續處理 WorkBuddy、天氣等 App 啟動崩潰。
6. 繼續完成相機、BLE、睡眠/喚醒、USB-C×2、USB-A×2、TF 與風扇/EC 回歸。
7. 建立 ASUS 自己的效能基準，在此之前不要以 Yoga 成績代替 ASUS 結果。
