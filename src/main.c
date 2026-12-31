#include "bk_ble.h"
#include "demo.h"
#include "nvs_flash.h"

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    demo_start();
    bk_ble_start();
}
