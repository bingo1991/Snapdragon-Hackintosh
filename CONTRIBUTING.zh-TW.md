# 參與貢獻

[简体中文](CONTRIBUTING.md) · **繁體中文** · [English](CONTRIBUTING.en.md)

感謝你願意改進 Snapdragon Hackintosh！為了讓每個改動都**可驗證、可回退、可比較**，提交 PR 時請遵守以下約定。

## PR 必須滿足的條件

### 1. 附上跑分與最佳化前後的對比（必填）

**沒有對比資料的 PR 不會被合併。** 即使改動看起來與效能無關（例如修正驅動程式錯誤），也要證明它沒有讓效能退步。

- 依 [docs/zh-TW/benchmarks.md](docs/zh-TW/benchmarks.md) 的方法，在**同一台機器、同一套條件**下，先測 `main`，再測你的分支。
- 每項至少跑 3 次，取中位數。
- 以下列表格格式填寫，附上 Geekbench Browser 連結，以及 `tools/perf-suite/run-full-benchmark.sh` 輸出的原始檔案（可打包成附件，也可放到 Gist）。

| 項目 | main（前） | 本 PR（後） | 變化 |
| --- | ---: | ---: | ---: |
| GB7 CPU 單核 | | | |
| GB7 CPU 多核 | | | |
| GB7 Metal | | | |
| GB7 OpenCL | | | |
| GPU 頻寬 `BENCH_BW_VEC4`（GB/s） | | | |
| Safari 拖曳視窗平均 FPS / 1% low | | | |
| 改動涉及的專項指標（如 Wi-Fi 傳輸量、開機時間、功耗） | | | |

- 改動涉及 GPU 或顯示時，還必須附上 `pixel_regression` 的結果（須 21/21 通過）。
- 成績下降超過 2% 時，必須說明原因與取捨（例如「換來了正確性或穩定性」）。

### 2. 寫清楚測試環境

機型與記憶體、macOS 版本與 Build、使用的開機項目與開機參數、提交編號，以及測試時是否接電源、更新率是多少。

### 3. 確保安全

- 不能寫入韌體分割區，不能修改 BootOrder，不能擴大 NVMe 寫入白名單的範圍。
- 涉及開機鏈或 NVMe 的改動，要說明出問題時使用者如何回退。

### 4. 不洩漏隱私與機密

- **絕對不要提交** `config/machine.env`、序號、MLB、ECID、卷宗 UUID、Wi-Fi 密碼、SSH 金鑰、內網 IP、個人路徑。
- 日誌與截圖在上傳前要遮蔽。「關於這台 Mac」的截圖會顯示序號，請務必遮住。

### 5. 遵守授權與淨室規則

- Linux / Windows 驅動程式與 ACPI 表只能當作規格參考，**不要把它們的程式碼複製進 Darwin 原始碼**。
- 改寫 MIT / BSD / APSL 程式碼時，保留原版權聲明，並註明出處。GPL 程式碼只能作為獨立元件使用。
- 不要提交 Apple 系統檔案（IPSW、kernelcache、KDK、dyld cache），也不要提交高通或聯想的韌體。

### 6. 程式碼與提交

- 一個 PR 只做一件事。大型改動請先開 Issue 討論。
- 新的開機參數寫進 `config/unixnu.toml` 並在 PR 中說明，預設值必須維持原有行為。
- 能在宿主上做單元測試的邏輯（例如 `tools/stage1-kc/native-*/test_*.c*`），請補上測試並以 ASan / UBSan 執行通過。
- 核心改動以修補檔形式放進 `patches/xnu-x1e/`，並加入 `series`。
- 改動了使用者可見的行為，請同步更新三種語言的文件（简体中文、繁體中文、English）。若翻譯有困難，可以在 PR 中請維護者協助。

## 回報 Issue

請使用 Issue 範本，附上機型、macOS 版本、開機項目，以及 `sudo tools/fetch-xnu-log.sh` 輸出的日誌（**刪除序號與 UUID**）。

## 行為準則

友善交流，對事不對人。本專案是社群獨立進行的非營利專案，與 Apple、高通、聯想或 ASUS 皆無隸屬關係。
