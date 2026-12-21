#ifdef BK_BENCH
#include "lock_control.h"

void app_main(void)
{
    lock_control_bench();
}
#else
#include "bk_ble.h"
#include "esp_err.h"
#include "nvs_flash.h"
#ifdef BK_PHYSICAL_DEMO
#include "demo.h"
#endif

void app_main(void)
{
#ifdef BK_PHYSICAL_DEMO
    demo_start();
#endif
    // Keep existing NVS data even if initialization fails.
    ESP_ERROR_CHECK(nvs_flash_init());
    bk_ble_start();
}
#endif
