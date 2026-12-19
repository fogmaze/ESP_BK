#include "bk_ble.h"
#include "esp_err.h"
#include "nvs_flash.h"

void app_main(void)
{
    // Keep existing NVS data even if initialization fails.
    ESP_ERROR_CHECK(nvs_flash_init());
    bk_ble_start();
}
