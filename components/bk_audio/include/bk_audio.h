#pragma once
#include <stdbool.h>

#define BK_AUDIO_FILE "/littlefs/ding.mp3"

void bk_audio_init(void);
const char *bk_audio_play(bool tone);
void bk_audio_stop(void);
bool bk_audio_busy(void);
const char *bk_audio_state(void);
