# 運作原理

[简体中文](../zh-CN/architecture.md) · **繁體中文** · [English](../en/architecture.md)

本分支的主要目標是 **ASUS Vivobook S 15 S5507QAD**：X1E-78-100、32 GB、Adreno X1-85、2880×1620 OLED、無觸控螢幕、主動散熱。Lenovo Yoga Slim 7x 是上游基準，僅用於共用程式與回歸比較。

## 開機鏈

```text
按下電源
  └─ 原廠 UEFI（Gunyah 位於 EL2）
       └─ 內建 NVMe ESP：EFI/UniXNU/UniXNU.efi
            └─ DarwinBoot.efi
                 ├─ 載入 kc-x1e.macho
                 ├─ 載入 ASUS ADT
                 ├─ 載入 trustcache / GPU addon
                 └─ ExitBootServices
                      └─ XNU（EL1，12 核三叢集 SMP）
                           └─ ASUS 原生 kext + Apple kext
                                └─ launchd → WindowServer → 桌面
```

UniXNU 選單使用以下順序：

1. `Windows Boot Manager`：預設項目，繼續鏈式啟動原 ESP 上的 Windows 引導器。
2. `Ubuntu Linux`：繼續鏈式啟動原 ESP 上的 Ubuntu 引導器。
3. `macOS 27.3.1 26C91 (p16 primary, native GPU, USB4/TB4)`：目前 ASUS 主要工作區。
4. `macOS 27.3.1 26C91 (p17 verification, native GPU, USB4/TB4)`：保留的升級驗證區，使用獨立 `.adt.2`。
5. 退出至韌體開機管理員。
6. 重新啟動。

## 機型適配層

`config/machine.env` 的 `X1E_MACHINE=asus-vivobook-s15` 會在編譯時控制：

- `tools/stage1-kernel/build_x1e_adt.py`：產生 ASUS 鍵盤、觸控板與根 `compatible`，不產生觸控螢幕與 Yoga 瀏海屬性。
- `tools/stage1-kc/X1EMachineDefs.h`：選擇 ASUS 面板、韌體目錄與硬體能力巨集。
- `tools/stage1-kc/build-kc-x1e.sh`：編譯 ASUS 接線、韌體路徑與機型巨集。

主要硬體差異：

| 子系統 | ASUS S5507QAD | 上游 Yoga 參考 |
| --- | --- | --- |
| 面板 | 2880×1620，340×190 mm，無瀏海/觸控 | 2944×1840，90 Hz，有觸控 |
| 鍵盤 | GENI `0x00B94000`，I²C `0x3A`，0B05:4543，report `0x36/0x37` | GENI `0x00B80000`，I²C `0x3A`，048D:8987，`0x32/0x33` |
| 觸控板 | GENI `0x00B80000`，I²C `0x15`，093A:3016 | GENI `0x00B80000`，I²C `0x2C` |
| USB | MP `0x0A400000`（右側 A×2）、C `0x0A600000/0x0A800000`、TF `0x0A200000` | Yoga 三控制器表 |
| 音訊 | 單 WSA 匯流排 `0x06B10000`，2× WSA884x，共用重設 GPIO12，2 聲道 | 雙 WSA 匯流排，4 揚聲器 |
| 相機 | OV02C10 → CSIPHY4 → 完整 CSID0 → IFE0；無快門/LED | CSID-lite0 → IFE-lite0；有快門控制腳位 |

## 原生驅動

驅動仍採淨室實作：Linux/Windows 驅動與 ACPI/裝置樹只作規格參考，不把 GPL 驅動程式碼複製進 Darwin。

| 目錄 | 驅動程式 | ASUS 狀態 |
| --- | --- | --- |
| `native-nvme/` | X1ENVMeBlock | 實測：p16/p17 APFS、p18 iSC、寫入白名單與日誌環 |
| `native-display/` | X1EGopDisplay | 實測：無瀏海並進入桌面；預設 1440×810 精確 2× HiDPI 已通過；提供 1440×810、1600×900 與原生 2880×1620 三檔 |
| `native-gpu/` | X1EAdreno* + NativeAdrenoMetalV2 | 實測：GPU Native 桌面與圖形加速；Linux 重建的 Photos Color XR bundle 支援照片與 WindowServer |
| `native-input/` | X1EI2CHID | 實測：ASUS 基本鍵盤/指標可用；觸控板手勢、Fn 亮度/音量鍵與鍵盤背光已人工驗證正常（2026-12-21） |
| `native-usb/` | X1EUsbXhci | ASUS 拓撲已實作，完整周邊回歸待驗 |
| `native-wifi/` | X1EWifi | 實測：可掃描與關聯 5 GHz；首次開機偶有 `en0`/radio 競態 |
| `native-bt/` | X1EBluetooth | 保留啟動參數，實際使用待驗 |
| `native-audio/` | X1EAudio + CoreAudio HAL | 實測：ASUS 單匯流排/雙聲道、universal HAL、CoreAudio 輸入輸出與揚聲器播放正常 |
| `native-camera/` | X1ECamera + CMIO | 實測：ASUS 完整 CSID0/IFE0 取流正常；HFLIP/VFLIP 在感測器內校正 180° |
| `native-video/` | X1EVpu33 | 韌體路徑按 ASUS 編譯；不改變目前主開機鏈 |
| `native-cdsp/` | X1ECdspNpu | 保留為上游實驗路徑 |
| `native-aes/` | X1ESoftwareAES、X1EEAN | 平台替代元件 |

## 無 Apple Silicon Mac 的建置與驗證架構

```text
自備 IPSW
  ├─ DVM inputs ──► os.raw / SystemOS / AppOS / kernelcache / trustcache 輸入
  ├─ DVM APFS 工具 + linux-apfs-rw
  │    ├─ 建構主 APFS 容器（System/Data/Preboot/VM/Update）
  │    ├─ 建構 iSC（xART/iSCPreboot/Hardware）
  │    └─ 合併 SystemOS cryptex、修復 cloneinfo_xid
  └─ Linux 編譯鏈
       ├─ XNU + 原生 kext → KC/ADT/gpuaddon
       ├─ UniXNU + DarwinBoot → AArch64 PE/EFI
       ├─ cctools + 連結樁 → arm64e Metal 外掛
       └─ clang/lld → arm64 HAL、supplicant、相機工具

離線目標修改：QEMU + linux-apfs-rw → p19/p20（不掛載宿主）
載入鏈驗證：QEMU + AAVMF 讀真實 ESP → UniXNU → DarwinBoot → hand-off
硬體驗證：ASUS 重開進入新 KC；日誌寫在 p20 尾部 512 KiB 環
```

不再需要 Mac 主機。目標 macOS 內建 `codesign` 只用於開機後啟用本機系統延伸，和「需要另一台 Mac 建置」無關。

## 安全設計

- `X1ENVMeBlock` 只接受 `X1E_NVME_SAFE_FIRST..X1E_NVME_SAFE_LAST` 內 APFS/iSC 分割區的寫入；找不到合格分割區時整顆磁碟唯讀。
- 測試開機只用一次性 `BootNext`，保留 Ubuntu/Windows 項目與檔案。
- 離線寫入工具（`qemu-apfs-install-files.py`、`qemu-apfs-gpu-install.sh`、seed 腳本）拒絕已掛載分割區並驗證結果；離線修改 Data 卷後執行 `tools/apfs-repair-cloneinfo.py --repair`。
- `config/machine.env` 已被 `.gitignore` 排除；每台機器必須獨立產生身分與磁碟區間。
- native kext 使用確定性配置槽位；發佈前的結構約束由 `verify_fileset_layout.py` 自動校驗，不把歷史絕對位址當作 ABI。
