#pragma once
#include <stddef.h>
#include <stdbool.h>
#ifdef ESP_PLATFORM
#include "esp_err.h"
#endif

void demo_start(void);
void demo_disconnect(void);
void demo_set_ble_connection(bool connected);
#ifdef ESP_PLATFORM
void demo_set_ble_stack_ready(void);
void demo_set_owner_presence(bool present);
esp_err_t demo_clear_keyless_on_unbind(void);
bool demo_owner_clear_button_pressed(void);
#endif
const char *demo_request(const char *cmd, const char *topic, char *data, size_t capacity);
