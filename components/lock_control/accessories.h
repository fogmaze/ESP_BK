#pragma once
#include <stdbool.h>
#include <stdint.h>

void accessories_start(void);
const char *accessory_command(const char *cmd, const char *topic, char *data, size_t capacity);
void accessories_disconnect(void);
void sound_select(int slot);
int battery_percent(void);
int battery_mv(void);
int battery_raw(void);
int battery_threshold_percent(void);
int accessories_power_mode(void);
void accessories_set_ble_connection(bool connected);
int audio_volume(void);
int audio_tilt_volume(void);
