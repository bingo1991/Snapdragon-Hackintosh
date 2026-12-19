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
| 2880×1620 OLED 與顯示模式 | ASUS 實測 | 物理面板 2880×1620@120；預設 1600×900 HiDPI（3200×1800 backing、60 fps 節拍），另保留 1440×810 原生 120 Hz 與 1366×768/1280×720/1152×648/1024×576；1920×1080、2K、4K 邏輯解析度已移除 |
| 可見裝置名稱與 CPU 品牌 | ASUS 實測 | 「關於本機」大標題與系統資訊「晶片」已顯示 ASUS Vivobook S 15 / Qualcomm Snapdragon X Elite X1E-78-100；相容性機型為無瀏海的 MacBookPro17,1 |
| 內建 NVMe p19/p20 | ASUS 實測 | p19 APFS 根卷、p20 iSC；p1–p18 未移動 |
| 鍵盤與指標 | ASUS 實測 | 修正 GENI I²C 串流後，基本鍵盤與指標可用；Fn/多媒體鍵、亮度與音量鍵、鍵盤背光仍待修 |
| TimeSync / clocksyncd | ASUS 實測 | WindowServer/TimeSync 正常初始化；連網後日期、時區與狀態列時間正確。硬體 RTC 冷開機持久時間仍未接入 |
| Wi-Fi | ASUS 實測 | 可掃描並關聯 5 GHz 網路；首次開機偶有 `en0`/radio 競態，重新啟動後恢復 |
| 音訊 | ASUS 實測 | 單 WSA 匯流排、2× WSA884x、GPIO12 重設與 2 聲道已生效；CoreAudio 預設輸入/輸出可見（2 聲道、48 kHz），揚聲器實機有聲，DMIC 自測通過 |
| 相機 | ASUS 實測 | OV02C10 → CSIPHY4 → CSID0 → IFE0 實機取流正常；感測器 HFLIP/VFLIP 將畫面校正 180°，本機預覽正向 |
| Photos / 桌布設定 | ASUS 實測 | 上游 Photos Color XR 相容層已在 Linux 按 ASUS 路徑重建；macOS 27.2 `26B8125` 下照片瀏覽與更換桌布已通過 |
| USB-C×2 / USB-A×2 / TF | 已建置 | ASUS DWC3 拓撲已實作；完整周邊回歸未完成 |
| ASUS 風扇/EC | 未移植 | 已停用 Yoga EC，未讀取 ASUS 風扇 |
| 隱私管理、定位、螢幕錄製權限 | ASUS 實測 | 移除對 `/usr/libexec/dasd` 的錯誤禁用後，隱私與安全性頁面可直接開啟，定位/螢幕錄製等權限可管理 |
| Apple 帳號本機啟用服務與登入 | ASUS 實測 | 原版 `mobileactivationd` 讀取 SEP BootPolicy/OIC 後會 trap；現由帶 CMS 的獨立 ad-hoc 簽章 `arm64e` 本機橋接接手。launchd 作業持續執行且不再崩潰，橋接日誌記錄 `listener ready` 與 `getUCRTDEPEnrollmentState -> local Unenrolled`，系統設定中的 Apple 帳號登入已於 2026-12-19 實機成功。本機橋接只負責狀態查詢，帳號認證仍走 Apple 正常伺服器路徑 |
| WorkBuddy、天氣等 App | 部分處理 | Photos 與桌布已通過；其餘第三方/系統 App 待逐項回歸 |
| 藍牙、睡眠/喚醒、外接顯示 | 待驗 | 不在目前確認主路徑內 |

> [!NOTE]
> `radio request failed: -19` 是系統第一次要求開啟無線電時 `en0` 尚未註冊的競態；驅動之後仍會到 `radio on applied` 與 stage 4，不是 Wi-Fi 硬體失敗。

2026-12-19 的關鍵開機修正：`timesync_local=0` 已讓 `IOTimeSyncClockManager` 完成註冊，但 `MacBookPro17,1` 的 `target-type=J293` 被 Apple `IOgPTPPlugin` 對應到不存在的 `PMU tdev7` HID 溫度感測器，導致 `IOTimeSyncgPTPManager::start` 中止。建置時清除此機型的 `TemperatureSensor` 對應後，gPTP/clocksyncd 可正常註冊並進入桌面；連網後 macOS 會校正日期、時區與狀態列時間。目前 `ArmDTPlatform` 仍採固定啟動基準，PMK8350 RTC/UEFI `RTCInfo` 的冷開機持久讀取尚未接入。

Apple 帳號本機阻塞定位：第一次進桌面的崩潰報告確認早期橋接是普通 `arm64` 執行檔；macOS 27 的 Foundation 只位於 `arm64e` dyld shared cache，行程因此在 dyld 階段以 `Library not loaded: Foundation` 終止。Linux 建置鏈改以 cctools ld 與 TAPI 連結樁產生真正的 `arm64e` 後，第二次實機仍被 dyld 拒絕；進一步確認簽章器讀錯 `LC_SEGMENT_64` 欄位，把 `__LINKEDIT vmsize` 寫成 `0x100000001`（約 4 GiB），令 shared cache 無法映射。修正 `vmsize/fileoff/filesize` 偏移並加入合法性檢查後，橋接檔案的 `__LINKEDIT vmsize` 為正常 `0x4000`。另從 p19 原版 daemon 的 arm64e 切片核對 XPC 方法與回傳鍵，修正 `ActivationState`。最終實機的 `mobileactivationd` launchd 作業一次啟動並保持 `state=running / never exited`，橋接日誌出現 `listener ready` 與 `getUCRTDEPEnrollmentState -> local Unenrolled`，系統設定 Apple 帳號登入成功。

間歇開機卡死定位：失敗日誌曾停在 `[x1e-gpu] cmd-db ... VALID`，未出現 `NativeAdrenoGpuPublished`，而 `IOResources` 一直維持未 Matched 且 ConfigRunning/Busy 未清除；因此 `X1ENVMeBlock` 的 `waitForMatchingService(resourceMatching("IOBSD"))` 收不到通知，APFS 根卷沒有開始掛載。根因是 `X1EAdrenoProbe::start()` 在 `IOResources` 匹配上下文中同步執行整段 GPU 上電與 GMU bring-up。最終修正把 GPU probe/bring-up 移到獨立核心執行緒並立即返回，NVMe 則保留完整 IOResources/IOBSD 匹配屏障以避免搶跑發布；另以 `patches/xnu-x1e/0048-x1e-iokit-ioresources-start-trace.patch` 記錄各子驅動的 `start begin/end`。修正後已在 ASUS 上連續完成進桌面與 Apple 帳號登入回歸。

## 2. 與上游 Yoga 的硬體差異

| 子系統 | ASUS S5507QAD | 上游 Yoga Slim 7x |
| --- | --- | --- |
| 面板 | 2880×1620，340×190 mm，無瀏海/觸控；1600×900 預設 HiDPI 與 1440×810 原生模式已實測 | 2944×1840，90 Hz，有觸控與瀏海 |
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
- `tools/stage4-native-metal/build-bundle-linux.py`：從已驗證的 v59 前端快照重建 `NativeAdrenoMetalV2`；加上 `--photos-xr` 時會把上游 Photos Color XR 修補依 ASUS `&BGA/&RhA` 路徑調整後重新編譯，並對 `26B8125`/`26C60` 啟用系統照片與 WindowServer 的 XR 表面路徑。
- `tools/stage4-native-metal/link-bundle-linux.py`：以 cctools、Mesa 靜態庫與精確符號樁連結 `NativeAdrenoMetalV2.bundle`，再更新 ad-hoc CodeDirectory。
- `tools/add-gpu-bundle-trustcache.py`：把所有 Mach-O slice CDHash 加入 KC trustcache 本機模組。

### 音訊、Wi-Fi 與相機

- **上游同步基準**：參考 `sqlsec/Snapdragon-Hackintosh` 的 `5057ceb`。本 fork 直接沿用其 HID 鎖序修復、Metal 前端提交/回呼修復、Adreno CP 修復與電池/SMC 腳本；音訊、顯示與相機保留上游實作，並把 ASUS 硬體差異隔離在機型巨集中，不另外維護一套分叉協定堆疊。
- **已按 ASUS 適配並納入 KC 的模組**：`X1ECamera` 使用 OV02C10、CSIPHY4、完整 CSID0→IFE0 路徑與單一 2.8 V 供電軌，並移除 Yoga 的機械快門/LED 假設；ASUS 模組相對 Yoga 旋轉 180°，驅動在感測器內同時啟用 HFLIP/VFLIP（`XWin=2/YWin=2/0x3820=0xB0`），因此預覽、CMIO 與 AVFoundation 共用正確方向且 Bayer 相位不變。宿主測試在 Yoga 與 ASUS 設定下均為 `30/30 passed`。相機是最後一個 native fileset；位址由確定性槽位配置，不再要求與歷史建置逐位址一致。預設 GPU 開機項啟用 `x1e-camera=3`，CPU 回退項不啟用相機，保留安全復原入口。
- **已移植的 Photos/桌布相容層**：上游 Photos Color XR 修補已依目前 ASUS 前端調整並在 Linux 重建為獨立 GPU bundle；目前 `26B8125` 與上游 `26C60` 會啟用受限 XR 路徑，其他系統版本自動維持原路徑。
- **暫緩引入的上游項目**：Hexagon NPU/CDSP 僅在上游 `26C60`/27.3 建置中啟用，目前 `26B8125` 不適用；26C60 實驗核心設定與只適用於 Yoga 面板的 Dynamic Island/90 Hz 程式碼也暫緩。上游 `0047-dev-no-assertions` 在 ASUS 上兩次停在 launchd 階段，補丁保留在倉庫中但預設不啟用，需單獨回歸後再決定。
- `tools/stage5-wifi/build-supplicant-macos.sh`：Linux 交叉編譯 macOS arm64 `wpa_supplicant`，隨 addon 離線安裝。
- `tools/stage1-kc/native-audio/hal/build-hal-linux.sh`：在 Linux 建置 universal `arm64 + arm64e` 的 `X1EAudio.driver`，並產生含 `Info.plist`/`CodeResources` 專用槽的 ad-hoc CodeDirectory。
- `tools/stage5-camera/build-macos.sh` 與 `cmio/build.sh`：在 Linux 交叉編譯相機工具、檢視器與 CMIO。
- 目標 macOS 內建 `codesign` 只用於本機 ad-hoc 簽署與延伸功能啟用，不需要第二台 Mac。

音訊 HAL 的 Linux 交叉建置已補上 `arm64e` slice，並修正尾頁雜湊規則：XNU 與 Apple `codesign` 對最後一個不足一頁的頁面只校驗 `codeLimit` 內的實際位元組，不會先補零。真機已確認揚聲器、相機本機取流與 180° 方向校正；Photos 與桌布相容層也已在 `26B8125` 上通過驗證。

## KC 佈局與結構校驗

macOS 不要求 `com.x1e.driver.*` 固定在某一組歷史位址。firmware、XNU fileset
載入器與 `OSKext` 都讀取每個 `LC_FILESET_ENTRY`、子 Mach-O 與 `kmod_info`
的實際位址；舊位址只能視為可開機快照指紋，不能當作原始碼 ABI。

無 Mac 建置鏈在 `tools/stage1-kc/kc_build_x1e.py` 使用確定性槽位：程式碼
`__TEXT_EXEC` 採 256 KiB 配置桶，標頭 `__TEXT` 採 16 KiB 配置桶，資料段按實際
大小配置。桶內的普通編譯變化不會推動後續 native kext；跨桶時由打包器自動重排。
不要再以 NOP、填充陣列或日誌字串長度湊歷史位址。

每次建置會自動執行 `tools/stage1-kc/verify_fileset_layout.py`，檢查 fileset
段包含/重疊、檔案映射、`kmod_info`、預連結位址、native start/stop 指標與所有
chained fixup 目標。只有通過檢查的 KC 才可寫入 ESP；Linux 上保留上一份可開機
備份僅用於回滾，不以位址逐位相同作為條件。

2026-12-19 的實際回歸兩度改變 `X1EGopDisplay` 程式體積：診斷探針使 `__TEXT`
由 `0xf3c0` 增至 `0xf3e0`，恢復完整 R1 診斷後再增至 `0xf5a0`、`__TEXT_EXEC`
增至 `0x848f0`；兩次對照中其餘 11 個 native kext 的入口位址均不變，且沒有新增
NOP、填充陣列或日誌長度調整。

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

1. 修正 Fn/多媒體鍵、螢幕亮度、音量與鍵盤背光控制。
2. 完成 BLE、睡眠/喚醒、USB-C×2、USB-A×2、TF、風扇/EC 回歸，並建立 ASUS 自己的效能與流暢度基準。
3. 接入 PMK8350 RTC/UEFI `RTCInfo`，補齊無網路冷開機時的持久硬體時間。
4. 繼續排查 WorkBuddy、天氣等剩餘 App 的啟動異常，並補做 Photo Booth/FaceTime 的 CMIO 回歸。
5. **USB-C DP 4K 輸出（待辦，尚未實作）**，依序推進：
   - **第一階段：4K60 鏡像輸出。** 目標改為真正的 `3840×2160@60`，而不是目前自動降檔的 `1920×1080`。EDID 已讀到該模式，HBR2 4-lane 鏈路也能承載；需要解除 `desktopMirrorFits()` 與 `dp0MirrorCtl()` 的 `2560×1840` 軟體上限，啟用 wide bus、dual fetch、LM2+LM3 split/merge，並允許內部 `2880×1620` 幀緩衝縮放到 `3840×2160`。同時修正目前鏡像源高度 `2880×1615` 與活動高度 `2880×1620` 不一致的問題。此階段只保證顯示器收到完整畫面的 4K60 訊號，畫面仍由內部 2880×1620 放大，不應當成真正的 4K 渲染細節。
   - **第二階段：真正的 4K 渲染。** 讓 WindowServer/IOMFB 產生 `3840×2160` 渲染表面，外接 DP 1:1 輸出，內部 2880×1620 螢幕由 DPU 下採樣顯示。需要單獨驗證 4K 表面的 GPU/DPU 頻寬、QSEED3 縮放、MDP/INTF 時序、更新節奏與欠載計數。
   - **獨立延伸螢幕不是鏡像的等價替代。** 目前通用外接螢幕走鏡像通路，只有特定 CYS 可攜螢幕才啟用第二 IOMFB head。若要把 4K 顯示器作為獨立延伸桌面，需要把通用第二 head 從固定 `2560×1600` 擴展為 4K，並完成獨立 framebuffer、HPD、游標、顯示排列與重開恢復回歸。
   - **暫不以 4K120 為目標。** 目前 HBR2 4-lane、無 DSC 的方案以穩定 4K60 為邊界；4K120 需要重新評估 DSC 或更高鏈路能力。
   - 驗收至少包含：完整桌面不裁切、穩定 60 Hz、無 DPU underrun/SMMU fault、HPD 不反覆重連、預設 1440×810 與 1600×900 內部模式不退化，以及 USB-C 重新插拔與冷開機後能恢復。
