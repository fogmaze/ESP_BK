#pragma once
#include <stddef.h>
#include <stdint.h>

// One mono signal at 25% amplitude. Both MAX98357A slot selections get it.
// Expand backwards so a mono input can share the stereo output buffer.
static inline size_t mono_slots(int16_t *pcm, size_t bytes, unsigned channels, size_t capacity)
{
    if ((channels != 1 && channels != 2) || bytes % (channels * sizeof(*pcm))) return 0;
    size_t count = bytes / (channels * sizeof(*pcm));
    if (count > capacity / (2 * sizeof(*pcm))) return 0;
    for (size_t i = count; i-- > 0;) {
        int32_t sum = pcm[channels * i];
        if (channels == 2) sum += pcm[channels * i + 1];
        int16_t sample = sum / (4 * (int)channels);
        pcm[2 * i] = pcm[2 * i + 1] = sample;
    }
    return count * 2 * sizeof(*pcm);
}
