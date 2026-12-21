# BK_ESP｜BLE 與管理網頁

[開發指南](../AGENTS.md) · [系統設計](design.md) · [硬體](hardware.md) · [目前狀態](status.md)

本文件記錄開發版的 BLE 介面與正式版規劃。實作範圍見[目前狀態](status.md)。機構動作與 Keyless 階段依[系統設計](design.md)判定。

預設的 [USB 機構測試版](bench.md) 不廣播 BLE。下列指令與連線測試只適用於 BLE 建置，網頁離線預覽仍可獨立使用。USB 測試版由序列埠回報 D32、D23，BLE 模擬接點欄位不代表實體 GPIO。

## 獨立 N20 展示介面

[實體展示版](demo.md) 僅適用脫離車輪的機構，沿用相同的 NUS 傳輸及 JSON Lines 格式。`get_info` 回報 `ble.security_mode=bench`，與 DEV 及 OWNER 分開。僅接受 ping、get_info 及下表指令。除停止外，同一連線請求 ID 須嚴格遞增。舊網頁無法啟動展示動作。

| 指令 | 功能 |
| --- | --- |
| **demo_enable** | n20-demo-3 的 topic 僅接受目視確認的起點 open 或 closed。僅在機構靜止且端點相容時開放 5 分鐘，起點格式錯誤回傳 invalid_origin。 |
| `demo_state` | 查詢並維持連線，網頁在每次回應後等待 180 ms 再查詢。 |
| `demo_forward`、`demo_reverse` | 確認方向後開始一趟，回應不表示已到位。拒絕動作中重入。 |
| `demo_led_on`、`demo_led_off` | n20-demo-2 起，已啟用展示時點亮 D13 十秒或立即關閉。再次開啟會重新計時。 |
| `demo_stop` | 停止驅動、熄燈並撤銷許可。 |

回應 data 包含 `enabled`、`motor`（1、0、-1）、`checking`、`side`、`limit_open`、`limit_closed`、`warning_led`（新版布林輸出狀態）、`fault`。side 為操作員指定起點或最近確認的端點，無法證明卡榫位置。BLE 無配對、身分驗證及鏈路加密。任何連線者均可啟用控制，僅限受控展示。

## 連線與授權

兩種模式共用 NimBLE 的 UART 風格 GATT 服務。**同時只允許一條連線**。連線占用期間不接受第二台設備，斷線後恢復廣播。模式由韌體建置設定決定，客戶端只能查詢。

| 項目 | 開發版 `DEV` | 正式版 `OWNER` |
| --- | --- | --- |
| `ble.security_mode` | `development` | `owner` |
| 客戶端 | 任何相容的手機、電腦或其他 BLE 客戶端，可輪流連線 | 單一授權設備 |
| 配對與 Bonding | 管理服務免配對，不建立或保存綁定 | 透過配對與 Bonding 保存擁有者身分 |
| 控制權限 | 只開放下表列出的測試操作，`authenticated` 維持 `false` | 受保護指令須完成連線加密與擁有者驗證 |
| HID 與 Keyless | 停用，連線及重連不代表擁有者返回 | 提供 HID，依授權手機離開與返回的判斷請求開鎖 |

正式版預設不接受新擁有者，首次配對、清除或重設擁有者須經實體授權，手勢待定。改用電腦管理時須處理管理端授權與手機背景搶連。另以實機驗證 HID 與管理服務共用連線、手機背景重連及選用 Battery Service 的相容性。

## GATT 與 JSON Lines

廣播名稱為 `BK_ESP`。Web Bluetooth 與一般 BLE 客戶端共用 Nordic UART Service（NUS）格式，方向以 ESP32 為準。

| 項目 | UUID | 操作 |
| --- | --- | --- |
| Service | `6e400001-b5a3-f393-e0a9-e50e24dcca9e` | 連線後尋找此服務 |
| RX | `6e400002-b5a3-f393-e0a9-e50e24dcca9e` | Write 或 Write Without Response |
| TX | `6e400003-b5a3-f393-e0a9-e50e24dcca9e` | Notify，先啟用通知才能寫入 RX |

- UTF-8 JSON Lines，每則訊息結尾送出實際的 LF（`0x0A`）。接收端支援跨包重組與同包多行。韌體每行最多接收 512 bytes（不含 LF），送出最多 1024 bytes（含 LF）。超長輸入丟棄到下一個 LF。
- 目前請求為扁平物件，只接受 `id`、`cmd` 與選用的 `topic`。欄位名稱和字串值採未跳脫的小寫英數字與底線，`cmd` 最長 39 字元，`topic` 最長 23 字元。只有 `subscribe` 須帶 `"topic":"state"`。拒絕重複欄位或自行宣告的權限。
- `id` 為 1 到 4294967295 的十進位整數。每次請求使用新編號，同一連線保留最近 16 個編號及開鎖請求編號。重複編號不重做動作，回覆遺失時使用新編號查詢 `get_state`。
- 網頁逐筆送出請求，每次寫入最多 20 bytes。韌體以協商後的 ATT MTU 減 3 作為通知負載上限。待送緩衝區為 4096 bytes，溢位或連續 100 次送出失敗時中斷連線，避免繼續傳送不完整的資料。

## 指令與權限

開發版已實作下表前六個指令。正式版目前只實作 `ping` 與 `get_info`，其餘正式版行為為後續設計。

| 指令 | 開發版 | 正式版 |
| --- | --- | --- |
| `ping` | 測試來回延遲 | 同左，免驗證 |
| `get_info` | 查詢韌體版本、模式與連線資訊 | 同左，免驗證，不揭露擁有者資料 |
| `subscribe`、`get_state` | 訂閱 `topic: "state"` 並取得模擬快照 | 驗證後訂閱與取得實際快照 |
| `get_battery` | 回報模擬電池資料 | 驗證後讀取電壓、估算百分比與電量分級 |
| `unlock` | 執行模擬開鎖流程 | 驗證後請求開鎖，仍須通過機構檢查 |
| `tilt_calibration_start`、`tilt_calibration_stop` | 不開放 | 驗證後開始或結束校正 |
| `play_sound` | 不開放 | 驗證後測試音效，遵守電源模式與音訊優先權 |
| `get_logs`、`sync_time` | 不開放 | 驗證後查詢近期紀錄（如 `limit: 20`）或同步時間 |
| `get_config`、`set_config` | 不開放 | 驗證後讀取設定或驗證參數並儲存，機構參數限維護時調整 |

兩種模式均不提供 `lock` 指令。`ble_security` 在裝置端逐筆檢查權限。模式不允許時回覆 `mode_restricted`，正式版尚未完成驗證時，受保護指令回覆 `authentication_required`。拒絕的請求不產生動作或完成事件。

其他錯誤包括格式不符 `invalid_request`、超長 `line_too_long`、編號重複 `duplicate_id`、指令未知 `unknown_command`、主題錯誤 `invalid_topic`、開鎖中 `busy` 與已開鎖 `already_unlocked`。無法解析請求時 `id` 為 `null`。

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

`connected`、`encrypted`、`bonded`、`authenticated` 分別表示已連線、連線已加密、已有綁定及擁有者驗證成功。允許測試指令不會改變驗證結果。`pairing_required` 表示使用受保護功能是否需要配對。

開發版在模擬快照、狀態增量、電池回覆、開鎖受理與結果訊息的最外層加上 `"simulated":true`。快照中 `keyless.state` 固定為 `disabled`，`keyless.connected` 反映目前 BLE 連線，`keyless.authenticated` 固定為 `false`。模擬開鎖沿用正式版的鎖具狀態順序，不會改變 Keyless 階段。

## 狀態同步

- **請求與結果**用 `id` 配對。`accepted` 僅代表已受理，完成或失敗時另發 `type: "event"` 訊息，以 `request_id` 對應原始請求。
- **完整快照**的 `rev` 與 `data` 必須來自同一次讀取。先訂閱再查詢，避免遺漏期間的變更。同一次連線內，較舊的快照不得覆蓋較新的狀態。
- **增量通知**使用 `type: "state"`。狀態變更時遞增 `rev`，只傳變更欄位。客戶端逐層合併巢狀欄位，保留未出現的值。版本跳號時重新取得快照。
- **斷線**時清除該連線的訂閱、分包緩衝、待送回覆與驗證狀態，保留正式版的擁有者綁定。網頁標示資料已過期。每次重連都重新啟用 TX Notify 並查詢 `get_info`。開發版可直接重新訂閱並取得快照，正式版先完成擁有者驗證。正常待機不需高頻輪詢。
- **傾倒校正**期間即使讀值不變也週期傳送 `{"type":"event","event":"tilt_state","value":0}`，0 表示未傾倒，1 表示傾倒。

### 正式版開鎖範例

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

## 管理網頁與參數

網頁使用 HTML、CSS、JavaScript ES Modules 與 Web Bluetooth。入口為 [web/index.html](../web/index.html)，樣式放在 `web/css/`，連線、協定與介面邏輯分別放在 `web/js/ble.js`、`web/js/protocol.js`、`web/js/app.js`。

在專案根目錄執行 `python -m http.server 8765 --bind 127.0.0.1 --directory web`，用同一台電腦開啟 [管理網頁](http://127.0.0.1:8765/)。手機測試時將 `web/` 部署到 HTTPS 並使用支援 Web Bluetooth 的瀏覽器，也可直接用 BLE 客戶端連線。

1. 選「離線預覽」可用 `preview.js` 在瀏覽器內模擬資料，不存取藍牙。要測試 ESP32，選「連接裝置」並選取 `BK_ESP`。
2. 開發版連線後自動訂閱並取得狀態。選「Ping」量測來回時間，或在通訊終端送出 `{"cmd":"get_battery"}`。網頁自動填入 `id` 與 LF。
3. 選「模擬開鎖」，觀察退出卡榫、啟動馬達、離開閉鎖端及抵達開鎖端。初始版本為 1，完成後為 5。模擬資料不代表實體接腳讀值。離線預覽可用「模擬上鎖」回到起點。原 DEV 版需斷線重連。

首頁依 `get_info` 顯示模式、連線與驗證狀態。開發版常駐「開發模式・模擬資料」提示，按鈕標示「模擬開鎖」。正式版通過驗證後才啟用「開鎖」、紀錄查詢、傾倒校正、音效測試與參數調整。斷線或模式未知時停用控制。

首頁另顯示 Keyless 階段、開鎖進度、電量、電壓及電源模式。除錯區顯示兩端接點、馬達、伺服電源、擴大器、觸控、傾倒與錯誤。可另提供恢復預設功能，建置模式不屬於可調參數。

下列設定鍵為草案，目的是讓維護人員透過 BLE 調校，減少重複燒錄。角度、電壓與時間門檻經實測後再定為正式預設值。

| 類別 | 建議設定鍵 |
| --- | --- |
| 減速馬達與接點 | `motor_timeout_ms`、`limit_debounce_ms` |
| SG90 | `servo_lock_angle`、`servo_unlock_angle`、`servo_move_time_ms` |
| 按鈕 | `button_debounce_ms`、`button_hold_ms`、`double_click_ms`、`short_horn_ms` |
| 音效與警報 | `audio_volume`、`tilt_alarm_duration_ms` |
| 電池 | `battery_calibration`、`battery_low_mv`、`battery_critical_mv`、`battery_emergency_mv` |
| Keyless | `ble_rssi_threshold`、`ble_leave_delay_sec`，靠近與離開需保留回差 |
