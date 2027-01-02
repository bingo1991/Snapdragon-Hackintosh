# ASUS Vivobook S 15 移植與 Linux-only 工作流程

[简体中文](../zh-CN/asus-vivobook-s15.md) · **繁體中文** · [English](../en/asus-vivobook-s15.md)

狀態日期：2027-01-02。目標機：**ASUS Vivobook S 15 S5507QAD / X1E-78-100 / 32 GB / 2880×1620 OLED / 無觸控螢幕 / 主動散熱**。

本分支的核心最佳化是：**從系統碟建構到使用者空間編譯都不需要另一台 Apple Silicon Mac**。以下只有已在 ASUS 或其 Linux 宿主確認的結果才標為「實測」，並區分「已建置/宿主模擬」與「未移植」。

> **2027-01-02 目前基線**：內建 NVMe 已執行完整 macOS 27.3.1 `26C91`。目前 Linux 版面為 p12 ESP、p14/p15 Windows、**p16 主要工作區（186.3 GiB）、p17 版本升級驗證區（48.4 GiB）、p18 iSC、p19 Ubuntu**、p20/p21 恢復分割槽；p16 使用獨立 APFS container/volume UUID，與 p17 不衝突。選單為 Windows（預設）、Ubuntu、p16 主要系統、p17 驗證系統、退出、重新啟動，不再保留 CPU 繪圖項；下文的 p19/p20 歷史記錄沿用了舊 27.2 的編號，不能作為目前版面。
>
> SoC 級優先項已進入同一個組合 KC（`109 fileset / 14 native kexts`；關機修復後最新 SHA-256 `f955791a...`）：`awdl=1` 已啟用，前景 `x1e-npud` 已在 p16 實機達到 NPU online/HMX，`X1EUsb4` 預設啟用 ASUS 板級遮罩 `0x3`（SoC Port 0/1）。唯讀 EC 遙測可回報兩組風扇轉速；USB-C DP 已驗證 `3840×2160@60`，USB4 枚舉兩條 Thunderbolt/USB4 匯流排。p16 已完成主要 `x1e-verify-all`。GUI 關機現依 IOPM System Shutdown 意圖轉入 `PSCI SYSTEM_OFF`，關機備援 12 秒，待下一次實機關機確認。

## 雙分割槽工作模型（固定方案）

| 角色 | 分割槽 | 固定規則 |
| --- | --- | --- |
| 主要工作區 | p16，186.3 GiB，26C91 | 所有日常修改、使用者空間建置、離線寫入與回歸都在 p16 進行；後續 27.3.x 可原位升級 |
| 升級驗證區 | p17，48.4 GiB，26C91 | 保留已驗證基線；自動部署預設視為唯讀，只有明確升級驗證且完成整容器備份後才可替換 |
| 開機隔離 | ESP `EFI/UniXNU` | p16/p17 使用不同的 APFS container/System/Data/volume-group UUID；兩者共用同一 KC/trustcache/GPU addon，以主要 `.adt` 與驗證 `.adt.2`（`adt=2`）分別匹配 |

每次修改先在 p16 驗證；p17 用來確認基線仍可開機，或於 p16 回歸失敗時作對照。一般 KC 建置預設使用 p16 的受保護環境，p17 的受保護環境僅供驗證項或正式版本升級使用。此機制不改變 Windows/Ubuntu、GPT 或 `BootOrder`。

## 1. 目前狀態

<p align="center">
  <img src="../../.images/info.png" alt="ASUS Vivobook S 15 實機執行 macOS 27 的關於本機與系統資訊截圖" width="100%">
</p>

<p align="center">
  <sub>ASUS Vivobook S 15 實機執行 macOS 27：產品名稱與 Qualcomm CPU 已顯示；相容性「名稱」欄位暫時保留 MacBook Pro。</sub>
</p>

| 項目 | 證據 | 結論 |
| --- | :---: | --- |
| GPU Native 進桌面 | ASUS 實測 | 選單第 3 項（p16 主要工作區）可進桌面，Native Metal 圖形加速正常 |
| 32 GB 記憶體 | ASUS 實測 | 系統資訊顯示 32 GB |
| 2880×1620 OLED 與顯示模式 | ASUS 實測 | 物理面板 2880×1620@120；保留三檔：預設 1440×810 精確 2× HiDPI（2880×1620 backing）、1600×900（3200×1800 backing）與原生 2880×1620 1×（不縮放，可能需在「系統設定 > 顯示器 > 進階…」勾選「顯示所有解析度」）；不提供 1920×1080、2048×1152、2304×1296 及 1366×768/1280×720/2560×1440/2732×1536；LaunchAgent 預設值為 `--ensure 1440 810` |
| 可見裝置名稱與 CPU 品牌 | ASUS 實測 | 「關於本機」大標題與系統資訊「晶片」已顯示 ASUS Vivobook S 15 / Qualcomm Snapdragon X Elite X1E-78-100；相容性機型為無瀏海的 MacBookPro17,1 |
| 內建 NVMe p16/p17/p18 | ASUS 實測 | p16 為 186.3 GiB 26C91 主要工作區，p17 為原 48.4 GiB 升級驗證區，p18 為 iSC/日誌環；p16/p17 UUID 獨立 |
| 鍵盤與指標 | ASUS 實測 | 修正 GENI I²C 串流後，基本鍵盤與指標可用；觸控板手勢已手動驗證正常；Fn 亮度/音量鍵與鍵盤背光已手動驗證正常 |
| TimeSync / clocksyncd | ASUS 實測 | WindowServer/TimeSync 正常初始化；連網後日期、時區與狀態列時間正確。冷開機透過 PMK8350 `RTC_RW` 計數 + UEFI `RTCInfo` 偏移唯讀取得時間（缺失/非法時回退 2026-12-02 UTC 固定基準） |
| 電池健康 | ASUS 實測 | `system_profiler SPPowerDataType` 顯示 `Condition: Normal`、`Maximum Capacity: 84%`、循環 54；`powerd` 可無寫入錯誤地把 `02:battery-health` 寫入易失 CHRP NVRAM 代理。跨開機持久化仍需 `IONVRAMController` |
| Wi-Fi | ASUS 實測 | 可掃描並關聯 5 GHz 網路；首次開機偶有 `en0`/radio 競態，重新啟動後恢復。LQM 發布路徑現回報 `LinkQuality : 100` |
| 音訊 | ASUS 實測 | 單 WSA 匯流排、2× WSA884x、GPIO12 重設與 2 聲道已生效；CoreAudio 預設輸入/輸出可見（2 聲道、48 kHz），揚聲器實機有聲；WCD9385 MIC BIAS3 已驅動內建 DMIC 對，開機自測回傳非零取樣（`pk=577`，`nz=58367`） |
| 相機 | ASUS 實測 | OV02C10 → CSIPHY4 → CSID0 → IFE0 實機取流正常；感測器 HFLIP/VFLIP 將畫面校正 180°，本機預覽正向；X1E Camera CMIO 擴充功能已核准（`[activated enabled]`），`system_profiler SPCameraDataType` 列出 `X1E FaceTime HD Camera`（OV02C10），Photo Booth / AVFoundation 預覽已於 2026-12-21 手動驗證正常，直接以 `x1e-camsnap` 擷取約 4 秒 ~60 幀（~15 fps，AE 正常）；FaceTime 本身尚未單獨測試 |
| Photos / 桌布設定 | ASUS 實測 | Photos Color XR GPU bundle 已從合併後的 NativeMetal/Mesa 原始碼帶重新產生的 Photos XR 修補重建（cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`），並安裝到 p19 `/Library/GPUBundles/NativeAdrenoMetalV2.bundle`；trustcache 已更新，保留舊模組並僅加入新 CDHash；WindowServer 已在 `26B8125` 載入新 bundle 且 GPU 重設為 0，已登入工作階段中的圖庫縮圖視覺驗證仍待完成 |
| USB-C×2 / USB-A×2 / TF | 部分實測 | USB4 預設啟用 Port 0/1，實機顯示兩條 Thunderbolt/USB4 匯流排並最高標示 40 Gb/s；USB-C DP 已驗證 `3840×2160@60`。TF 只到未命名的 `UsbEnumerationState=1` 節點，尚未完成 Genesys `1507:1889` 枚舉；USB-A 周邊回歸待補 |
| ASUS 風扇/EC | 硬體讀取已通過，穩定修正已編入 | Linux 透過 `/dev/i2c-7` 讀取 I2C `0x76` EC；macOS 日誌反覆回報風扇 1≈2580–2640 RPM、風扇 2≈2280–2340 RPM。約半數輪詢出現短暫 NACK，最新 KC 已接入合併邏輯：保留最近有效值兩個失敗拍，第三拍才過期。`debug.x1e_ec_fans` 與鍵盤/觸控板仍需重開機回歸 |
| 隱私管理、定位、螢幕錄製權限 | ASUS 實測 | 移除對 `/usr/libexec/dasd` 的錯誤禁用後，隱私與安全性頁面可直接開啟，定位/螢幕錄製等權限可管理。2026-12-23 locationd 日誌顯示系統級定位服務被關閉；備份 `/tmp/locationd-backup-093123` 後，向 `/var/db/locationd/Library/Preferences/ByHost/com.apple.locationd.<locationd-UUID>.plist` 寫入 `LocationServicesEnabled=true` 並重新啟動 locationd，天氣由 `denied` 變為 `notDetermined` 並顯示定位授權提示。2026-12-23 10:29 已部署並驗證 Apple80211 事件 15 掃描快取修正：locationd 記錄 `scanCache resultCount 25` 與 `@ClxWifi Fix ... acc 40.00`（先前為 `usableAps=0`/`nofix`）；天氣應用層權限仍需登入桌面授予 |
| WorkBuddy、天氣等 App | 部分處理 | Photos 可啟動並保持執行；天氣的 VFX 深度 mip 崩潰已由 TILE6_3 深度/模板 mip GPU bundle 修正，天氣可啟動並保持執行（探針 5 級 mip 全部通過）；天氣定位方面，已開啟系統級定位服務，天氣現顯示 `notDetermined` 定位授權提示；Apple80211 事件 15 掃描快取修正已建置、部署並驗證（locationd 記錄 `scanCache resultCount 25`、`usableAps 11`、`@ClxWifi Fix ... acc 40.00`）；天氣應用層權限仍需登入桌面授予；本 ASUS 鏡像未安裝 WorkBuddy |
| Apple Account / App Store 登入 | ASUS 實測 | 2026-12-22 互動式 Apple Account 登入成功（`LinkQuality : 100`，`apsd` 收到 APNs 推送，`akd`/`accountsd` 儲存帳號），並在本機啟用了尋找我的 Mac（`findmydeviced` 儲存 FMM 帳號與 token，`CP_IsActivationLockAllowed = 1`）。`k27-deny-exec` 保留已簽章的本機橋接 `/usr/local/libexec/x1e-absentd` 提供 MobileActivation 狀態並回傳乾淨的本機 `com.apple.MobileActivation.ErrorDomain` 錯誤；這不是 SEP 繞過，App Store 登入也已驗證（可能有顯示/UI 類 bug，待排查），依賴 SEP/OIC 的 BAA/啟用鎖證明仍不完整 |
| 藍牙 | ASUS 實測 | 安裝 `x1e-bluetool` 取代 `com.apple.BlueTool` 並停用 stock `BlueTool` 後，控制器回報 `State: On` 與有效位址；`bluetoothd` 已開啟 `/dev/cu.BLTH`，BLE/Classic 掃描可發現鄰近裝置。核心韌體載入與 `/dev/cu.BLTH` 在用戶空間修正前已正常；Broadcom 多廣播 VSC `0xFD4A`/`0xFD4B`/`0xFD4D` 已轉換為標準 LE 廣播 HCI，`bluetoothd` 廣播啟動成功 |
| 睡眠/喚醒 | ASUS 實測 | 2026-12-22 已實測 s2idle：闔蓋進入 s2idle，開蓋或 30 秒計時器可喚醒回桌面；`machdep.x1e_sleep` 達到 `count=35 aborts=0 last_reason=lid(3)`（實測 `last_ms=6302`，計時喚醒 `30010 ms`）。預設參數啟用 `x1e-sleep=1` 與 `idle-psci=0`；周邊喚醒尚未涵蓋 |
| 開機速度 / 失敗復原 | ASUS 實測 | 2026-12-22：`cs-native4k-skip=1` 將 p20 中 `map_and_slide_2_np pid=1` 從 27.72 s 提前到 3.28 s，launchd boot-mode 距核心 `boottime` 約 2.4 s，SSH 約在 `boottime` 後 20 s 可達；`x1e-boot-wdog=300` 武裝軟體 watchdog 與 SBSA GWDT，`x1e-display-ready` 在 WindowServer 穩定後解除；hold 測試（`x1e-boot-wdog=60 x1e-boot-wdog-hold=1`）經 PSCI reset 自動回到 Ubuntu。預設 `macos` 參數 997/1000 位元組 |
| 外接顯示 | 待驗 | USB-C DP 輸出回歸仍待完成 |

> [!NOTE]
> `radio request failed: -19` 是系統第一次要求開啟無線電時 `en0` 尚未註冊的競態；驅動之後仍會到 `radio on applied` 與 stage 4，不是 Wi-Fi 硬體失敗。

2026-12-19 的關鍵開機修正：`timesync_local=0` 已讓 `IOTimeSyncClockManager` 完成註冊，但 `MacBookPro17,1` 的 `target-type=J293` 被 Apple `IOgPTPPlugin` 對應到不存在的 `PMU tdev7` HID 溫度感測器，導致 `IOTimeSyncgPTPManager::start` 中止。建置時清除此機型的 `TemperatureSensor` 對應後，gPTP/clocksyncd 可正常註冊並進入桌面；連網後 macOS 會校正日期、時區與狀態列時間。

2026-12-21 的 RTC、電池健康與文字主控台修正：`ArmDTPlatform::getGMTTimeOfDay()` 現在透過唯讀 PMK8350 `RTC_RW` 計數 + `x1e-rtc-offset=` 指定的 UEFI `RTCInfo` 偏移取得時間（p20 實測：APID 51，count + 1785720245 得到正確 UTC；缺失或非法時回退 2026-12-02 UTC 固定基準）。電池健康改用 `ArmDTPlatform::excludeList() = "('options')"`，讓 `IODeviceTree:/options` 唯一解析為 `IODTNVRAM` 而不再被 `IOPlatformDevice` 遮蔽；`AppleSmartBatteryPack` 在同步註冊前發佈完整 `BatteryData`（`FullyCharged`、`Temperature`/`VirtualTemperature`、`StateOfCharge`、`FullChargeCapacity`、`AppleRawCurrentCapacity`、`InstantAmperage`、`AvgTimeToEmpty`）並設定 `BankCount=0`。ASUS 實測（KC SHA-256 `9c8cab161f1f13d0a919bb7679e23f4ce284abd9c1866d9cad191df0c4fd1e26`）：`system_profiler SPPowerDataType` 顯示 `Condition: Normal`、`Maximum Capacity: 84%`（循環 54），`powerd` 可無錯誤寫入易失 CHRP NVRAM 代理中的 `battery-health`；跨開機持久化仍需要 `IONVRAMController`。另外，XNU 補丁 `0049-x1e-vc-no-paint.patch` 與 `vc-no-paint=1` 保留 p20 日誌環但跳過 framebuffer 文字繪製，避免 verbose 主控台繪製卡死；同時移除了在關中斷上下文執行的 XHCI 暫存器鉤子中的除錯 `IOLog`。

2026-12-21 的熱重啟開機修正：Ubuntu 透過一次性 `BootNext` 熱重啟進入 macOS 時，DWC_usb3 控制器 `usb-host-tf` 偶發卡在 `AppleUSBXHCI::start`。`X1EUsbXhci` 現在在移交前執行 halt + HCRST（驗證 HCRST 與 USBSTS.CNR 清零），對 `GSNPSID` 為 `0x5533` 的 DWC_usb3 核心補做 `GCTL` core soft reset，並修正輪詢中斷在 AppleUSBXHCI 反註冊/重註冊視窗提前清除 `IMAN.IP` 的競態；若 `start` 逾時，看門狗會把控制器暫存器狀態寫入 p20 日誌環。此建置（KC SHA-256 `3a4ad67f83aab487486369938eb53ee6869be8b2ab6725dd4fe28be2f22cf20b`）已在 ASUS 實測：Ubuntu 熱重啟後可進入 macOS 桌面並以 SSH 登入。

2026-12-23 上游 USB4 第二階段同步與 ASUS 適配：合併上游 `f8f8f0b`（下游 USB4 Router 發現、隧道 NVMe 區塊裝置、ThunderboltIP E2E/2032 位元組分片、EDID 驅動 DP 訓練與交接、USB 儲存占位）、`a8c95a6`（Wi-Fi 恢復保護）與 `fb2a5dc` 文件。ASUS DT 顯示兩個 USB-C 埠正好對應 X1E80100 的 USB4 Port 0/1（PS8830 `0xB8C000`/`0xB9C000`、QMP `0xFD5000`/`0xFDA000`、DP0/DP1）；Port 2（`usb@a000000`、Router `0x15500000`）在 ASUS 上停用。ASUS 的 `QcUsb4Filter8380.sys` 通過上游韌體擷取檢查（40816 位元組，SHA-256 `cd4f5929...`）。適配新增 `X1EUsb4Board.h`（`kBoardPortMask=0x3` 與板級裝置名），把遮罩檢查限制到板級埠，允許 ASUS legacy 27.2 選擇性建置，並在選單新增 `macos-usb4` 項目（`x1e-usb4=3`，955/1000 位元組；預設仍為 `macos`）。`X1E_USB4=1` 建置成功（108 個 fileset 成員 / 13 個 native kext，`verify_fileset_layout PASS`）；預設與 ASUS 巨集下的宿主測試皆通過。已部署 KC SHA-256 `d37d86bccd19e0e81b762071b1e0997daa992bd2ed91f507829df645513293f5`、ADT `f70b0113c12cc1ce7acaad94518de05af2750054ff2b2faa477a4a5a35b1749f`、addon `3a0b69d50ae15d6df7e642a446c9d801f34e6b7e89390186bc636ae271a6942b`；備份 `build/esp-backup/full-ESP-20261223-105841`、`gpt-20261223-105841.bin`、`UniXNU-20261223-105841`。預設開機驗證：`com.x1e.driver.Usb4` 已載入，`X1EUsb4RawMask=0`/`AllowedMask=0`，`debug.x1e_usb4_status boot_mask=0x0`，GPU 重置 0，顯示/SSH/Wi-Fi 正常；`macos-usb4` 與真實 USB4 NVMe/DP/Thunderbolt 硬體仍需裝置驗證。NPU 方面，上游 NPU 提交在 `c0d3d98` 已全部包含且之後無新提交；ASUS CDSP 硬體/韌體一致（`qccdsp8380.mbn`/`cdsp_dtbs.elf` 及 Windows `CDSP/` dsp 檔案），韌體路徑已適配到板級目錄，但執行環境仍限定 27.3/26C60，目前 27.2 未啟用。

2026-12-21 的上游同步：將 `sqlsec/Snapdragon-Hackintosh` 的 `c0d3d98`（新增 35 個提交）合併到本機 `dev`；據此建置的 KC SHA-256 為 `a266af62e630f558046d726c4768f0f3dff123a12ed693c97d45c829885ae1b0`，已在 ASUS 實機開機驗證。本次同步帶來可選的 3 埠 USB4/Thunderbolt 4 驅動（`X1E_USB4=1`，開機參數 `x1e-usb4=7`）、圓角工具，以及上游 Metal AIR 編譯器 pool/pack cache/A740 blit 變更；USB4 尚未在 ASUS 實機驗證。新的上游使用者空間 Metal 前端功能隨後已從合併後的 NativeMetal/Mesa 原始碼重建到 ASUS Linux GPU bundle，並在 ASUS 上由 WindowServer 載入（見下方 2026-12-23 Metal bundle 紀錄）。

2026-12-22 s2idle 睡眠/喚醒：`0050-x1e-root-powerchangedone-override.patch` 對 `IOPMrootDomain` 強制設定 `fPCDFunctionOverride=true`，因為 `OSMemberFunctionCast` 虛擬函式 override 探測在 clang arm64e/ptrauth 下會摺疊成相等；此前它導致 `powerChangeDone()` 與 `sleepKernel()` 從未被呼叫。`0051-x1e-s2idle-wake-and-parking-fixes.patch` 修正 12 CPU 越界迴圈（`cpu_datap()` 斷言）、為停靠執行緒增加遷移重試與原始 SPI IPI/SEV、在輪詢迴圈期間遮罩並清除全部 GIC SPI 且喚醒後恢復，並在進入睡眠與喚醒時刷新 p20 日誌環。預設開機參數新增 `idle-psci=0`（讓 secondary CPU 以 WFI 閒置並可被 IPI 喚醒）與 `x1e-sleep=1`（999/1000 位元組；CPU 安全回退項維持不啟用睡眠）。ASUS 2026-12-22 實測：`machdep.x1e_sleep` 達到 `count=35 aborts=0 last_reason=lid(3) last_ms=6302 total_ms=978373 last_irq=1023`；`pmset` 與核心日誌顯示多次 30 秒計時器喚醒（`30010 ms`）與開蓋喚醒（`6302 ms`），喚醒後 `en0` 維持連線。最終清理建置（KC SHA-256 `702c94489434fbfed03faa8a07bf07847fac0691cee904475d2a741a3cfa8e6f`）預設啟用 `x1e-sleep=1` 開機，並完成一次 9.403 s 的 s2idle 循環（`count=1 aborts=0 last_reason=keyboard(4)`）。目前喚醒來源為輪詢的闔蓋開關、電源鍵、內建鍵盤/觸控板以及選用的計時器（`debug.x1e_sleep_max`）；s2idle 期間 SPI 被遮罩，因此外接 USB/DP 喚醒及外接顯示回歸仍待完成。開蓋後立即要求解鎖屬於本機 Lock Screen 設定；Wi-Fi 選單/`networksetup` 可能在 `en0` 位址正常時仍回報未關聯 SSID（Apple80211 關聯狀態上報限制）。

2026-12-22 開機速度與失敗復原修正：`0053-x1e-cs-native4k-threads-and-skip.patch`、`0054-x1e-cs-native4k-skip-published-only.patch`（來自 UniXNU-piano k27 0067/0070）新增 `cs-native4k-skip=1`，並且只標記由該跳過路徑發布的簽章。p20 實測：`map_and_slide_2_np pid=1 files=83 mappings=104 enter` 從 `t=27.72 s` 提前到 `t=3.28 s`；launchd boot-mode 為 05:04:13.438，核心 `boottime` 為 21:04:11（約 2.4 s），SSH 約在 `boottime` 後 20 s 可達；p20 報告 `code-signature pre-hash skipped (cs-native4k-skip=1): 452 files, 7131 MiB not hashed (110194 4 KiB pages accepted without a hash so far)`。代價：這些檔案的 4 KiB 頁內容不再與 16 KiB 頁簽章雜湊比對；code directory、cdhash 與 trust-cache 檢查仍會執行，移除 `cs-native4k-skip=1` 或改用 `cs-native4k-threads=6` 可恢復完整驗證。為容納在 997/1000 位元組預設 `macos` 參數，移除了預設值已為 1 的 `x1e-wifi`、`x1e-wifi-irq`、`x1e-bt-irq`。`0052-x1e-boot-hardware-watchdog.patch` 讓 `x1e-boot-wdog=<secs>` 在 `EARLY_BOOT` 同時武裝原有 PSCI 計時器與 ARM SBSA GWDT（refresh `0x1C840000` / control `0x1C850000`，45 s offset），並每 5 秒由核心心跳續期；macOS 側將 `tools/stage1-kc/native-display/x1e-display-ready.sh` 與 `org.x1e.display-ready.plist` 安裝到 `/usr/local/libexec` 與 `/Library/LaunchDaemons`，daemon 最多等待 30 秒讓 `debug.x1e_boot_wdog` 就緒，要求 WindowServer/DPU flip 連續 5 次、每次間隔 5 秒穩定，再寫 `debug.x1e_boot_wdog=0` 同時解除軟體與硬體 watchdog。正常開機實測日誌：`GWDT armed (offset=45 s, ...)`，隨後 `GWDT disarmed` 與 `disarmed cleanly (was 300 s)`；失敗測試使用 `x1e-boot-wdog=60 x1e-boot-wdog-hold=1`，日誌記錄 `[x1e-boot-wdog] TIMEOUT (60 s) without disarm -> flushing klog & PSCI SYSTEM_RESET`，隨後自動回到 Ubuntu（`BootCurrent: 0002`、`BootOrder: 0002,0001`、無 `BootNext`）。最終乾淨 KC SHA-256：`7e943c7a3c46c1bd18403ea5812cbea25039d8c0c26a6b46ab619c316aee753b`。此機制涵蓋 XNU `EARLY_BOOT` 之後的卡死（包括 dyld、launchd、WindowServer）；`EARLY_BOOT` 之前或韌體/DarwinBoot 階段的卡死仍依賴韌體/硬體看門狗復位或回退開機項目。

2026-12-22 PerfPowerServices 與快速開機音訊自動拉起修正：ASUS 的 Data 卷缺少 `/Library/Preferences/com.apple.powerlogd.plist` 中的 `SMCMonitorCadence=0`，導致 `PerfPowerServices` 卡在 `PLSMCMetricsAgent getAllKeys -> SMCGetKeyFromIndex` 自旋（實測 99.6% CPU，30 秒觀測時累計 CPU 時間約 12:43）。寫入 `SMCMonitorCadence=0` 並重新啟動該 job 後，30 秒平均 CPU 降至 0.067%；`tools/macos/x1e-powerlog.sh enable` 現在會對執行中的 job 執行 kickstart，`x1e-powerlog.sh guard 8 4` 實測平均 CPU 為 0.00%。快速開機時 LaunchDaemon 可能在 `X1EGopDisplay` 註冊 `debug.x1e_adsp_pas` 之前執行，導致 `x1e-audio-auto.sh` 回報 `unknown oid`；現在最多等待 30 秒，下一次開機已自動把音訊拉到 `st=70 hal=1`（exit 0）。實測備註：尚無主控台使用者登入時，`audiomxd` 可能以高 CPU 重試 `BTAudioRoutingRequest`（`No user logged in`）；自動登入/主控台工作階段註冊後，它與 `audioaccessoryd` 同步，並在 10 秒觀測視窗內降到 0% CPU，`configd` 與 `PerfPowerServices` 同期也為 0%。

2026-12-22 Apple Account 與尋找我的 Mac：ASUS macOS 27.2 上互動式 Apple Account 登入成功（實測 `LinkQuality : 100`、`apsd` 收到 APNs 推送、`akd`/`accountsd` 儲存帳號）。`k27-deny-exec=/usr/libexec/mobileactivationd,...` 將 `mobileactivationd` 對應到已簽章的本機橋接 `/usr/local/libexec/x1e-absentd`（`launchctl print system/com.apple.mobileactivationd` 顯示 `state = running`、`runs = 1`、`last exit code = (never exited)`）；橋接對 `issueClientCertificateWithReferenceKey:options:completion:`、`issueDCRT`/`issueUCRT` 與證明請求回傳乾淨的本機 `com.apple.MobileActivation.ErrorDomain` `-1` 錯誤，避免 NSXPC 丟棄回覆。這只是本機 MobileActivation 狀態橋接，不是 SEP/啟用繞過；由於缺少 SEP/BAA，進階啟用鎖/遺失模式抹除證明仍可能不完整，尋找我的 Mac 不應作為唯一防盜手段。尋找我的 Mac 於 22:52:16 啟用：`findmydeviced` 記錄 `Enabling Find My Mac`，儲存 FMM 帳號與 token，並回報 `FMMCanBeEnabled returning TRUE` / `CP_IsActivationLockAllowed = 1`；之後沒有停用或移除帳號記錄。先前本機 `ODRecordVerifyPassword` 失敗屬於本機 Mac 帳號認證檢查，未阻止啟用尋找我的 Mac，也不是 Apple 伺服器認證造成。App Store 登入也已驗證；是否有顯示/UI 類 bug 仍待排查。`tools/macos/x1e-apple-account-check.command` 用於收集使用者側驗證所需狀態與日誌。

2026-12-23 開機畫面清理：`patches/efi/darwinboot-quiet-handoff.patch` 避免 DarwinBoot 正常路徑的 `Print`/`DEBUG` 文字出現在 UEFI 主控台（開機參數 `x1e-dboot-log=1` 可恢復），並從 `Entry.S` 移除交接綠色條；XNU `0055-x1e-quiet-early-boot-screen.patch` 預設關閉早期 framebuffer 進度條（`x1e-early-fb-progress=1` 可開啟 C 側進度條）並保留早期崩潰畫面；`X1EGopDisplay` 將開機 framebuffer 清除畫面從深藍色改為黑色。ASUS 實測（DarwinBoot SHA-256 `d731b329b0180032454b8a1efe0197671f101c28872000e3ba9354e526f06658`，KC SHA-256 `ee1e66261a7263596fdd951e1898f374a9b833ff23b1b47e231611a95dc92f0d`）：開機順序為 UniXNU 選單 → 黑畫面 → Apple 開機畫面，不再出現交接文字、彩色色帶、藍畫面或綠色條。這是畫面清理，不是開機加速（從重開到 SSH 實測約 22–26 秒，含 UniXNU 8 秒選單逾時）。保留 macOS 登入時自動恢復應用程式視窗時，登入過程中仍可能短暫閃出一個被恢復的應用程式視窗；關閉登入自動恢復可消除該閃現，本次依要求未修改。

2026-12-23 ASUS 內建 DMIC 擷取修正：先前 VA macro 只擷取到純零，因為 WCD9385 MIC BIAS3 供電與 SoundWire CSR 介面從未啟用。`X1EAudioEngine.h` 現在會投票 `bobb1`（`vreg_bob1`）3.6 V HPM 電源，設定 LPI TX/RX SoundWire 腳位（gpio0-5），透過 `lpasscc` TX CGCR 重設（`0x06EA0000 + 0xC010`）拉起 TX macro `0x06AE0000` 與 `swr2` `0x06D30000`，在 TLMM GPIO191 上給 WCD938x 重設脈衝，執行 WCD938x `io_init` 與 1.8 V MIC BIAS3 啟用序列，並補上缺少的擷取 MFC（`0x6031`）模組/設定以及 VA-SWR 除頻/重設與 DMIC 時鐘/PGA 順序。ASUS 2026-12-23 實測（KC SHA-256 `b38aaee9b7ecc67fd1478f1015074dc1eb3b37123cecf481461aa628e4bc171f`，ADT `552e18f857844fba8c8fd5ee26ae347bfb6b0c748978757ad277ee6730652463`）：`wcd(dev=1,id=0x1170223,err=0,bias=1,swr=0x4)`、`gs=0x3ff`、`rail=0xf`，開機自測 `mic(ok=1,rd=65/61,pk=577,mn=71,nz=58367)`，即時 `debug.x1e_audio_ctrl=2` 探測 `mic(ok=1,rd=128/120,pk=345,mn=51,nz=56372)`，`periodErr=0`，GPR 讀取逾時為 0。

2026-12-23 上游 Metal 前端 bundle：已刷新並重建 NativeMetal `f884d7e` + 目前 `NativeMetal-x1e-v59.patch`（補齊末尾缺少的 hunk 上下文）+ `NativeMetal-x1e-compat.patch`，以及 Mesa `85fda3b` + 目前 `mesa-85fda3b-x1e-ir3.patch`。`build-bundle-linux.py` 現在於 Linux 重新產生 AIR/PM4/frontend 原始碼，編譯 AIR 編譯池、pack cache、動態 threadgroup 特化與 A740 blit 改動並連結 bundle；Photos XR 修補已針對新產生的前端重新產生（SHA-256 `77510bcda14448f3c557326f7edcacb9fe80399c02d910f88646f695d4d2c08d`）。已安裝 Photos XR bundle cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`（二進位 SHA-256 `cecf488d1f0ffa00981ffd1b61a5d85f2c45c3e13476baf824d53e96582cc294`），trustcache SHA-256 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`（保留舊模組並新增 CDHash）；非 XR 建置 cdhash `0f80311dafd44e07ffb8bdfaaf24b3ecde73fd9c`。ASUS `26B8125` 開機驗證：WindowServer 已載入新 bundle，日誌出現 `CA_FORCE_TRIPLE_BUFFERED_LATENCY set`、`nmv2-cache-init mode=dir`、`nmv2-air-cache ... cold=30`、`nmv2-pass-emit submits=1536`，且 `X1EGpuResets=0`、`X1EGpuRecoveryFailures=0`、`X1EGpuPoisoned=No`、`X1EPresentLatch timeouts=0`、`X1EDpuUnderrunCount=0`；登入視窗階段開機檢查的 GPU 重設為 0；主控台登入並啟動 Photos/Safari/Codex 後，WindowServer 繼續正常繪製，觀察到 1 次已自癒的 GPU 搶占逾時（`X1EGpuResets=1`、`X1EGpuRecoveryFailures=0`、`X1EGpuPoisoned=No`、`X1EGpuPreempt dead=1 tmo=1`、`X1EPresentLatch timeouts=0`、`X1EDpuUnderrunCount=0`），其後數分鐘無崩潰、無新增重設；已登入工作階段中的 Photos 圖庫目視確認及 ASUS Metal 跑分仍待完成。

2026-12-23 天氣深度/模板 mip 修正：Weather 建立 16x16 四級 mip 的 `Depth32Float_Stencil8` TILE6_3 紋理時崩潰（`newTextureWithDescriptor:` 回傳 nil 並報 `tiled63_depth_mips_unsupported`，隨後 VFX `TexturePool.swift:62` fatal error）。`NativeMetal-x1e-weather-depth-mips.patch` 新增 TILE6_3 深度/模板 mip 佈局、D32F/S8 分平面視圖與逐 mip 深度附件定位，並放寬 Rust 視圖校驗以接受子級 D32F/X32_Stencil8 分平面視圖；`build-bundle-linux.py` 現在透過 Linux Rust 工具鏈從原始碼重建 `native-metal-v2-ffi`。重新產生的 Photos XR 修補固定前端 SHA-256 `77510bcda14448f3c557326f7edcacb9fe80399c02d910f88646f695d4d2c08d`。已部署 bundle cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`（二進位 SHA-256 `cecf488d1f0ffa00981ffd1b61a5d85f2c45c3e13476baf824d53e96582cc294`），trustcache SHA-256 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`。首個探針（bundle cdhash `c7b3bca9050c42db7a17a31298d85eb41f9b6fec`）已驗證 16x16 D32S8 mip 紋理建立、D32F/X32_Stencil8 分平面視圖及合併深度+模板 mip0 渲染通道，但 mip1 子視圖仍被 Rust 校驗拒絕。帶 Rust 修正的建置與 `06095ac` bundle 已於 02:47 部署；之後重開機主機失聯，最終探針及 Weather 啟動驗證仍待完成。 下一次開機並登入主控台後（2026-12-23 09:07），對 bundle cdhash `06095ac` 的最終探針通過全部 5 級 mip（16x16、8x8、4x4、2x2、1x1；所有命令緩衝 `rc=0`），Weather 啟動並持續執行超過 2 分鐘，未產生新的 DiagnosticReports 崩潰報告。Weather 仍會記錄非致命的 `MTLBinaryArchive is unsupported`（-5）/ renderbox precondition 故障，與上游 main 相同。

2026-12-30 上游同步（原始碼與宿主驗證；ASUS 實機重打待做）：fork 在已合併 PR #1（`4069455`）的基礎上，將上游 `287888c`（相對 `fb2a5dc` 的 73 個提交）合入 `sync/upstream-287888c`。合併保留本分支的 Wi-Fi 事件 15/55、ASUS USB xHCI/DWC3 拓撲、ADT identity 與韌體路徑，以及不啟用 XNU `0026` 和 `dev-no-assertions` 的選擇；同時納入 Metal 修復（Bitcode v1、HEIC 預覽、bicubic→LINEAR、非對齊列拷貝、資源完成/快取/GL 深度與 `loop-fmad`）、執行期 CPU 拓撲與 ADT 校驗、電池策略、USB4 晚枚舉/P0 方向與 xHCI 接收策略。`build-bundle-linux.py` 現在從 NativeMetal `f884d7e` 匯出乾淨原始碼到建置目錄並整套套用 v59/compat/fix-*/weather 補丁，Mesa 只補缺失的 ir3/loop-fmad 並在變動時重編；新產生前端 SHA-256 為 `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db`，Photos 補丁已依該真實前端重建並 clean-apply 驗證。`tools/update.py` 事務式更新工具已合入，但對 ASUS 多開機項佈局仍需先唯讀預覽驗證。宿主測試通過：CPU 拓撲、電池策略、Type-C DP、USB poll/Rx、P0 方向（非 ASan 30/30）、Wi-Fi 三組、GPU route/2m/slumber、`tools/test_update.py`、NVMe 晚枚舉模擬、free-wakeup；`test_memlat` 需要 aarch64 宿主，`test_p0_orientation` 的 ASan 執行存在環境性偶發段錯誤。以上均為原始碼合併與宿主驗證，尚未在 ASUS 上重打 KC/GPU bundle 或實機開機；上游未合入的 `fix/panic-wait-and-user-pac` 與 `fix/gpu-firmware-required` 仍列為後續項（後者須改造成尊重 `FWDIR/FW_BOARD_DIR`）。

2026-12-31 ASUS 整合建置：以 fork `main`（`18ac4fe`）為基礎，合入 15 個適用的通用上游修正，並保留本機專有修改。UniXNU 選單順序為 Windows、Ubuntu、GPU Native、CPU 60 Hz、可選 USB4；IOResources 與 NVMe 逐請求日誌改為明確開關，藍牙依已驗證方案在核心發佈 `/dev/cu.BLTH` 後由 `org.x1e.bluetool` 接替。重新建置的 KC 已包含 `X1ECamera`（SHA-256 `c31da5384146860291c1143e59d733af7b748fcb654f3c1ff71bd01b79c91344`，106 個 fileset 成員、12 個 native kext），ADT 使用 `lp-sip0=2051`（SHA-256 `03ee0766b7cefb1844120792c7a78a6940ce6fd96ff1ceb146fea2b21831f5b4`），`verify_fileset_layout` 通過。KC、ADT、選單以及相符的 BlueTool、MobileActivation、顯示 watchdog 與音訊自動拉起使用者空間已備份後寫入內建 ESP 與 p19；為確保首次開機回歸穩定，保留現有 GPU bundle。ASUS 實機開機驗證待執行。

## 2. 與上游 Yoga 的硬體差異

| 子系統 | ASUS S5507QAD | 上游 Yoga Slim 7x |
| --- | --- | --- |
| 面板 | 2880×1620，340×190 mm，無瀏海/觸控；提供 1440×810、1600×900 與原生 2880×1620 三檔（原生模式可能需勾選「顯示所有解析度」） | 2944×1840，90 Hz，有觸控與瀏海 |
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
- `tools/stage4-native-metal/build-bundle-linux.py`：從 NativeMetal `f884d7e` 匯出乾淨原始碼到建置目錄並整套套用 v59/compat/fix-*/weather 補丁，再重新產生 AIR/PM4/frontend 原始碼，透過 `deps/native-metal/tooling` 的 cargo + `llvm-objcopy` PAC 重新命名重建 arm64e `native-metal-v2-ffi` Rust 靜態庫，用 Linux clang 編譯 C/C++/ObjC++ 單元並透過 `link-bundle-linux.py` 連結 `NativeAdrenoMetalV2`；Mesa 只補缺失的 ir3/loop-fmad 並在變動時重編。`--photos-xr` 時套用針對新前端（SHA-256 `caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db`）重新產生、適配 ASUS `&BGA/&RhA` 表面路徑的 Photos Color XR 修補，並在 `26B8125`/`26C60` 對系統照片與 WindowServer 啟用 XR 表面。
- `tools/stage4-native-metal/link-bundle-linux.py`：以 cctools、Mesa 靜態庫與精確符號樁連結 `NativeAdrenoMetalV2.bundle`，再更新 ad-hoc CodeDirectory。
- `tools/add-gpu-bundle-trustcache.py`：把所有 Mach-O slice CDHash 加入 KC trustcache 本機模組。

### 音訊、Wi-Fi 與相機

- **上游同步基準**：`sqlsec/Snapdragon-Hackintosh` 的 `c0d3d98`（35 個新提交已合併到本機 `dev`；ASUS 開機驗證 KC SHA-256 `a266af62e630f558046d726c4768f0f3dff123a12ed693c97d45c829885ae1b0`）。本 fork 沿用其 HID 鎖序修復、Metal 前端提交/回呼修復、Adreno CP 修復、電池/SMC 腳本、可選的 3 埠 USB4/Thunderbolt 4 驅動（`X1E_USB4=1`、開機參數 `x1e-usb4=7`）、圓角工具以及 Metal AIR 編譯器 pool/pack cache/A740 blit 變更；USB4 尚未在 ASUS 實機驗證；新的上游 Metal 前端功能已於 2026-12-23 重建進 ASUS GPU bundle 並由 WindowServer 載入（見下方 Metal bundle 項目）。音訊、顯示與相機保留上游實作，並把 ASUS 硬體差異隔離在機型巨集中，不另外維護一套分叉協定堆疊。
- **已按 ASUS 適配並納入 KC 的模組**：`X1ECamera` 使用 OV02C10、CSIPHY4、完整 CSID0→IFE0 路徑與單一 2.8 V 供電軌，並移除 Yoga 的機械快門/LED 假設；ASUS 模組相對 Yoga 旋轉 180°，驅動在感測器內同時啟用 HFLIP/VFLIP（`XWin=2/YWin=2/0x3820=0xB0`），因此預覽、CMIO 與 AVFoundation 共用正確方向且 Bayer 相位不變。宿主測試在 Yoga 與 ASUS 設定下均為 `30/30 passed`。相機是最後一個 native fileset；位址由確定性槽位配置，不再要求與歷史建置逐位址一致。p16 主要區與 p17 驗證項均啟用 `x1e-camera=3`。
- **已移植的 Photos/桌布相容層**：上游 Photos Color XR 修補已針對合併後原始碼產生的 ASUS 前端重新產生，並在 Linux 重建為獨立 GPU bundle（Photos XR cdhash `06095ac6cbd0e662831dfd2cf20f1cae5351aeab`），安裝到 p19 `/Library/GPUBundles/NativeAdrenoMetalV2.bundle`；trustcache 已更新，保留舊模組並僅加入新 CDHash。目前 `26B8125` 與上游 `26C60` 會啟用受限 XR 路徑，其他系統版本自動維持原路徑。WindowServer 已在開機時載入該 bundle 且 GPU 重設為 0；已登入工作階段中的 Photos 圖庫縮圖視覺驗證仍待完成。
- **暫緩引入的上游項目**：Hexagon NPU/CDSP 執行環境仍僅適用於上游 `26C60`/27.3（`X1ECdspService.cpp` 檢查 26C60 核心 banner/IOSurfaceRoot 佈局，腳本要求 build 26C60），因此未在目前 27.2 `26B8125` KC 中啟用；ASUS 的 CDSP 韌體路徑適配（`ASUSTeK/vivobook-s15` 與 Windows `CDSP/` dsp 檔案）已準備好供未來 27.3 建置使用。26C60 實驗核心設定與只適用於 Yoga 面板的 Dynamic Island/90 Hz 程式碼也暫緩。上游 `0047-dev-no-assertions` 在 ASUS 上兩次停在 launchd 階段，補丁保留在倉庫中但預設不啟用，需單獨回歸後再決定。
- `tools/stage5-wifi/build-supplicant-macos.sh`：Linux 交叉編譯 macOS arm64 `wpa_supplicant`，隨 addon 離線安裝。
- `tools/stage1-kc/native-audio/hal/build-hal-linux.sh`：在 Linux 建置 universal `arm64 + arm64e` 的 `X1EAudio.driver`，並產生含 `Info.plist`/`CodeResources` 專用槽的 ad-hoc CodeDirectory。
- `tools/stage5-camera/build-macos.sh` 與 `cmio/build.sh`：在 Linux 交叉編譯相機工具、檢視器與 CMIO。
- 目標 macOS 內建 `codesign` 只用於本機 ad-hoc 簽署與延伸功能啟用，不需要第二台 Mac。

音訊 HAL 的 Linux 交叉建置已補上 `arm64e` slice，並修正尾頁雜湊規則：XNU 與 Apple `codesign` 對最後一個不足一頁的頁面只校驗 `codeLimit` 內的實際位元組，不會先補零。真機已確認揚聲器、內建麥克風非零擷取、相機本機取流與 180° 方向校正；重建後的 Photos XR bundle 已在 `26B8125` 由 WindowServer 載入，已登入工作階段中的圖庫縮圖驗證仍待完成。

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

上游新增的 `tools/update.py` 可事務式更新 ESP 與 macOS 使用者空間元件，預設唯讀預覽；在 ASUS 上先確認它保留 `unixnu-asus-vivobook-s15*.toml`、Ubuntu/Windows 開機項與一次性 `BootNext`，確認後再加 `--execute`。

### 可重現性

儲存庫中的程式、文件、提交史與脫敏日誌摘要構成可重現的權威狀態。每台機器都在自己的 Ubuntu 中產生 `config/machine.env`；不要提交或傳播密碼、私鑰、IP、`machine.env`、韌體或 IPSW。

## 已知未修問題（2026-12-23）

- **登入時短暫閃出已恢復的應用程式視窗**：保留 macOS 應用程式視窗自動恢復時，登入會恢復上次執行的 13 個應用程式（`~/Library/Group Containers/group.com.apple.loginwindow.persistent-apps/persistantApps`），某個已恢復視窗（例如網易雲音樂）可能被提前置前約 1.5 秒，之後才被 `WindowManager` 移回桌面後面。GPU 重置為 0，這是 macOS 登入/TAL 恢復順序行為，不是開機畫面修補造成。使用者選擇保留應用程式恢復，因此問題仍未修復；可選方案（隱藏啟動已恢復應用程式或停用登入自動恢復）均未採用。
- **調度中心小工具閃爍與液態玻璃殘留**：三指上滑進入調度中心時，桌面左側三個小工具（行事曆、天氣、照片回憶）會一閃一閃；下滑退出後仍停留在半透明液態玻璃狀態，輕點桌面觸發重繪後才恢復正常。ASUS 2026-12-23 實測：GPU 重置 0、`X1EGpuPoisoned = No`、NotificationCenter/GPU 無報錯；懷疑是退出 Exposé 後 `WindowManager`/SkyLight 的 backdrop 或重繪狀態問題，仍待修復。
- **App Store 介面顯示問題（待補充）**：ASUS 上 App Store 已驗證可登入，但可能仍有顯示/UI 類 bug；目前缺少截圖與重現描述，待進一步定位。
- **天氣深度/模板 mip 修正、定位與權限（2026-12-23）**：Weather 的 VFX 崩潰（`tiled63_depth_mips_unsupported` -> `TexturePool.swift:62`）已由 `NativeMetal-x1e-weather-depth-mips.patch` 與 bundle `06095ac` 修正；無頭探針全部 5 級 mip 通過（`rc=0`），Weather 啟動並持續執行超過 2 分鐘且無新崩潰報告。Weather 仍記錄非致命的 `MTLBinaryArchive is unsupported` / renderbox precondition 故障。定位服務先前被系統級關閉（locationd 拒絕可執行檔）；備份 `/tmp/locationd-backup-093123` 後，向 `/var/db/locationd/Library/Preferences/ByHost/com.apple.locationd.<locationd-UUID>.plist` 寫入 `LocationServicesEnabled=true` 並重新啟動 locationd，Weather 由 `denied` 變為 `notDetermined`，現已顯示定位授權提示。更深的實測原因：`airportd` 的即時掃描以 `error=0` 完成並更新自身掃描快取，`locationd` 也記錄 `WifiScan, executed ... n 17/18`，但之後 `locationd` 從未收到 `com.apple.coreWLAN.notification.scanCache`，也從未執行 `WifiLoc, processScanResult`/`@WifiFlow`（初始為 `@WifiFlow aps in 0 ... usableAps 0 ... nofix`），重現上游 issue #77。上游 OPPO Pad Mini PR #13（macOS 27.3 / IO80211 26C5035r）發現 `airportd` 單獨處理 Apple80211 事件 15（`SCAN_CACHE_UPDATED`），並在成功掃描且 BSS 刷新後先送事件 10 再送事件 15、且只在完成時計入掃描覆蓋，從而修正 Maps/Weather。該修復已移植到 `tools/stage1-kc/native-wifi/X1EApple80211.cpp`，並把事件 15 延後 100 ms（`e6cbc57`）送出，確保 `airportd` 先讀完 `kScanResult` 更新 CoreWLAN 快取再通知 locationd。已部署 KC SHA-256 `8a923aeccde404cd482f116515cc419c4c7f0c37cf8186727fff45ae48cf35bf`、ADT `16271623be37b02f43d135699ec7eaa42c32a3f08ecbec78ba9852b6a63884f5`，trustcache 未變 `e670211cdafbc593be9abc9e0311c65620868ace4e8a432916eb85e6455135ac`；ESP/GPT 備份 `build/esp-backup/full-ESP-20261223-102819`、`gpt-20261223-102819.bin`、`UniXNU-20261223-102820`。**ASUS 2026-12-23 10:29 實測通過**：核心環出現 `a80211: event 15 (0 bytes) -> 0`；`airportd` 記錄 `_bsd_80211_event_callback: SCAN_CACHE_UPDATED/15 (en0)`；`locationd` 記錄 `WifiService, event ... scanCache, resultCount, 25`、`WifiLoc, processScanResult, aps, 25`、`@WifiFlow aps in 25 cleaned 25 usableAps 11 maxAge 20.1`、`compute 11 hacc 40.0 conf 80`、`@ClxWifi Fix 1 ... acc 40.00` 與 `outcome fix`；較早一次 `resultCount 1` 的通知也給出 `acc 60.00` fix。本次開機沒有新的 `locationd` 崩潰。Weather 的應用層定位權限仍需登入桌面點 Allow；使用者已恢復自動加入，重開機後已自動連上 B0514。
- **開機時 Wi-Fi 自動加入競態（2026-12-23 分析）**：02:47 開機時 `X1EWifi` 已掛載 `en0` 並在 02:47:57 達到 stage=4，但 airportd 在 02:48:01/10/13 的自動加入嘗試均以 `error=(37 'driver not available'), reason=DriverUnavailable` 中止；02:49:01 的 60 秒背景掃描成功（41–49 個結果）卻未重新觸發加入，02:58:21 的螢幕關閉重試也以 `DriverUnavailable` 中止。較早的 02:34 與 02:41 開機在 airportd 啟動約 8–9 秒後成功自動加入 B0514，因此這是首次開機時自動加入/驅動就緒的時序競爭。此外 `/Library/Preferences/com.apple.wifi.known-networks.plist` 目前為 B0514 儲存了 `AutoJoinDisabled => true`（airportd 於 09:05:57 記錄 `Auto-join disabled state changed`），因此在 Wi-Fi 設定中重新開啟「自動加入」之前，B0514 不會自動連線。
- **登入後 GPU 搶占逾時自癒（2026-12-23）**：登入視窗階段的開機檢查為 `X1EGpuResets=0`；主控台登入並啟動 Photos、Safari、Codex 後發生 1 次 GPU 搶占逾時（`X1EGpuPreempt dead=1 tmo=1`），自癒後為 `X1EGpuResets=1`、`X1EGpuRecoveryFailures=0`、`X1EGpuPoisoned=No`；WindowServer 繼續繪製，`X1EPresentLatch timeouts=0`、`X1EDpuUnderrunCount=0`，之後重設計數保持 1。這與上游 Yoga 曾出現的已自癒搶占逾時屬於同類現象；持續觀察重建後的 Metal bundle 是否復發。

## 後續優先順序

首先在 ASUS 上重打 KC/GPU bundle，並用一次性 `BootNext` 驗證本次上游合併，再繼續以下硬體項。

1. 完成 USB-C×2、USB-A×2、TF 與 DP 回歸，並移植 ASUS EC/風扇遙測。
2. 排查關機卡住問題，並建立 `swap_wait` 與 ASUS 效能/流暢度基準。
3. 實作 `IONVRAMController`，補齊跨開機 NVRAM 持久化（含電池健康）。
4. 登入桌面，授予天氣定位權限並驗證深度 mip 與 CoreLocation 修正後的啟動/定位行為；執行 ASUS Metal 跑分並完成 Photos 圖庫縮圖驗證；單獨驗證 FaceTime，並追蹤上游 CoreLocation issue #77。
5. 保留本機 MobileActivation 橋接（`x1e-absentd`）；Apple Account 登入與尋找我的 Mac 已驗證，而依賴 SEP/OIC 的 BAA/證明、進階啟用鎖仍不完整，App Store 可能存在的顯示類問題也待排查。
