#pragma once
#include <stdint.h>

enum { TONE_RATE = 48000, TONE_FRAMES = TONE_RATE, TONE_FADE = 480 };

// 1 kHz at 48 kHz, 10% full scale, 10 ms linear fade at either end.
static inline int16_t tone_sample(unsigned frame)
{
    static const int16_t sine[48] = {
        0, 428, 848, 1254, 1638, 1995, 2317, 2600, 2838, 3028, 3165, 3249,
        3277, 3249, 3165, 3028, 2838, 2600, 2317, 1995, 1638, 1254, 848, 428,
        0, -428, -848, -1254, -1638, -1995, -2317, -2600, -2838, -3028, -3165, -3249,
        -3277, -3249, -3165, -3028, -2838, -2600, -2317, -1995, -1639, -1254, -848, -428,
    };
    if (frame >= TONE_FRAMES) return 0;
    unsigned edge = frame < TONE_FRAMES / 2 ? frame : TONE_FRAMES - 1 - frame;
    int sample = sine[frame % 48];
    return edge < TONE_FADE ? sample * (int)edge / TONE_FADE : sample;
}
