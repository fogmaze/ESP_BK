#include "esp_littlefs.h"
#include "esp_log.h"
#include <sys/stat.h>

#ifdef BK_BENCH
#include "lock_control.h"
#else
#include "bk_ble.h"
#include "nvs_flash.h"
#ifdef BK_PHYSICAL_DEMO
#include "demo.h"
#include "bk_audio.h"
#endif
#endif

static void mount_audio(void)
{
    const esp_vfs_littlefs_conf_t config = {
        .base_path = "/littlefs",
        .partition_label = "littlefs",
        .read_only = true,
        .format_if_mount_failed = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&config);
    if (err != ESP_OK) {
        ESP_LOGW("audio", "LittleFS unavailable (%s), check uploadfs", esp_err_to_name(err));
        return;
    }

    ESP_LOGI("audio", "LittleFS mounted at /littlefs");
    struct stat info;
    if (stat("/littlefs/ding.mp3", &info) == 0) {
        ESP_LOGI("audio", "ding.mp3 (%ld bytes)", (long)info.st_size);
    }
}

void app_main(void)
{
#ifndef BK_BENCH
    ESP_ERROR_CHECK(nvs_flash_init());
#endif
#ifdef BK_BENCH
    lock_control_bench_init();
#elif defined(BK_PHYSICAL_DEMO)
    demo_start();
    bk_audio_init();
#endif
    mount_audio();
#ifdef BK_BENCH
    lock_control_bench();
#else
    // Keep existing NVS data even if initialization fails.
    bk_ble_start();
#endif
}
