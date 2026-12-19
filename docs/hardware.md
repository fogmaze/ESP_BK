# BK_ESP｜硬體與接線

[開發指南](../AGENTS.md) · [系統設計](design.md) · [通訊協定](protocol.md) · [目前狀態](status.md)

## 硬體與 GPIO

下表以 ESP32 為基準。實作時將接腳集中定義於 `components/board/include/board_pins.h`，其他模組引用具名常數。接腳分配已確定，實際接線與電氣特性仍須逐項驗證。

| GPIO | 板上標示 | 用途 | 方向與電位 |
| ---: | --- | --- | --- |
| 4 | D4 | 喇叭與上鎖共用按鈕 | 數位輸入，內部上拉，低有效 |
| 27 | D27 | 電容觸控 | 觸控輸入，TOUCH7 |
| 13 | D13 | 外部 LED 警示標語，經 NPN 開關驅動 | 數位輸出，初始化為 LOW，HIGH 點亮 |
| 33 | D33 | 傾倒開關 | 數位輸入，內部上拉，低有效 |
| 32 | D32 | 開鎖端接點 | 數位輸入，內部上拉，低有效 |
| 23 | D23 | 閉鎖端接點 | 數位輸入，內部上拉，低有效 |
| 19 | D19 | L9110S B IN3 | 數位輸出，控制減速馬達方向 |
| 21 | D21 | L9110S B IN4 | 數位輸出，控制減速馬達方向 |
| 14 | D14 | SG90 控制訊號 | LEDC PWM 輸出 |
| 16 | RX2 | L9110S A IN1 | 數位輸出，規劃控制 SG90 供電，接法待驗證 |
| 17 | TX2 | L9110S A IN2 | 數位輸出，與 IN1 配合使用 |
| 26 | D26 | MAX98357A BCLK | I²S 位元時鐘輸出 |
| 25 | D25 | MAX98357A LRC | I²S 左右聲道時鐘輸出 |
| 22 | D22 | MAX98357A DIN | I²S 資料輸出 |
| 18 | D18 | MAX98357A SD_MODE | 數位輸出，LOW 關閉擴大器 |
| 34 | D34 | 2S 電池分壓量測 | ADC1_CH6，僅輸入 |

### 接線與資源限制

- **兩端接點**須互相絕緣。建議將移動鎖芯的導線接 GND，兩個固定接點分別接 D32 與 D23，使用 `GPIO_PULLUP_ENABLE`，預設不加外部上拉。裝機前確認兩端可獨立判讀，檢查彈跳、氧化、斷線與馬達雜訊。
- **L9110S 驅動板**使用 5 V 供電，B 通道負責驅動減速馬達。A 通道切換 SG90 電源的接法待驗證，先確認紅黑線接法、極性、共地、壓降與啟動電流，並檢查上電、重設及斷電時的輸出與 PWM 回灌。另一候選方案為 D16 控制共地的 5 V 高側負載開關，定案前保留 D17。
- **擴大器**規劃使用穩壓 5 V 並共地。MAX98357A 的 GAIN 懸空，預設增益 9 dB，音量由軟體調整。SD_MODE 兼具聲道選擇功能，接 D18 前先確認模組上拉電壓與 ESP32 相容。
- **D23** 專用於閉鎖端，不作車速輸入。GPIO16、GPIO17 不與 UART2 共用。更換帶 PSRAM 的模組時重查這兩腳，使用 JTAG 時檢查 D13、D14 衝突。D35、VP/GPIO36、VN/GPIO39 尚未分配，僅能輸入且無內部上拉。

## 電池量測與太陽能充電

系統使用 2S 鋰電池。D34 只能接分壓後的量測訊號，禁止直接接電池。三腳可變電阻的阻值與分壓比待確認，須確保滑動端在任何位置都不會將完整電池電壓送入 ADC。

固定分壓候選方案為電池正極經 100 kΩ 接量測點，量測點以 33 kΩ 與 100 nF 並聯接地。假設電池電壓為 8.4 V，量測點約為 2.08 V，分壓電流約為 63 µA。這是計算範例，實際電路待確認。

規劃以 6 V 太陽能板延長續航。確認電芯規格、太陽能板開路電壓與功率後，再選擇升壓、2S 充電管理與電池保護方案。普通升壓板加保護板不足以完成充電管理。充電電路須獨立於 ESP32 運作，具備適合電芯的恆流恆壓控制、充電終止與溫度保護，並評估輸入功率調節或 MPPT。

## 原廠資料

- ESP32 開發可參考 [GPIO](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/peripherals/gpio.html) 與[睡眠模式](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/system/sleep_modes.html)。
- 音訊電路參考 [MAX98357A 資料表](https://www.analog.com/media/en/technical-documentation/data-sheets/MAX98357A-MAX98357B.pdf)。
- 電源方案可比較 [BQ29209 保護](https://www.ti.com/product/BQ29209)、[BQ25883 充電](https://www.ti.com/product/BQ25883) 與 [BQ25798 太陽能管理](https://www.ti.com/product/BQ25798) 的功能。這些型號僅供比較，尚未指定採購。
