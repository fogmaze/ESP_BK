# BK_ESP｜BLE 與管理網頁

[開發指南](../AGENTS.md) · [系統設計](design.md) · [硬體](hardware.md) · [目前狀態](status.md)

目前版本為 `feature-debug-1`，廣播名稱為 `BK_ESP`，僅接受一條連線。目前 BLE 模式為 bench，尚未驗證擁有者。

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
| ping、get_info | 測試連線、取得版本、BLE 資訊與 close_enabled（此建置是否有關鎖功能） |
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

- **硬體資訊**以 `demo_state` 顯示機構狀態、兩端接點、SG90 指令角度與 PWM、觸碰、警示燈及故障原因。故障優先於校正與端點摘要，兩端放開時位置未知。各功能頁共用此區，斷線時清除讀值。下方列出開發板配置、裝置名稱、韌體版本與 BLE 加密狀態。
- **鎖芯控制**在收到裝置狀態後可直接送出開鎖、關鎖、停止。網頁顯示裝置的關鎖能力及實際回覆；舊版未提供 close_enabled 時標示為未回報。
- **功能選單**可切換電容感測與警示、卡榫角度設定、鎖芯控制、喇叭控制、電池電量。離線時可查看各頁，連線後才能儲存或試轉。PWM 保持期間須先停止才能離開校正頁。參數與實機操作見[驗收步驟](demo.md#兩項功能設定版驗收)。

## 隔離測試台擴充

- 工作室操作時，使用者自行確認車輛停妥，直接按「開鎖」或「關鎖」。兩者都免重複確認；關鎖無須先設定電量。喇叭控制頁選取音檔，電池電量頁校準 D34。所有操作沿用 bench 連線，無擁有者驗證。傳送 demo_state 會刷新 1200 ms 心跳。
- 測試台須先拆離車輪，確認方向、角度、電源與行程。馬達行程預設啟用。開鎖可直接操作。兩種來源都不需要電池校準或設定保留電壓。預設建置直接提供關鎖，get_info 回報 close_enabled 為 true。N20 行程上限 2 秒，端點停機後複查 30 ms，SG90 命令維持 400 ms。這些均為測試值。
- bench_close 與 bench_unlock 分別直接請求關鎖、開鎖。D4 雙擊獨立執行，在開鎖端請求關鎖，在閉鎖端或兩端放開時請求開鎖。兩種來源共用機械互鎖、端點及行程時限。關鎖會分別回報 mechanism_fault、stop_pwm_first、already_locked、mechanism_busy、limit_unstable、stale_limit、at_closed_limit 或 check_limits。兩端穩定放開時，開鎖與關鎖命令都先退出卡榫，再向指定端點尋位。若電池讀值有效且電量不高於 20%，或電壓已達選配的保留電壓，會回覆 reserve_required。未校準時略過電量判斷。BLE 動作在斷線或心跳逾時停機，本機動作可離線完成。demo_stop 可停止任一來源的動作。
- phase 回報 idle、unknown、closed、unlocked、closing、check_closed、engage、locked、release、release_to_close、opening、check_open。unlocked 表示待命時開鎖端已穩定，行程觸發目標端點後經 30 ms 停機等待，按鈕可回彈。closed 表示閉鎖端穩定觸發，卡榫狀態未確認。閉鎖端單獨觸發無法建立 locked。
- audio_begin 的 topic 為 用途_樣本數，用途 1 為喇叭、2 為傾倒警報。每段最多 16000 個有號 8 位元單聲道 PCM 樣本，8 kHz。audio_chunk 每次送最多 192 個樣本的小寫十六進位字串。收滿才替換音檔，中途斷線保留原檔。替換音檔存於 RAM，開機載入內建 ding.pcm。D4 長按循環至放開，短按延遲短鳴，雙擊靜音。完成卡入後 D33 低電位持續 50 ms 才鳴響，恢復後停止，每次最多 10 秒。set_volume 的 topic 為 0–100，volume 回報目前值。
- set_battery 接受 電表mV_空電mV_滿電mV，將當前 ADC 平均值換算為端電壓，再依兩端點線性估計百分比。adc、mv、pct 分別為原始計數、毫伏、估算電量，無有效估算時 mv=0、pct=-1。以電表在不同電壓交叉核對誤差。設定與音量保存於 NVS。
- set_economy 的 topic 為 0 或 1，eco 回報目前模式。啟用後 ADC 取樣從 0.5 秒改為 5 秒，未啟用機構且無校正動作時將控制喚醒間隔從 1 ms 改為 10 ms。音訊閒置時停止 I²S 並關閉 D18。電量至 20% 暫停音效，已鎖定的測試台在閉鎖端成立且有效電池讀值持續符合低電條件 10 秒後執行一次退出與開鎖流程。
