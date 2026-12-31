# BK_ESP｜BLE 與管理網頁

[開發指南](../AGENTS.md) · [系統設計](design.md) · [硬體](hardware.md) · [目前狀態](status.md)

目前版本為 `feature-debug-1`，廣播名稱為 `BK_ESP`，僅接受一條連線。bench 未驗證擁有者，限隔離測試台。

## GATT 與 JSON Lines

廣播名稱為 `BK_ESP`。Web Bluetooth 與一般 BLE 客戶端共用 Nordic UART Service（NUS）格式，方向以 ESP32 為準。

| 項目 | UUID | 操作 |
| --- | --- | --- |
| Service | `6e400001-b5a3-f393-e0a9-e50e24dcca9e` | 連線後尋找此服務 |
| RX | `6e400002-b5a3-f393-e0a9-e50e24dcca9e` | Write 或 Write Without Response |
| TX | `6e400003-b5a3-f393-e0a9-e50e24dcca9e` | Notify，先啟用通知才能寫入 RX |

- UTF-8 JSON Lines，每則訊息結尾送出實際的 LF（`0x0A`）。接收端支援跨包重組與同包多行。韌體每行最多接收 512 bytes（不含 LF），送出最多 1024 bytes（含 LF）。超長輸入丟棄到下一個 LF。
- 每個請求包含 `id`、`cmd` 與選用的 `topic`，拒絕重複欄位。角度與設定值使用字串。
- `id` 為 1 到 4294967295 的十進位整數。同一連線嚴格遞增，立即停止可重送。
- 網頁逐筆送出請求，每次寫入最多 20 bytes。韌體以協商後的 ATT MTU 減 3 作為通知負載上限。待送緩衝區為 4096 bytes，溢位或連續 100 次送出失敗時中斷連線，避免繼續傳送不完整的資料。

## 指令

| 指令 | 用途與 topic |
| --- | --- |
| ping、get_info | 測試連線、取得版本與 BLE 資訊 |
| demo_state、demo_stop | 查詢狀態並刷新心跳、立即停止 PWM |
| demo_servo | 校正試轉，角度字串為 45–135 |
| set_touch | 如 1_20_10，表示啟用、降幅 20%、亮燈 10 秒。範圍 5–75%、1–60 秒 |
| set_latch | 如 1_88_103，表示啟用、卡入 88°、退出 103°。兩個角度各為 45–135° |

成功回覆與 `demo_state` 均傳回 `touch_cfg`、`latch_cfg`，為上述順序的整數陣列。另含 `touch_raw`、`baseline`、`touch_active`、`warning_led`。參數越界回覆 `invalid_config`，PWM 輸出中回覆 `stop_pwm_first`，儲存失敗回覆 `storage_error`，停用卡榫校正時試轉回覆 `latch_disabled`。

送出 `{"id":3,"cmd":"demo_servo","topic":"90"}`，角度格式或範圍錯誤回覆 `invalid_angle`。兩端須穩定放開至少 20 ms 且無故障（`check_limits`）。保持期間可直接換角。

D27 原始計數讀取失敗時回傳 null。

狀態回應 data 包含 angle（最後指令角度，初始 0）、pwm（持續輸出請求）、limit_open、limit_closed、fault。demo_servo 和 demo_state 會刷新 1200 ms 心跳。持續保持至停止、斷線、心跳逾時或端點異常，後兩者保留故障至重啟。沒有角度或電源回授，不表示已到位。操作見[校正步驟](demo.md#sg90-卡榫校正)。

## 管理網頁與參數

入口為 [web/index.html](../web/index.html)，樣式在 `web/css/`，連線、協定與介面分別在 `web/js/` 的 `ble.js`、`protocol.js`、`app.js`。

在根目錄執行 `python -m http.server 8765 --bind 127.0.0.1 --directory web`，同機開啟[管理頁](http://127.0.0.1:8765/)。手機使用 HTTPS 與支援 Web Bluetooth 的瀏覽器。

- **硬體資訊**以 `demo_state` 顯示機構狀態、兩端接點、SG90 指令角度與 PWM、觸碰、警示燈及故障原因。故障優先於校正與端點摘要，兩端放開時位置未知。兩個功能頁共用此區，斷線時清除讀值。下方列出開發板配置、裝置名稱、韌體版本與 BLE 加密狀態。
- **功能選單**可切換電容感測與警示、卡榫角度設定。離線時可查看兩頁，連線後才能儲存或試轉。PWM 保持期間須先停止才能離開校正頁。參數與實機操作見[驗收步驟](demo.md#兩項功能設定版驗收)。
