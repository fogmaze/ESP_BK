idf_component_register(SRCS "ble_uart.c" INCLUDE_DIRS "include"
                       PRIV_REQUIRES bt bk_core esp_timer lock_control nvs_flash)
