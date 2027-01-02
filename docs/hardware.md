# BK_ESP｜硬體與接線

[開發指南](../AGENTS.md) · [系統設計](design.md) · [通訊協定](protocol.md) · [目前狀態](status.md)

## 硬體架構與供電

ESP32 DevKit V1 以 L9110S 驅動 N20，以 PWM 控制 SG90，以 I²S 送音訊至 MAX98357A。先斷電再改線，各路共地。動力使用可立即切斷的外部穩壓限流電源。版本與驗證進度見[目前狀態](status.md)。

接線、校正與首次核對馬達方向時，使用已隔離車輪的測試台。日常使用依[工作室原型操作](design.md#工作室原型操作)。 SG90 校正須拔除 N20 驅動板供電。只測音效時兩路動力均斷電。操作見 [BLE 測試](demo.md)。

## GPIO 分配總表

D 編號對應 GPIO 編號，依板上絲印及 [board_pins.h](../components/board/include/board_pins.h) 核對。規劃與預留腳位未啟用。

| GPIO | 接線對象 | 訊號或限制 |
| --- | --- | --- |
| D4 | 鳴笛與開關鎖共用按鈕 | 內部上拉，低有效 |
| D13 | 警示 LED 的 NPN 開關 | 經基極限流電阻，初始低，高亮 |
| D14 | SG90 訊號 | feature-debug 輸出 PWM，不供電 |
| D16／RX2 | 共用動力開關 EN | 3.3 V 相容，預設空接 |
| D17／TX2 | 擁有者清除按鈕 | 內部上拉，按鈕另一端接 GND；按下清除 ESP32 儲存的 owner 與 BLE Bond。L9110S A 通道不得再接 D17，維持未使用 |
| D18 | MAX98357A SD／SD_MODE | 選接，低關閉、高啟用，先核對上拉電壓 |
| D19 | L9110S B IN3 | 高往開鎖端 D32 |
| D21 | L9110S B IN4 | 高往閉鎖端 D23 |
| D22 | MAX98357A DIN | I²S 資料，左右時槽相同 |
| D23 | 閉鎖端按鈕 | 內部上拉，低有效，不作車速輸入 |
| D25 | MAX98357A LRC／LRCLK／WS | 左右聲道時鐘 |
| D26 | MAX98357A BCLK | 位元時鐘 |
| D27 | 電容觸控片 | TOUCH7，feature-debug 讀取原始計數 |
| D32 | 開鎖端按鈕 | 內部上拉，低有效 |
| D33 | 傾倒開關 | 內部上拉，低有效 |
| D34 | 電池分壓量測 | ADC1_CH6，僅輸入，禁止直接接電池 |
| D35、VP／36、VN／39 | 未分配 | 僅輸入，無內部上拉 |

## 各模組接線

### N20 與 L9110S

N20（5 V、1:100）接 B 通道兩個馬達輸出，帶動環形齒條。VCC 接穩壓 5 V，有總開關時接開關後端，避免常供電旁路。A 通道保留。表中方向為韌體預期，須先空載確認。

### SG90

180° 伺服使用符合實物規格的外部穩壓電源，訊號接 D14，不接 L9110S。停止 PWM 不保證斷電。校正範圍及操作見[卡榫校正](demo.md#sg90-卡榫校正)。

### 端點與感測器

兩顆獨立常開按鈕各接對應 GPIO 與 GND。上電前排除短接，分別測試按下、放開及馬達運轉時的雜訊。D17 擁有者清除按鈕按下並經 40 ms 消抖後，清除 ESP32 端 owner／Bond、停用 Keyless 並中斷 BLE；手機系統可能保留舊 Bond，重新配對前需在手機藍牙設定移除 `BK_ESP`。D17 按鈕不得與 L9110S A 通道同時連接。D4、D33 也接地觸發。D33 無法確認車輛停妥。

### 音訊與警示燈

MAX98357A 的 VIN 接穩壓 5 V，GAIN 懸空時預設 9 dB，音量由軟體調整。SD_MODE 兼作聲道選擇，接 D18 前確認上拉電壓與 ESP32 相容，未接時韌體無法關閉擴大器。警示燈由 D13 經 NPN 開關控制。

喇叭兩端分別接擴大器的 SPK+、SPK−。這兩端是橋接輸出，均不可接地。參考 [MAX98357A 模組接線說明](https://learn.adafruit.com/adafruit-max98357-i2s-class-d-mono-amp/pinouts)。

### D16 馬達總電源開關

D16 共用控制 N20 驅動板與 SG90 的供電。D16 只送控制訊號，禁止直接供應馬達電流或接到 5 V。總開關不切斷 ESP32、端點、警示燈或擴大器供電。

外部開關尚未選定。可評估具備足夠啟動與堵轉電流容量的高側負載開關。先確認模組可用 GPIO16、控制端極性與電壓、上電穩定時間、壓降及訊號回灌。開關應有硬體預設關閉偏壓，避免 ESP32 重設或未初始化時意外送電。兩個負載共用開關時，任一動作都會使兩路上電，無 PWM 不代表 SG90 已斷電。

在 [platformio.ini](../platformio.ini) 的`[env:feature-debug]` → `build_flags` 下選擇設定，重新建置對應版本。此設定只用於已隔離車輪風險的測試台。

| 外部開關 | 設定 | 待機／動作 |
| --- | --- | --- |
| 尚未確認（預設） | 兩行都保留註解，D16 空接 | 不配置 D16，外部供電由人員控制 |
| 高有效 | 只取消 `-DBK_MOTOR_POWER_ACTIVE_LEVEL=1` 的註解 | LOW／HIGH |
| 低有效 | 只取消 `-DBK_MOTOR_POWER_ACTIVE_LEVEL=0` 的註解 | HIGH／LOW |

首次測試先斷開負載，核對上電、重設、待機、啟動、停止、觸底、逾時及 BLE 斷線時的 D16 電位和開關輸出。程式只保證指令順序，未設定電源穩定延遲，無電源回授。未確認時不要接上負載。

## 電池量測與太陽能充電

系統使用 2S 鋰電池。D34 只能接分壓後的量測訊號，禁止直接接電池。三腳可變電阻的阻值與分壓比待確認，須確保滑動端在任何位置都不會將完整電池電壓送入 ADC。

固定分壓候選方案為電池正極經 100 kΩ 接量測點，量測點以 33 kΩ 與 100 nF 並聯接地。假設電池電壓為 8.4 V，量測點約為 2.08 V，分壓電流約為 63 µA。這是計算範例，實際電路待確認。

規劃以 6 V 太陽能板延長續航。確認電芯規格、太陽能板開路電壓與功率後，再選擇升壓、2S 充電管理與電池保護方案。普通升壓板加保護板不足以完成充電管理。充電電路須獨立於 ESP32 運作，具備適合電芯的恆流恆壓控制、充電終止與溫度保護，並評估輸入功率調節或 MPPT。

## 硬體限制與注意事項

- 上電前核對堵轉電流、限流、驅動板負載能力與重設期間電位。程式只能在初始化後控制輸出。
- GPIO16、GPIO17 不與 UART2 共用。更換帶 PSRAM 的模組時重查這兩腳，使用 JTAG 時檢查 D13、D14 衝突。

## 原廠資料

- ESP32 開發可參考 [GPIO](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/peripherals/gpio.html) 與[睡眠模式](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/system/sleep_modes.html)。
- 音訊電路參考 [MAX98357A 資料表](https://www.analog.com/media/en/technical-documentation/data-sheets/MAX98357A-MAX98357B.pdf)。
- 電源方案可比較 [BQ29209 保護](https://www.ti.com/product/BQ29209)、[BQ25883 充電](https://www.ti.com/product/BQ25883) 與 [BQ25798 太陽能管理](https://www.ti.com/product/BQ25798) 的功能。這些型號僅供比較，尚未指定採購。
