idf_component_register(SRCS "lock_control.c" "demo.c" INCLUDE_DIRS "include"
    PRIV_REQUIRES nvs_flash esp_driver_touch_sens board esp_driver_gpio esp_driver_ledc esp_timer)
