# BK_ESP｜BLE 與管理網頁

[開發指南](../AGENTS.md) · [系統設計](design.md) · [硬體](hardware.md) · [目前狀態](status.md)

## 通訊架構與模式

預設 [USB 測試版](bench.md) 不廣播 BLE。BLE 建置使用 NimBLE，同時只接受一條連線，斷線後恢復廣播。啟用 TX 通知後先送 `get_info`，依 `data.ble.security_mode` 和 `data.firmware_version` 辨識韌體。客戶端不能切換模式。

| 模式 | 版本或用途 | 授權與實作範圍 |
| --- | --- | --- |
| `bench` | `n20-demo-5`（ble-demo） | N20、警示燈及試播 |
| `bench` | `servo-demo-3`（servo-demo） | SG90 校正及 D27 電容原始計數 |
| `development` | DEV，`0.1.0-dev` | 免配對，無綁定，鎖具與電池均模擬，停用 HID 與 Keyless |
| `owner` | OWNER 正式版 | 目前只開放 ping、get_info，單一擁有者授權尚在規劃 |

**兩種 bench 均無配對、身分驗證或鏈路加密，任何連線者都可操作。** 僅限有人看管、與車輪隔離的[測試台](demo.md)。所有模式均無 `lock` 指令。

## GATT 與 JSON Lines

廣播名稱為 `BK_ESP`。Web Bluetooth 與一般 BLE 客戶端共用 Nordic UART Service（NUS）格式，方向以 ESP32 為準。

| 項目 | UUID | 操作 |
| --- | --- | --- |
| Service | `6e400001-b5a3-f393-e0a9-e50e24dcca9e` | 連線後尋找此服務 |
| RX | `6e400002-b5a3-f393-e0a9-e50e24dcca9e` | Write 或 Write Without Response |
| TX | `6e400003-b5a3-f393-e0a9-e50e24dcca9e` | Notify，先啟用通知才能寫入 RX |

- UTF-8 JSON Lines，每則訊息結尾送出實際的 LF（`0x0A`）。接收端支援跨包重組與同包多行。韌體每行最多接收 512 bytes（不含 LF），送出最多 1024 bytes（含 LF）。超長輸入丟棄到下一個 LF。
- 目前請求為扁平物件，只接受 `id`、`cmd` 與選用的 `topic`。欄位名稱和字串值採未跳脫的小寫英數字與底線，`cmd` 最長 39 字元，`topic` 最長 23 字元。僅下表指定的指令帶 `topic`。拒絕重複欄位或自行宣告的權限。
- `id` 為 1 到 4294967295 的十進位整數。bench 同一連線須嚴格遞增，`demo_stop` 例外。DEV／OWNER 保留最近 16 個編號及開鎖請求編號。重複編號回覆 `duplicate_id`，回覆遺失時用新編號查詢該模式的狀態。
- 網頁逐筆送出請求，每次寫入最多 20 bytes。韌體以協商後的 ATT MTU 減 3 作為通知負載上限。待送緩衝區為 4096 bytes，溢位或連續 100 次送出失敗時中斷連線，避免繼續傳送不完整的資料。

## 指令與權限

| 指令 | 適用模式 | 參數與行為 |
| --- | --- | --- |
| `ping`、`get_info` | 全部 BLE | 免驗證，測延遲或查版本與連線資訊 |
| `demo_state`、`demo_stop` | 兩種 bench | 查詢並維持心跳，或立即停止 |
| `demo_enable` | N20 | `open` 或 `closed`，目視確認起點 |
| `demo_forward`、`demo_reverse` | N20 | 啟用後前進或後退一趟 |
| `demo_led_on`、`demo_led_off` | N20 | 啟用後控制警示燈 |
| `demo_sound`、`demo_tone` | N20 | 未啟用馬達控制時試播 |
| `demo_servo` | SG90 | `"45"` 至 `"135"`，十進位字串，不加前導零 |
| `subscribe` | DEV | `state`，訂閱增量 |
| `get_state`、`get_battery`、`unlock` | DEV | 模擬快照、電池或開鎖 |

只有 `demo_enable`、`demo_servo`、`subscribe` 必填 `topic`，其餘省略。拒絕的請求不產生動作或完成事件。無法解析時 `id` 為 `null`。常見錯誤有 `invalid_request`、`line_too_long`、`unknown_command`、`invalid_topic`、`busy` 和 `already_unlocked`。

## 各模式特殊規則

### N20 展示

- 啟用前須靜止且端點與起點相容，許可 5 分鐘。起點格式錯誤回覆 `invalid_origin`。拒絕動作中重入，受理不代表到位。舊網頁無法啟動展示。
- 網頁每次回應後等 180 ms 再查 `demo_state`。心跳中斷 1200 ms、斷線或取消通知即停機。`demo_stop` 停止驅動、取消試播、熄燈並撤銷許可。
- n20-demo-2 起可點亮 D13 十秒，重開重新計時。n20-demo-4 起可播一次 ding.mp3，n20-demo-5 起可直接產生 1 秒 1 kHz 單聲道測試音。播放與啟用互斥，衝突回覆 `busy`，初始化失敗回覆 `audio_unavailable`。

回應 data 包含 `enabled`、`motor`（1、0、-1）、`checking`、`side`、`limit_open`、`limit_closed`、`warning_led`（新版布林輸出狀態）、`fault`。side 為操作員指定起點或最近確認的端點，無法證明卡榫位置。

n20-demo-4 在展示回應的 data 中增加 `audio`。網頁送出 `{"id":2,"cmd":"demo_sound"}` 後以遞增 ID 輪詢 `demo_state`。狀態包括 ready（待命）、playing（受理至傳送結束）、stopping（取消中）、done（輸出完成）、missing（讀檔失敗）、decode_error（解碼失敗或逾時）、i2s_error（輸出失敗）、unavailable（初始化失敗）。斷線或取消通知時取消播放。舊韌體沒有此欄位，網頁停用試播。

### SG90 校正

#### 兩項功能設定版

`feature-debug-1` 沿用 bench 模式與 SG90 試轉、心跳及端點保護。管理頁連線後可切換「電容感測與警示」與「卡榫角度設定」。兩項預設停用。設定以單一功能為單位寫入 NVS，重啟後讀回。儲存角度不會啟動 PWM。PWM 輸出中須先停止才能寫設定。

| 指令 | 必填 topic 範例 | 欄位順序 |
| --- | --- | --- |
| `set_touch` | `1_20_10` | 啟用 0／1、相對未觸碰基準降幅 5–75%、亮燈 1–60 秒 |
| `set_latch` | `1_90_90` | 啟用校正 0／1、卡入角度、退出角度，各 45–135° |

成功回覆與 `demo_state` 均傳回 `touch_cfg`、`latch_cfg`，為上述順序的整數陣列。另含 `touch_raw`、`baseline`、`touch_active`、`warning_led`。參數越界回覆 `invalid_config`，PWM 輸出中回覆 `stop_pwm_first`，儲存失敗回覆 `storage_error`，停用卡榫校正時試轉回覆 `latch_disabled`。

送出 `{"id":3,"cmd":"demo_servo","topic":"90"}`，角度格式或範圍錯誤回覆 `invalid_angle`。兩端須穩定放開至少 20 ms 且無故障（`check_limits`）。保持期間可直接換角。

servo-demo-3 的展示回應另含 `touch_raw`，為 D27／TOUCH7 最新原始計數，讀取失敗回傳 `null`。管理頁沿用 `demo_state` 輪詢，斷線即清除讀值。

展示回應 data 包含 angle（最後指令角度，初始 0）、pwm（持續輸出請求）、limit_open、limit_closed、fault。demo_servo 和 demo_state 會刷新 1200 ms 心跳。持續保持至停止、斷線、心跳逾時或端點異常，後兩者保留故障至重啟。沒有角度或電源回授，不表示已到位。操作見[校正步驟](demo.md#sg90-卡榫校正)。

### DEV 模擬

開發版在模擬快照、狀態增量、電池回覆、開鎖受理與結果訊息的最外層加上 `"simulated":true`。快照中 `keyless.state` 固定為 `disabled`，`keyless.connected` 反映目前 BLE 連線，`keyless.authenticated` 固定為 `false`。模擬開鎖沿用正式版的鎖具狀態順序，不會改變 Keyless 階段。

### OWNER 規劃

以下均待實作。配對與 Bonding 保存單一擁有者，受保護指令須加密並驗證身分。HID 與 Keyless 依[系統設計](design.md)判定手機離開與返回。

正式版預設不接受新擁有者，首次配對、清除或重設擁有者須經實體授權，手勢待定。改用電腦管理時須處理管理端授權與手機背景搶連。另以實機驗證 HID 與管理服務共用連線、手機背景重連及選用 Battery Service 的相容性。

- 驗證後開放訂閱、實際快照、電池及開鎖，開鎖仍須通過機構檢查。
- `tilt_calibration_start`／`tilt_calibration_stop` 控制傾倒校正，`play_sound` 遵守電源模式與音訊優先權。
- `get_logs`／`sync_time` 查紀錄或校時，`get_config`／`set_config` 讀取或驗證後儲存設定，機構參數限維護時調整。

## 狀態同步

DEV 與 OWNER 設計採訂閱制，bench 使用前述輪詢。DEV／OWNER 由 `ble_security` 逐筆檢查，模式不允許回覆 `mode_restricted`，OWNER 未驗證的受保護操作回覆 `authentication_required`。

`connected`、`encrypted`、`bonded`、`authenticated` 分別表示已連線、連線已加密、已有綁定及擁有者驗證成功。允許測試指令不會改變驗證結果。`pairing_required` 表示使用受保護功能是否需要配對。

- **請求與結果**用 `id` 配對。`accepted` 僅代表已受理，完成或失敗時另發 `type: "event"` 訊息，以 `request_id` 對應原始請求。
- **完整快照**的 `rev` 與 `data` 必須來自同一次讀取。先訂閱再查詢，避免遺漏期間的變更。同一次連線內，較舊的快照不得覆蓋較新的狀態。
- **增量通知**使用 `type: "state"`。狀態變更時遞增 `rev`，只傳變更欄位。客戶端逐層合併巢狀欄位，保留未出現的值。版本跳號時重新取得快照。
- **斷線**時清除該連線的訂閱、分包緩衝、待送回覆與驗證狀態，保留正式版的擁有者綁定。網頁標示資料已過期。每次重連都重新啟用 TX Notify 並查詢 `get_info`。開發版可直接重新訂閱並取得快照，正式版先完成擁有者驗證。正常待機不需高頻輪詢。
- **傾倒校正（規劃）**期間即使讀值不變也週期傳送 `{"type":"event","event":"tilt_state","value":0}`，0 表示未傾倒，1 表示傾倒。

## 管理網頁與參數

入口為 [web/index.html](../web/index.html)，樣式在 `web/css/`，連線、協定與介面分別在 `web/js/` 的 `ble.js`、`protocol.js`、`app.js`。

在根目錄執行 `python -m http.server 8765 --bind 127.0.0.1 --directory web`，同機開啟[管理頁](http://127.0.0.1:8765/)。手機使用 HTTPS 與支援 Web Bluetooth 的瀏覽器。

- **離線預覽**由 `preview.js` 模擬，不存取藍牙，可用「模擬上鎖」重設。
- **連接裝置**選 `BK_ESP`，依 `get_info` 顯示模式、連線與驗證狀態。斷線或模式未知時停用控制。bench 操作見[測試步驟](demo.md)。
- **DEV** 常駐「開發模式・模擬資料」，自動訂閱並取得快照。「模擬開鎖」使版本從 1 增至 5，重連後重設。可測 Ping 或送 `{"cmd":"get_battery"}`，終端補上 `id` 和 LF。
- **OWNER 規劃**驗證後啟用受保護操作。首頁顯示 Keyless、開鎖進度、電量、電壓與電源模式，除錯區顯示接點、馬達、伺服供電、擴大器、觸控、傾倒與錯誤。

設定鍵為草案，門檻待實測。建置模式不可調整。

| 類別 | 建議設定鍵 |
| --- | --- |
| 減速馬達與接點 | `motor_timeout_ms`、`limit_debounce_ms` |
| SG90 | `servo_lock_angle`、`servo_unlock_angle`、`servo_move_time_ms` |
| 按鈕 | `button_debounce_ms`、`button_hold_ms`、`double_click_ms`、`short_horn_ms` |
| 音效與警報 | `audio_volume`、`tilt_alarm_duration_ms` |
| 電池 | `battery_calibration`、`battery_low_mv`、`battery_critical_mv`、`battery_emergency_mv` |
| Keyless | `ble_rssi_threshold`、`ble_leave_delay_sec`，靠近與離開需保留回差 |

## 通訊範例與測試

### 開發版連線範例

連線後先啟用 TX Notify，再透過 RX 送出指令。下例依序測試連線、查詢模式、模擬開鎖及拒絕受限操作。未訂閱狀態時仍回覆請求與動作結果。

```jsonl
{"id":1,"cmd":"ping"}
{"id":1,"ok":true,"data":{"pong":true}}
{"id":2,"cmd":"get_info"}
{"id":2,"ok":true,"data":{"firmware_version":"0.1.0-dev","ble":{"security_mode":"development","pairing_required":false,"connected":true,"encrypted":false,"bonded":false,"authenticated":false,"max_connections":1}}}
{"id":3,"cmd":"unlock"}
{"id":3,"ok":true,"status":"accepted","simulated":true}
{"type":"event","event":"unlock_completed","request_id":3,"source":"ble","simulated":true}
{"id":4,"cmd":"get_logs"}
{"id":4,"ok":false,"error":"mode_restricted"}
```

### 正式版開鎖範例（規劃）

下例示範手機仍在附近時，擁有者透過 BLE 手動開鎖。每行為一則獨立訊息。電壓與百分比僅供示意，不可用於電池校正。

```jsonl
{"id":1,"cmd":"subscribe","topic":"state"}
{"id":1,"ok":true}
{"id":2,"cmd":"get_state"}
{"id":2,"ok":true,"rev":41,"data":{"lock":{"state":"locked","position":"closed","limit_open":false,"limit_closed":true,"motor_running":false,"servo_powered":false},"keyless":{"state":"wait_leave","connected":true,"authenticated":true},"battery":{"voltage_mv":7840,"percent":76,"state":"normal"},"power":{"mode":"locked"},"tilt":{"active":false,"calibrating":false},"alarm":{"active":false},"audio":{"playing":false,"amplifier":false},"touch":{"active":false},"button":{"pressed":false},"errors":[],"uptime_ms":1864000}}
{"id":3,"cmd":"unlock"}
{"id":3,"ok":true,"status":"accepted"}
{"type":"state","rev":42,"data":{"lock":{"state":"disengaging","position":"closed","servo_powered":true},"keyless":{"state":"unlocking"},"power":{"mode":"active"}}}
{"type":"state","rev":43,"data":{"lock":{"state":"unlocking","motor_running":true,"servo_powered":false}}}
{"type":"state","rev":44,"data":{"lock":{"position":"between","limit_closed":false}}}
{"type":"state","rev":45,"data":{"lock":{"state":"unlocked","position":"open","limit_open":true,"motor_running":false},"keyless":{"state":"unlocked"}}}
{"type":"event","event":"unlock_completed","request_id":3,"source":"ble"}
```

在 `rev=43` 時，`limit_closed` 仍為 `true`，直到 `rev=44` 才改為 `false`。管理頁應依裝置回報顯示進度，收到受理回覆時仍須等待動作結果。

### 連線與權限測試案例

在安裝 Bleak 的電腦上，先關閉其他 BLE 客戶端與本裝置的連線，再於專案根目錄執行 `python test/ble/dev_smoke.py <BLE位址>`。位址取自 115200 baud 開機紀錄的 `Bluetooth MAC`。此[實機測試](../test/ble/dev_smoke.py)會核對名稱、服務與開發模式，先在模擬開鎖中途斷線，再重連並驗證完整流程。跨設備互斥仍需兩台不同裝置測試。

| 情境 | 預期結果 |
| --- | --- |
| 開發版以手機連線，電腦同時嘗試連線 | 手機不需配對即可訂閱，電腦無法占用第二條連線 |
| 手機在模擬開鎖途中斷線，電腦接著連線並沿用相同請求 ID | 電腦可免配對操作，初始快照顯示模擬閉鎖，不繼承手機的訂閱、殘留分包或開鎖結果 |
| 開發版執行 `unlock` 後查詢私有紀錄 | 開鎖訊息標為模擬，馬達與伺服均無輸出，`get_logs` 遭拒 |
| 正式版已連線但尚未驗證擁有者 | `get_info` 可用，`unlock` 與狀態訂閱遭拒，無自動開鎖 |
