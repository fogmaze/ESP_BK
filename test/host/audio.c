#include <assert.h>
#include <stdio.h>
#include "../../components/bk_audio/mono.h"
#include "../../components/bk_audio/tone.h"

int main(int argc, char **argv)
{
    int crossings = 0, previous = 0, max_level = 0;
    for (unsigned i = 0; i < TONE_FRAMES; ++i) {
        int level = tone_sample(i);
        if (level > 0 && previous <= 0) ++crossings;
        if (level > max_level) max_level = level;
        assert(level >= -3277 && level <= 3277);
        previous = level;
    }
    assert(TONE_FRAMES == 48000 && crossings == 1000 && max_level == 3277);
    assert(tone_sample(0) == 0 && previous == 0 && tone_sample(TONE_FRAMES) == 0);
    int16_t stereo[] = {32767, 32767, -32768, -32768, 800, -800, 0, 800};
    assert(mono_slots(stereo, sizeof stereo, 2, sizeof stereo) == sizeof stereo);
    assert(stereo[0] == 8191 && stereo[2] == -8192 && stereo[4] == 0 && stereo[6] == 100);
    for (int i = 0; i < 8; i += 2) assert(stereo[i] == stereo[i + 1]);
    int16_t mono[6] = {80, -88, 0};
    assert(mono_slots(mono, 6, 1, sizeof mono) == sizeof mono);
    assert(mono[0] == 20 && mono[1] == 20 && mono[2] == -22 && mono[3] == -22 && !mono[4] && !mono[5]);
    assert(!mono_slots(mono, 6, 1, 10));
    assert(!mono_slots(mono, 6, 2, sizeof mono));
    assert(!mono_slots(mono, 6, 0, sizeof mono));
    assert(!mono_slots(mono, 6, 3, sizeof mono));
    // Optional fixture: signed 16-bit interleaved stereo PCM decoded on the host.
    if (argc == 2) {
        FILE *file = fopen(argv[1], "rb");
        assert(file);
        int16_t pcm[1152 * 2];
        size_t bytes, frames = 0;
        int peak = 0;
        while ((bytes = fread(pcm, 1, sizeof pcm, file))) {
            assert(mono_slots(pcm, bytes, 2, sizeof pcm) == bytes);
            for (size_t i = 0; i < bytes / sizeof(*pcm); i += 2) {
                assert(pcm[i] == pcm[i + 1]);
                int amplitude = pcm[i] < 0 ? -pcm[i] : pcm[i];
                if (amplitude > peak) peak = amplitude;
                ++frames;
            }
        }
        assert(!ferror(file) && frames && peak > 0 && peak <= 8192);
        fclose(file);
        printf("Mono frames %lu, peak %d\n", (unsigned long)frames, peak);
    }
    return 0;
}
