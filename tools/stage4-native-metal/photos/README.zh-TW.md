# 照片的選用 XR 相容模式

[简体中文](README.md) · [English](README.en.md)

[問題 #5](https://github.com/sqlsec/Snapdragon-Hackintosh/issues/5) 記錄了內建顯示器使用 Color LCD 時，照片在設定 CAMetalLayer 延伸格式時結束的現象。本 fork 已將修正移植到純 Linux 建置鏈，只對 macOS 27.2 `26B8125`（ASUS 目前系統）與上游 macOS 27.3 `26C60` 的系統照片及 WindowServer 啟用；其他版本會依 `sysctl -n kern.osversion` 自動回到原路徑。

## 建置與還原

依照[安裝文件](../../../docs/zh-TW/install.md)準備 NativeMetal 與 Mesa。ASUS 工作流直接在 Ubuntu 建置，不需要第二台 Mac；兩種設定使用不同輸出目錄，但安裝前仍應備份 p19 現有外掛與 trustcache。

```bash
python3 tools/stage4-native-metal/build-bundle-linux.py --photos-xr
```

輸出位於 `deps/native-metal/build-bundle-photos-xr/NativeAdrenoMetalV2.bundle`。腳本會檢查固定的 ASUS v59 前端雜湊，只對該快照套用 `frontend.patch`；不符時立即停止。安裝時同步更新 trustcache 並重新啟動，讓照片和 WindowServer 使用同一版外掛。還原時恢復先前保存的外掛與 trustcache，或不加 `--photos-xr` 重新建置安裝，再重新啟動。

## 適用範圍

- 在啟用的建置中，只有系統照片和 WindowServer 加入 XR 能力查詢。照片透過 FP16 中間紋理寫回 552–555 格式。WindowServer 可自行測試本機 XR 紋理，匯入外部共用圖面的 XR 格式須核對格式、配置、寫入世代與種子，且僅可讀取。圖面標記用於一致性檢查，不提供身分驗證。
- 圖庫在一次有效的 554 寫回後檢查內建顯示器視窗和圖層。重新繫結要求同一視窗中唯一可見的相符目標。原圖層仍可見、目標不明確或屬性不符時不切換。關閉完整 HDR 時，外掛程式撤回自己的 EDR 請求並持續觀察原圖層。重新開啟後會再次檢查視窗、顯示器和圖層的唯一性。外掛程式不寫入使用者偏好，不改變顯示器色彩描述檔。
- 在 ARM64 上，符合條件的照片 554 寫回使用 NEON 處理完整的 8 像素組，尾端仍以純量轉換。等待柵欄、鎖定、種子驗證與發布順序維持不變。

83ED 是測試機型。執行時檢查系統建置版本、應用程式身分與 X1-85 晶片，不依照虛擬機回報的 Mac 機型判定主機板。照片的 Metal 著色器在圖庫出現前就可能編譯，因此此裝置在照片程序中使用 Tier 2 引數緩衝區編譯選項，不對 OpenCL 或其他應用程式啟用。只有在不帶函式常數的 Core Image 名稱查詢未命中時，才嘗試從原始程式庫恢復同名函式。

關閉視窗會清除圖庫狀態。調整大小後須由原圖層確認新尺寸，或經新的有效寫回重新比對。定時檢查仍會核對前景狀態、顯示器、可見性與偏好，已接管且穩定的圖層不重複掃描整棵圖層樹。

尚未完成寫回的同一影格無法重複使用。主執行緒和提交執行緒直接拒絕此類衝突，其他執行緒最多等待 350 毫秒。寫回中斷時，外掛程式會在釋放預留前隔離尚未完成的寫入。每個 XR 中間圖面上限 128 MiB，每個命令緩衝區累計最多保留 128 MiB 的 XR 複製暫存。並行圖面及命令緩衝區分別計算。

從側邊欄返回圖庫時，視窗更新或相符的 FP16 繪製可以提前觸發檢查。只有主執行緒能重新確認圖層歸屬並恢復高光。重複通知會合併，過期回呼會失效。若同尺寸圖層已移除，外掛會提前嘗試綁定新圖層，原有定時重試仍保留。

## 驗證

Linux 上的 `test_pixels.cpp` 會同時覆蓋純量與 aarch64 NEON 路徑：

```bash
clang++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Itools/stage4-native-metal/photos \
  tools/stage4-native-metal/photos/test_pixels.cpp -o /tmp/test_photos_pixels
/tmp/test_photos_pixels
```

完整並行、圖庫、取消寫回與 IOSurface 測試仍須在具 macOS 27 SDK 的 Apple 晶片 Mac 上執行 `bash tools/stage4-native-metal/photos/test.sh`。

實機請比較預設版和啟用版的 Color LCD 啟動、縮圖、反覆切換側邊欄、單張檢視、編輯與返回、在同一視窗關閉再開啟完整 HDR 及點擊反應。維持相同核心、縮放、亮度與偏好。獨立的 `layer_formats.m` 程序不具備照片的身分，無法單獨驗證本路徑。效能和像素回歸依[基準規範](../../../docs/zh-TW/benchmarks.md)測量。
