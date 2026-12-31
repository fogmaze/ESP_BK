#pragma once
#include <stdbool.h>
#include <stdint.h>
void accessories_start(void);
const char *accessory_command(const char *cmd, const char *topic);
void accessories_disconnect(void);
void sound_select(int slot);
int battery_percent(void);
int battery_mv(void);
int battery_raw(void);
bool economy_enabled(void);
int audio_volume(void);
