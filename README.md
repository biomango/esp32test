# ESP32-S3-Touch-AMOLED-1.75 + 華夏彩 CST820 觸控測試韌體

本專案為 **Waveshare ESP32-S3-Touch-AMOLED-1.75** 開發板更換 **華夏彩光電 (`H0175Y003AMT003 V1`) 1.75 吋 466×466 圓屏（CO5300 顯示 + CST820 觸控）** 的獨立測試程式（ESP-IDF v5.5）。

## 硬體接腳確認（對照原版原理圖）

| 功能 | ESP32-S3 GPIO | 備註 |
| :--- | :--- | :--- |
| `LCD_CS` | `GPIO12` | CO5300 QSPI CS |
| `LCD_PCLK` | `GPIO38` | CO5300 QSPI CLK |
| `LCD_DATA0..3` | `GPIO4, 5, 6, 7` | CO5300 QSPI 4-bit Data |
| `LCD_RST` | `GPIO39` | 顯示復位 |
| `LCD_TE` | `GPIO13` | Tearing Effect |
| `TP_SCL` / `TP_SDA` | `GPIO14` / `GPIO15` | CST820 I²C（位址 `0x15`） |
| `TP_RST` | `GPIO40` | 觸控復位 |
| `TP_INT` | `GPIO11` | 觸控中斷 |

## 測試畫面說明

1. **四個角落方塊**：左上紅、右上綠、左下藍、右下黃，用來確認畫面方向與 `x_gap=6` 是否正確。
2. **上方狀態條**：
   - **橘黃色**：等待 CST820 回應（CST820 未觸摸時可能會進入待機休眠，請用手指碰觸螢幕喚醒）。
   - **綠色**：已成功透過 I²C (`0x15`) 讀取到 CST820。
3. **觸控畫點**：手指滑動螢幕會在對應座標繪製青色方點，並於 USB Serial (`115200` baud) 印出座標與 I²C 掃描結果。
4. **下方紅色方塊**：點擊可清除畫點並重繪測試底圖。

## 如何透過 GitHub Actions 取得 `.bin` 並燒錄

1. 打開本儲存庫的 **Actions** 頁籤，點進最新成功的 **`Build ESP32-S3 CST820 Touch Test Firmware`** 工作流。
2. 在頁面最下方的 **Artifacts** 下載 **`esp32s3-cst820-touch-test-bin`** 壓縮檔並解壓縮。
3. 使用 **`esp32s3-cst820-touch-test-merged.bin`** 從位址 **`0x0`** 直接燒錄：
   ```bash
   esptool.py --chip esp32s3 --baud 921600 write_flash 0x0 esp32s3-cst820-touch-test-merged.bin
   ```
   （也可使用 Espressif Flash Download Tool 或瀏覽器版 ESP Web Tool，燒錄位址填入 `0x0`。）
4. 燒錄完成後開啟 USB Serial Monitor（`115200` baud）即可看到 I²C 掃描結果與觸控座標紀錄。
