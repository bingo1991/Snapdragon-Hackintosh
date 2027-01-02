<p align="center">
  <img src="docs/assets/elite-circuit.webp" alt="Snapdragon X Elite" width="100%">
</p>

<h1 align="center">Snapdragon Hackintosh — ASUS Vivobook S 15</h1>

<p align="center">
  <b>在 ASUS Vivobook S 15 上直接開機進入 macOS 27.3.1 (26C91)，全程只用 Linux，不需要 Apple Silicon Mac</b><br>
  S5507QAD · X1E-78-100 · 32 GB · Adreno X1-85 · 2880×1620 OLED · 無觸控螢幕 · 主動散熱
</p>

<p align="center">
  <a href="README.md">简体中文</a> · <b>繁體中文</b> · <a href="README.en.md">English</a>
</p>

<p align="center">
  <a href="docs/zh-TW/install.md">安裝教學</a> ·
  <a href="docs/zh-TW/asus-vivobook-s15.md">ASUS 移植與 Linux-only 工作流程</a> ·
  <a href="docs/zh-TW/architecture.md">運作原理</a> ·
  <a href="docs/zh-TW/benchmarks.md">上游 Yoga 參考資料</a> ·
  <a href="docs/zh-TW/bringup-pitfalls.md">上游開機踩坑記錄</a>
</p>

---

> [!WARNING]
> 這是實驗性軟體，依現狀提供。修改分割表、ESP 或離線 APFS 映像都可能導致無法開機或資料遺失，請只在已備份的備用機上嘗試。本儲存庫不包含或散布任何 Apple 系統檔案、IPSW、KDK、Apple/Qualcomm/ASUS 韌體或本機身分資料。

## 這個分支是什麼

本分支移植自 [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh)。上游以 Lenovo Yoga Slim 7x（83ED）為已驗證基準；此分支把主要目標改為 **ASUS Vivobook S 15 S5507QAD**，並保留 Yoga 作回歸對照。

開機鏈：

```text
原廠 UEFI → 內建 NVMe ESP 上的 UniXNU → DarwinBoot → XNU（EL1）+ ASUS 原生驅動 → launchd → WindowServer → 桌面
```

主要工作區位於內建 NVMe 的 p16（186.3 GiB APFS 26C91），p17（48.4 GiB）保留作版本升級驗證區，p18 為 iSC，p19 為 Ubuntu；p16/p17 使用互不衝突的 APFS UUID。既有 Ubuntu、Windows 與開機檔案不遷移也不改寫，指令碼也不會自動修改 `BootOrder`。

## 核心特性：不需要 Apple Silicon Mac

上游教學原本需要 Mac 製作系統碟，並編譯數個使用者空間元件。本分支已改為 Linux-only 工作流：

1. 在 Linux 上直接解開自備 IPSW，拼出 APFS System/Data/Preboot、iSC 與 cryptex 佈局。
2. 在 ASUS 的 aarch64 Ubuntu 上用 DroidVM 的 Darwin 工具鏈原生建置 XNU、Kernel Collection、UniXNU 與 DarwinBoot。
3. 在 Linux 建置 arm64/arm64e Metal 外掛、音訊 HAL、Wi-Fi supplicant 與相機使用者空間，以連結樁及 ad-hoc CodeDirectory 處理簽署需求。
4. 以 QEMU + `linux-apfs-rw` 離線檢查、寫入與修復未掛載的 APFS 卷宗；裝置內建的 `codesign` 只在開機後啟用本機延伸功能。
5. 先在 QEMU 驗證真實 ESP 的 UniXNU → DarwinBoot → KC/ADT/trustcache 載入鏈，再回 ASUS 實機驗證硬體。

完整的 Linux-only 步驟、限制與 ASUS 本機工作流程見 [ASUS 移植與 Linux-only 工作流程](docs/zh-TW/asus-vivobook-s15.md)。所有建置、部署、日誌擷取和 QEMU 驗證都在 ASUS 自身的 Ubuntu 中完成。

## 雙分割槽工作模型

- **p16（186.3 GiB）= 唯一主要工作區**：日常建置、使用者空間更新、離線寫入與硬體回歸都在 p16，後續 27.3.x 可原位升級。
- **p17（48.4 GiB）= 升級驗證分割槽**：保留已驗證的 26C91 基線；自動部署視為唯讀，只有明確升級驗證並在 Linux 完成整容器備份後才替換。
- **UUID 與開機隔離**：p16/p17 使用不同的 APFS container、System、Data 與 volume-group UUID；共用同一套 KC/trustcache/GPU addon，主要區使用 `.adt`，p17 驗證項使用 `.adt.2`（`adt=2`）。
- **工作流程**：先在 p16 修改與驗證；p17 確認基線仍可開機，或在 p16 回歸失敗時作為對照。一般 KC 建置預設使用 p16 環境，p17 環境只用於驗證項或正式升級。
- **自動約束檢查**：`tools/check-asus-dual-target.py` 校驗選單順序、`.adt`/`.adt.2` 綁定、UUID 家族不重疊以及 ADT 與受保護環境一致，輸出不洩露 UUID。

## ASUS 目前狀態

<p align="center">
  <img src=".images/info.png" alt="ASUS Vivobook S 15 實機執行 macOS 27.3.1 的關於本機與系統資訊截圖" width="100%">
</p>

<p align="center">
  <sub>ASUS Vivobook S 15 實機執行 macOS 27.3.1 26C91：產品名稱與 Qualcomm CPU 已顯示；相容性「名稱」欄位暫時保留 MacBook Pro。</sub>
</p>

標記：**實測** = ASUS 實機確認；**建置/模擬** = 已編譯與宿主測試但尚未在 ASUS 確認；**待驗** = 尚未完成；**未移植** = 後續工作。

| 功能 | 狀態 | 說明 |
| --- | :---: | --- |
| Oryon CPU、3 叢集 12 核 | 實測 | 已進入 macOS 使用者空間與 WindowServer |
| Adreno X1-85 GPU Native | 實測 | 選單第 3 項（p16 主要工作區）已可穩定進桌面，Native Metal 圖形加速可用 |
| 32 GB 記憶體 | 實測 | 系統資訊顯示 32 GB |
| 2880×1620 OLED 與顯示模式 | 實測 | 物理面板 2880×1620@120；預設 1440×810 精確 2× HiDPI（2880×1620 backing），並保留 1600×900（3200×1800 backing）與原生 2880×1620 1×；不提供 1920×1080、2048×1152、2304×1296 |
| 可見裝置名稱與 CPU 品牌 | 實測 | 「關於本機」大標題與系統資訊「晶片」已顯示 ASUS Vivobook S 15 / Qualcomm Snapdragon X Elite X1E-78-100；相容性機型為無瀏海的 MacBookPro17,1 |
| 鍵盤與指標基本輸入 | 實測 | 修正 GENI I²C 串流後，ASUS 0B05:4543 鍵盤與指標可用；觸控板手勢、Fn 亮度/音量鍵與鍵盤背光已人工驗證正常（2026-12-21） |
| 內建 NVMe APFS/iSC 啟動 | 實測 | p16 主要工作區（26C91）、p17 升級驗證區、p18 iSC/日誌環、p19 Ubuntu；獨立 APFS UUID |
| TimeSync / clocksyncd | 實測 | WindowServer/TimeSync 已正常初始化，連網後日期、時區與狀態列時間正確；硬體 RTC 冷開機持久寫入仍未接入 |
| Wi-Fi（WCN7850） | 實測 | 可掃描並關聯 5 GHz 網路；首次開機偶有 `en0`/radio 競態，重新啟動後可恢復 |
| 音訊（2× WSA884x） | 實測 | 單 WSA 匯流排、2 聲道與共用重設 GPIO12 已生效；CoreAudio 預設輸入/輸出可見（2 聲道、48 kHz），實機揚聲器有聲；WCD9385 MIC BIAS3 已驅動，內建 DMIC 開機自測回傳非零取樣（`pk=577`、`nz=58367`） |
| OV02C10 前鏡頭 | 實測 | 完整 CSID0 → IFE0 路徑已啟用，感測器 HFLIP/VFLIP 校正 180°；實機取流與本機預覽可用 |
| Photos / 桌布設定 | 實測 | Photos Color XR 與桌布設定已在 macOS 27.3.1 `26C91` 下可用 |
| USB-C×2、USB-A×2、TF | 部分實測 | USB-C DP 與 USB4 Port 0/1 已驗證；TF PTN3222/Genesys `1507:1889` 枚舉仍未打通，USB-A 周邊回歸待補 |
| ASUS 風扇/EC 遙測 | 實測 | `X1EI2CHID` 經 0x00B94000 GENI I²C 查詢 EC 0x76 的 fan1/fan2；26C91 實測兩組轉速有效 |
| 隱私管理、定位、螢幕錄製權限 | 實測 | 移除對 `/usr/libexec/dasd` 的錯誤禁用後，隱私與安全性頁面可直接開啟，定位/螢幕錄製等權限可管理 |
| WorkBuddy、天氣等 App | 待回歸 | Photos 與桌布鏈路已通過；其餘第三方/系統 App 需逐項複核 |
| 藍牙（WCN7850） | 實測 | 安裝 `x1e-bluetool` 取代 stock `BlueTool` 後，控制器 `State: On` 且位址有效，`bluetoothd` 開啟 `/dev/cu.BLTH`，BLE/Classic 掃描可發現鄰近裝置 |
| 睡眠/喚醒（s2idle） | 實測 | 2026-12-22 已實測闔蓋與定時器喚醒（`count=35 aborts=0`）；外接 USB/DP 喚醒待做 |
| 外接顯示（USB-C DP / HDMI） | USB-C 實測；HDMI 待測 | USB-C DP 已驗證 `3840×2160@60`；HDMI 尚未完成外接顯示實測 |
| Apple Account / App Store 登入 | 實測 | 已簽章的本機 MobileActivation 橋接 `x1e-absentd` 已進入預設建置；ASUS 上互動式 Apple Account 登入成功並在本機啟用尋找我的 Mac（2026-12-22）；橋接仍僅限本機、不是 SEP 繞過，App Store 登入也已驗證；SEP/OIC 證明仍受限，App Store 可能存在的顯示類問題待排查；iOS/iPadOS App 啟動仍受上游 FairPlay `-42004` 限制（#19） |
| USB4 / Thunderbolt、Native Metal | 實測 | ASUS 預設啟用 SoC Port 0/1（`0x3`）；26C91 實測兩條 Thunderbolt/USB4 匯流排最高 40 Gb/s，Adreno Native Metal 與 USB-C DP 已在 p16 系統工作 |

> [!NOTE]
> `radio request failed: -19` 是系統在 `en0` 尚未註冊前過早開啟 Wi‑Fi 所產生；驅動之後仍會到 stage 4，實際 Wi‑Fi 掃描與關聯已確認可用。這行代表首次開機競態，不是硬體故障。

## 快速開始

1. 準備已安裝 aarch64 Ubuntu 的 ASUS；所有建置、部署、日誌擷取和驗證都在該機的 Ubuntu 中完成，不需要第二台 Linux 或 Mac 主機。
2. 備份 GPT、ESP 與開機項目。不要寫入韌體分割區，也不要複製 Yoga 的 `config/machine.env`。
3. 把 DroidVM、macOS/iOS SDK、KDK、自備 IPSW 與 ASUS 韌體放入本機工作區；這些檔案都不入庫。
4. 產生獨立身分並選擇 ASUS：

```bash
cp config/machine.env.example config/machine.env
tools/gen-identity.py --machine asus-vivobook-s15
tools/check-asus-env.sh
```

5. 在 Linux 建置系統碟、開機程式與 KC，建置使用者空間，再離線寫入目標 APFS 分割區。完整指令見[安裝教學](docs/zh-TW/install.md)。
6. 只向內建 NVMe ESP 寫入 `EFI/UniXNU/`，建立或沿用獨立開機項目；指令碼不會自動修改 `BootOrder`。目前選單為 Windows（預設）、Ubuntu、macOS 26C91 p16 主要區、macOS 26C91 p17 驗證區、退出、重新啟動。

## 儲存庫結構

| 路徑 | 內容 |
| --- | --- |
| [docs/zh-TW/asus-vivobook-s15.md](docs/zh-TW/asus-vivobook-s15.md) | ASUS 硬體差異、目前進度、Linux-only 完整方法、驗證指令與本機 Ubuntu 工作流程 |
| [config/unixnu-asus-vivobook-s15-nvme.toml](config/unixnu-asus-vivobook-s15-nvme.toml) | 內盤 ESP 的 ASUS 選單（Windows 預設、Ubuntu、p16 主要區、p17 驗證區） |
| [config/unixnu-asus-vivobook-s15.toml](config/unixnu-asus-vivobook-s15.toml) | ASUS 獨立媒體/復原選單 |
| [config/machine.env.example](config/machine.env.example) | 本機設定範本；預設 `asus-vivobook-s15` |
| [tools/stage1-kc/](tools/stage1-kc/) | X1E 原生 kext 與 ASUS 音訊/相機/輸入/USB 適配 |
| [tools/qemu-apfs-*.sh](tools/) | Linux 上經 QEMU 離線讀寫 APFS 的工具 |
| [tools/apfs-repair-cloneinfo.py](tools/apfs-repair-cloneinfo.py) | 修復離線寫入後的 Data 卷 `cloneinfo_xid` |
| [tools/build-xnucpu-metal-linux.py](tools/build-xnucpu-metal-linux.py) | 在 Linux 建置 `XnuCpuMetal.bundle` 的 arm64/arm64e slice |
| [tools/stage4-native-metal/build-bundle-linux.py](tools/stage4-native-metal/build-bundle-linux.py) | 在 Linux 重建 Metal 前端，並可選用啟用 Photos Color XR |
| [tools/stage4-native-metal/link-bundle-linux.py](tools/stage4-native-metal/link-bundle-linux.py) | 以 cctools 在 Linux 連結並簽署原生 Adreno Metal 外掛 |
| [patches/](patches/) | XNU、驅動與 GPU 修補 |

## 貢獻與上游對照

每項敘述請標明 ASUS 實測、宿主模擬、上游參考或推斷，並附上開機項目、雜湊與回退方式。GPU/顯示變更需說明是否保留已驗證的可開機佈局。三語文件請同步更新。

Yoga Slim 7x 的歷史成績與最佳化紀錄保留在 [benchmarks](docs/zh-TW/benchmarks.md)，僅作上游參考，不是 ASUS Vivobook S 15 的實測結果。

## Lenovo 上游同步

本分支已合入上游 `c0d3d98` 的更新，包含 SnapI2CHID 鎖順序修正、Photos XR/EDR 與 Metal 提交順序修正、Hexagon NPU/CDSP 實驗程式與[三語 NPU 文件](docs/zh-TW/npu.md)，以及按需 Dynamic Island 工具；同時帶來可選的 3 埠 USB4/Thunderbolt 4 驅動（`X1E_USB4=1`，開機參數 `x1e-usb4=7`）、圓角視窗工具以及 Metal AIR 編譯池/磁碟 pack 快取/A740 blit 改動。ASUS 核心 KC 已在實機開機驗證（SHA-256 `a266af62e630f558046d726c4768f0f3dff123a12ed693c97d45c829885ae1b0`；目前含內建 DMIC 修正的 ASUS 建置為 `b38aaee9b7ecc67fd1478f1015074dc1eb3b37123cecf481461aa628e4bc171f`）。USB4 尚未在 ASUS 驗證；上游新 Metal 前端功能已從合併後的 NativeMetal/Mesa 原始碼重建進 ASUS GPU bundle（Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`），並在 `26B8125` 由 WindowServer 載入；已登入工作階段中的 Photos/UI 驗證與 ASUS 跑分仍待完成。Yoga 對動態島與 NPU 的實測結果不能直接視為 ASUS 結果，仍需在本機另行驗證。由於 ASUS 已使用 `0043`–`0046` 修補編號，上游 `dev-no-assertions` 修補依序重新編號為 `0047-x1e-dev-no-assertions.patch`。

2026-12-30 繼續同步至上游 `287888c`（自 `fb2a5dc` 起 73 個提交）到 `sync/upstream-287888c`：保留 ASUS Wi-Fi、DWC3/USB4 與 ADT 適配，並合入 Metal 使用者空間修復、執行期 CPU 拓撲/ADT 校驗、電池策略、USB4 晚枚舉/P0 方向、xHCI 接收策略與 `tools/update.py`。`build-bundle-linux.py` 現在從 NativeMetal `f884d7e` 匯出乾淨原始碼到建置目錄並整套套用 v59/compat/fix-*/weather 補丁，Mesa 只補缺失的 ir3/loop-fmad 並在變動時重編；新前端 SHA-256 為 `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db`，Photos 補丁已針對它重建並驗證 clean apply。`0026` 與 `dev-no-assertions` 仍不啟用，`series` 新增上游 `0046-x1e-reboot-watchdog-intent.patch`。以上為原始碼合併與宿主測試結果；ASUS 上重打 KC/GPU bundle 與實機開機回歸仍待完成。上游未合入的 `fix/panic-wait-and-user-pac`、`fix/gpu-firmware-required` 仍未納入。

## 原倉庫與致謝

本儲存庫 fork 自原始專案 [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh)，原倉庫 Owner 為 [@sqlsec](https://github.com/sqlsec)。感謝原作者與上游貢獻者提供 Snapdragon X Elite macOS 開機、驅動與 Linux 建置基礎。

本 fork 的原始碼樹、建置腳本、文件與預設設定均以 **ASUS Vivobook S 15 S5507QAD** 為主要目標，並保留 Linux-only 建置流程；Lenovo Yoga Slim 7x 僅作為上游參考與回歸基準。

本專案亦建立在 UniXNU、DarwinBoot、Snapintosh、macOS-DroidVM、xnulinux、NativeMetal、Mesa 與 Apple 開源 XNU 之上；完整來源見 [NOTICE](NOTICE) 與 [tools/fetch-refs.sh](tools/fetch-refs.sh)。

原創程式碼以 [MIT 授權](LICENSE) 發布；第三方檔案依其 MIT、BSD、APSL 或 GPL 條款。本儲存庫不含任何 Apple、Qualcomm 或 ASUS 二進位檔。
