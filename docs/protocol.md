# BK_ESP｜BLE 與管理網頁

[開發指南](../AGENTS.md) · [系統設計](design.md) · [硬體](hardware.md) · [目前狀態](status.md)

目前版本為 `feature-debug-1`，廣播名稱為 `BK_ESP`，最多接受兩條 BLE 連線；HID 與 NUS 是同一 GATT 伺服器的不同服務，可共用一條實體連線，同一時間僅一條連線可使用 NUS 管理資料流。管理連線使用單一 BLE Bond 擁有者；首次配對使用 Just Works，沒有 MITM 防護。

## GATT 與 JSON Lines

廣播名稱為 `BK_ESP`。Web Bluetooth 與一般 BLE 客戶端共用 Nordic UART Service（NUS）格式，方向以 ESP32 為準。

| 項目 | UUID | 操作 |
| --- | --- | --- |
| Service | `6e400001-b5a3-f393-e0a9-e50e24dcca9e` | 連線後尋找此服務 |
| RX | `6e400002-b5a3-f393-e0a9-e50e24dcca9e` | Write 或 Write Without Response |
| TX | `6e400003-b5a3-f393-e0a9-e50e24dcca9e` | Notify，先啟用通知才能寫入 RX |

- NUS 管理指令與通知只在擁有者的加密連線上處理；韌體只接受已綁定 peer identity。未綁定或非擁有者不可使用管理指令。
- 擁有者設定服務：Service `6e400101-b5a3-f393-e0a9-e50e24dcca9e`、Status `6e400102-b5a3-f393-e0a9-e50e24dcca9e`（讀取 4 bytes：已綁定、目前 peer 為擁有者、已加密、配對等待中）、Action `6e400103-b5a3-f393-e0a9-e50e24dcca9e`（寫入 `0x01` 綁定、`0x02` 取消綁定）。綁定要求 BLE 配對完成並保存 Bond；擁有者位址與 Bond 保存於 NVS。
- 首次成功綁定者成為唯一擁有者；首次註冊沒有實體確認，附近設備可能搶先綁定。取消綁定會清除 ESP32 端擁有者 Bond 並停用 Keyless，也會中斷連線。手機作業系統可能保留舊 Bond；同一手機重新綁定前，先在系統藍牙設定中移除 `BK_ESP`，再由管理頁重新配對。解除或遺失 Bond 後的其他實體復原流程尚未實作。
- 實體復原按鈕配置在 D17，內部上拉，按下接地並經 40 ms 消抖。按下時清除 ESP32 端 owner identity、BLE Bond 與 Keyless 設定，並中斷目前 BLE 連線；若正等待初次配對則取消該連線。若沒有 owner 或待配對狀態則不改變綁定資料。手機端 Bond 不會由 ESP32 清除，重新配對前須在手機系統藍牙設定移除 `BK_ESP`。D17 不可再接 L9110S A 通道。
- 廣播包含 HID Service `0x1812`、Generic HID 外觀及 NUS 服務 UUID；`BK_ESP` 完整名稱放在 scan response。Web Bluetooth 以 NUS 服務 UUID 篩選，不依賴 scan response 的名稱篩選。HOGP 提供 Consumer Control Report Map、HID Information、Protocol Mode、Control Point 與一個輸入報告。報告目前沒有連結 D4，僅供手機系統辨識 HID profile 並管理連線；OS 背景自動重連需依目標手機實測，不能保證。
- HID 與 NUS 可在同一 GATT 連線上存取；手機作業系統與瀏覽器是否共用已建立的連線，依平台而異。管理頁每次連線都使用 Web Bluetooth `requestDevice()` 顯示掃描選擇器，即使此網頁來源先前已授權 `BK_ESP`；掃描結果須包含可連線裝置。已綁定 owner 連線時，只要仍有可用名額，韌體會繼續廣播，供需要另建連線的平台使用；最多兩條，第三條會被拒絕。未綁定期間只接受一條連線，避免另一個對端加入首次配對流程。
- Keyless 共用已綁定 owner BLE 連線狀態，不區分 HID 或 NUS 管理用途。NUS 指令及通知仍只允許 owner 加密連線；未綁定時可建立 BLE 連線，但不會因此獲得管理權或觸發 Keyless。
- UTF-8 JSON Lines，每則訊息結尾送出實際的 LF（`0x0A`）。接收端支援跨包重組與同包多行。韌體每行最多接收 512 bytes（不含 LF），送出最多 1024 bytes（含 LF）。超長輸入丟棄到下一個 LF。
- 每個請求包含 `id`、`cmd` 與選用的 `topic`，拒絕重複欄位。角度與設定值使用字串。
- `id` 為 1 到 4294967295 的十進位整數。同一 BLE 連線嚴格遞增；管理頁將目前編號保存於瀏覽器本站資料，避免頁面重連或重新載入時重用編號。只有韌體以相同編號明確回覆 `duplicate_id`，且該次 GATT 寫入完成、連線仍有效時，網頁才提高編號重送。通知與寫入完成的先後順序不影響處理。逾時、斷線或寫入失敗均不自動重送。韌體仍接受重複的立即停止指令。
- 網頁逐筆送出請求，每次寫入最多 20 bytes。韌體以協商後的 ATT MTU 減 3 作為通知負載上限。待送緩衝區為 4096 bytes，溢位或連續 100 次送出失敗時中斷連線，避免繼續傳送不完整的資料。

## 指令

| 指令 | 用途與 topic |
| --- | --- |
| ping、get_info | 測試連線、取得版本、BLE 資訊與 close_enabled（此建置是否有關鎖功能） |
| restart | 停止機構並於回覆後重新啟動 ESP32 |
| demo_state、demo_stop | 查詢狀態並刷新心跳、立即停止 PWM |
| demo_servo | 校正試轉，角度字串為 45–135 |
| set_touch | 如 1_20_10，表示啟用、降幅 20%、亮燈 10 秒。範圍 5–75%、1–60 秒 |
| set_latch | 如 1_88_103，表示啟用、卡入 88°、退出 103°。兩個角度各為 45–135° |
| set_travel_timeout | topic 為 500–10000 的整數毫秒，設定 N20 鎖芯行程逾時；預設 2000 ms，保存於 NVS |
| set_startup_behavior | topic 為 0（開機預設開鎖）或 1（開機預設關閉），設定保存於 NVS；預設為 1 |
| set_keyless | topic 為 0 或 1，停用或啟用擁有者離開後返回自動開鎖；設定保存於 NVS |
| set_auto_lock | topic 為 0 或 1，停用或啟用半小時無任何 BLE 連線後自動上鎖；設定保存於 NVS |
| log_list | topic 為從最新紀錄起算的十進位 offset；每次回傳最多 4 筆及 enabled、count、dropped、write_failed、latest_seq 狀態 |
| log_enable | topic 為 0 或 1，停用或啟用紀錄，設定保存於 NVS |
| log_clear | 無 topic，刪除 LittleFS 中全部 log 檔案與待寫入紀錄 |

鎖芯控制及功能設定指令的成功回覆與 `demo_state` 均傳回 `touch_cfg`、`latch_cfg`（上述順序的整數陣列）、`travel_timeout`（毫秒）及 `startup_behavior`（0 為開機預設開鎖，1 為開機預設關閉）。另含 `touch_raw`、`baseline`、`touch_active`、`warning_led`。參數越界回覆 `invalid_config`，PWM 輸出中回覆 `stop_pwm_first`，儲存失敗回覆 `storage_error`，停用卡榫校正時試轉回覆 `latch_disabled`。

送出 `{"id":3,"cmd":"demo_servo","topic":"90"}`，角度格式或範圍錯誤回覆 `invalid_angle`。兩端須穩定放開至少 20 ms 且無故障（`check_limits`）。保持期間可直接換角。

D27 原始計數讀取失敗時回傳 null。

狀態回應 data 包含 angle（最後指令角度，初始 0）、pwm（持續輸出請求）、limit_open、limit_closed、tilt（D33 低有效開關的即時傾倒狀態）、fault。demo_servo 和 demo_state 會刷新 1200 ms 心跳。持續保持至停止、斷線、心跳逾時或端點異常，後兩者保留故障至重啟。沒有角度或電源回授，不表示已到位。操作見[校正步驟](demo.md#sg90-卡榫校正)。

## 管理網頁與參數

入口為 [web/index.html](../web/index.html)，樣式在 `web/css/`，連線、協定與介面分別在 `web/js/` 的 `ble.js`、`protocol.js`、`app.js`。

在根目錄執行 `python -m http.server 8765 --bind 127.0.0.1 --directory web`，同機開啟[管理頁](http://127.0.0.1:8765/)。手機使用 HTTPS 與支援 Web Bluetooth 的瀏覽器。每次按「掃描並連接」直接呼叫 `requestDevice()`，不查詢舊授權。掃描選單由瀏覽器提供，裝置須出現在可連線掃描結果中。

GitHub Pages 發布時用提交 SHA 更新入口與各 JavaScript 模組的版本參數。若手機仍顯示「連接裝置」，請重新載入新版頁面。連線失敗時記下完整提示，區分掃描選取、建立 GATT、讀取擁有者服務、驗證、啟用通知與讀取裝置資訊等階段。選取裝置後找不到服務會顯示所在階段及瀏覽器錯誤。

- **硬體資訊**以 `demo_state` 顯示機構狀態、兩端接點、SG90 指令角度與 PWM、觸碰、警示燈、D33 傾倒偵測及故障原因。故障優先於校正與端點摘要，兩端放開時位置未知。各功能頁共用此區，斷線時清除讀值。下方列出開發板配置、裝置名稱、韌體版本與 BLE 加密狀態。
- **重新啟動**可由硬體資訊區的「重新啟動」按鈕送出 `restart` 指令；裝置先停止機構，再於回覆後重新啟動。
- **藍芽**頁可綁定目前 BLE 對端或取消綁定，並切換 Keyless。已上鎖後，擁有者連線中斷滿 10 秒才確認離開；同一擁有者重新連線後才提出開鎖請求。重啟後先等待觀察到擁有者，再重新判斷離開／返回。判定以連線狀態為準，非距離量測；Web Bluetooth 背景運作與自動重連不保證。
  - 藍芽頁另可啟用「半小時沒有 BLE 連線時自動鎖車」。裝置連續無任何 BLE 連線 30 分鐘且處於開鎖或待命狀態時提出本機上鎖請求；任何 BLE 連線或重啟後重新開始計時，不因斷線、重啟或電壓回升直接上鎖。
- **鎖芯控制**在收到裝置狀態後可直接送出開鎖、關鎖、停止，並可設定 500–10000 ms 的馬達行程逾時（預設 2000 ms）；逾時設定保存於 NVS。網頁顯示裝置的關鎖能力及實際回覆；舊版未提供 close_enabled 時標示為未回報。
- **功能選單**可切換電容感測與警示、卡榫角度設定、鎖芯控制、喇叭控制、電池電量、Log 系統及藍芽。Log 頁可切換紀錄、清除所有舊紀錄，並選擇每頁查看 10、30、50 或 100 筆（預設 30）；網頁以每段最多 4 筆的 BLE 回覆連續讀取並合併，預設從最新紀錄開始。較舊／較新按鈕依所選筆數翻頁。PWM 或機構動作期間不可操作儲存功能。離線時可查看各頁，連線後才能儲存或試轉。參數與實機操作見[驗收步驟](demo.md#兩項功能設定版驗收)。

## 隔離測試台擴充

- 工作室操作時，使用者自行確認車輛停妥，直接按「開鎖」或「關鎖」。兩者都免重複確認；關鎖無須先設定電量。喇叭控制頁選取音檔，電池電量頁校準 D34。網頁遠端操作須使用已綁定擁有者的加密 BLE 連線；本機 D4 仍可離線使用。傳送 demo_state 會刷新 1200 ms 心跳。
- 測試台須先拆離車輪，確認方向、角度、電源與行程。馬達行程預設啟用。開鎖可直接操作。兩種來源都不需要電池校準或設定保留電壓。預設建置直接提供關鎖，get_info 回報 close_enabled 為 true。N20 行程逾時預設 2000 ms，可設 500–10000 ms；逾時時立即停止驅動並將位置設為未知。端點停機後複查 30 ms，SG90 命令維持 400 ms。這些均為測試值。
- bench_close 與 bench_unlock 分別直接請求關鎖、開鎖。管理頁可選擇開機預設開鎖或關閉（預設關閉），設定保存於 NVS。韌體開機後端點穩定時依設定執行；關閉時已在閉鎖端保留卡榫並進入既有卡入流程，位於開鎖端或兩端放開時先退出卡榫再尋找閉鎖端。逾時、端點矛盾或低電不得自動重試。D4 雙擊在開鎖端提出關鎖請求；尚未確認上鎖而位於閉鎖端或位置未知時提出開鎖請求。已上鎖時 D4 僅控制喇叭：單擊短鳴、長按持續鳴笛、雙擊靜音，不會由 D4 開鎖。所有鎖具請求共用機械互鎖、端點及行程時限。關鎖會分別回報 mechanism_fault、stop_pwm_first、already_locked、mechanism_busy、limit_unstable、stale_limit、at_closed_limit 或 check_limits。兩端穩定放開時，開鎖與關鎖命令都先退出卡榫，再向指定端點尋位。若電池讀值有效且電量不高於可設定低電門檻（預設 20%），或電壓已達選配的保留電壓，會回覆 reserve_required。未校準時略過電量判斷。BLE 動作在斷線或心跳逾時停機，本機動作可離線完成。demo_stop 可停止任一來源的動作。
- phase 回報 idle、unknown、closed、unlocked、closing、check_closed、engage、locked、release、release_to_close、opening、check_open。unlocked 表示待命時開鎖端已穩定，行程觸發目標端點後經 30 ms 停機等待，按鈕可回彈。closed 表示閉鎖端穩定觸發，卡榫狀態未確認。閉鎖端單獨觸發後，卡榫未執行、正在執行或已完成分別對應 closed、engage、locked；手動觸底由韌體自動執行既有卡入角度，無須再發 bench_close。
- 端點觸底與放開分開處理。任何時刻確認 D32 或 D23 觸底時更新對應位置，按鈕彈開後狀態保持為 unlocked 或 closed；僅實際端點矛盾、故障或機構動作逾時依既定規則處理。
- `audio_list` 回傳 LittleFS 音檔清單，以及 `speaker`、`tilt` 目前選用的檔名（不含 `.pcm`）。管理頁將選取的音檔轉成 8 kHz、有號 8 位元單聲道 PCM；檔案大小依 LittleFS 即時可用空間決定，韌體會保留 40 KiB（32 KiB 給 log，另留 8 KiB 餘量）。管理頁來源檔案上限為 2 MB。名稱為 1–20 個小寫英數字或底線，最多保存 16 個檔案。
- `audio_begin` 的 topic 為 `檔名_樣本數`，`audio_chunk` 每次最多傳 192 個樣本的小寫十六進位字串。韌體分段寫入 LittleFS，播放時亦分段讀取，不將整段音檔載入 RAM。完整收取後以 `/littlefs/檔名.pcm` 保存；傳輸中斷不會取代既有檔案。空間不足回覆 `insufficient_space`。已存在檔案需先刪除才能重新上傳。內建 `ding.pcm` 不可刪除或覆寫。
- `audio_delete` 的 topic 為不含副檔名的檔名；目前供喇叭或警報使用的音檔不可刪除。`audio_select` 的 topic 為 `1_檔名`（喇叭）或 `2_檔名`（傾倒警報）。用途設定保存於 NVS，重啟後仍生效。D4 長按循環播放喇叭音檔至放開，短按播放短鳴，雙擊靜音。完成卡入後 D33 低電位持續 50 ms 才鳴響，恢復後停止，每次最多 10 秒。`set_volume` 與 `set_tilt_volume` 的 topic 均為 0–100，分別設定喇叭與傾倒警報音量；狀態中的 `volume`、`tilt_volume` 回報兩者目前值。`audio_preview` 的 topic 為 `speaker_檔名` 或 `tilt_檔名`，單次播放管理頁目前選取的音檔，不會改變已套用設定；已有音訊播放、音量為零或電量保護靜音時回覆 `audio_busy` 或 `audio_muted`。
- log 檔案以 8 個輪替檔保存，最多 640 筆；每筆含序號、`uptime_ms`、事件碼、值及電池 mV。涵蓋 D32／D23 端點、N20／SG90／D16 輸出、D4 手勢、D27／D33 狀態、D13 輸出、音訊、BLE、電量與機構流程。`log_list` 每次回傳最新優先的 4 筆、保留數、佇列滿載略過數、寫入失敗數及最新序號 `latest_seq`。網頁以 offset 分段讀取並合併成選定的 10／30／50／100 筆；`latest_seq` 用來在分段讀取期間有新紀錄時校正 offset，避免重複或跳過。`log_enable` 的啟用狀態保存於 NVS，預設停用；LittleFS 空間不足時拒絕啟用；`log_clear` 會清除所有 log 檔與 RAM 佇列，不改變啟用設定。佇列最多 32 筆，滿載略過新事件；待寫入紀錄於機構待命時批次落盤。音檔上傳保留 32 KiB 給 log，另保留 8 KiB 檔案系統空間。
- set_battery 接受 電表mV_空電mV_滿電mV，將當前 ADC 平均值換算為端電壓，再依兩端點線性估計百分比。adc、mv、pct 分別為原始計數、毫伏、估算電量，無有效估算時 mv=0、pct=-1。以電表在不同電壓交叉核對誤差。設定與音量保存於 NVS。
- `set_battery_threshold` 的 topic 為 0–100 的整數百分比，設定低電門檻，預設 20%。狀態以 `battery_threshold` 回報目前值，設定保存於 NVS。有效電量達門檻時拒絕關鎖；已上鎖且低電狀態連續 10 秒會請求開鎖；音效與試播也在此門檻靜音。未校準或讀值無效時不觸發低電保護。
- `set_power_mode` 的 topic 為 0（一般）或 1（Modem Sleep），`demo_state.power_mode` 回報使用者選擇，`power_policy_active` 表示目前是否實際套用省電策略。一般模式為 160 MHz、1 ms 控制輪詢及 500 ms 電池取樣；Modem 模式保留 BLE 廣播與連線，使用 Bluetooth Modem Sleep、80–160 MHz CPU 動態調頻、閒置 10 ms 控制輪詢及 5 秒電池取樣。機構動作時輪詢恢復 1 ms 並鎖定最高 CPU 頻率；BLE 連線期間省電策略暫停，斷線後恢復選擇模式。觸控基準於未觸碰時持續緩慢追蹤；此韌體不進入 Light Sleep，觸控與傾倒以輪詢偵測。
