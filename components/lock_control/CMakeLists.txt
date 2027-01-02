idf_component_register(SRCS "lock_control.c" "demo.c" "accessories.c" INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_adc esp_driver_i2s nvs_flash esp_driver_touch_sens board esp_driver_gpio esp_driver_ledc esp_timer esp_pm bt joltwallet__littlefs)
