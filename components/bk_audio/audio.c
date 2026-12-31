#ifdef BK_PHYSICAL_DEMO
#include "bk_audio.h"
#include "board_pins.h"
#include "mono.h"
#include "tone.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_audio_simple_dec.h"
#include "esp_mp3_dec.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>

enum { DMA_COUNT = 4, DMA_FRAMES = 240, MAX_PLAY_MS = 3000 };
typedef enum { OFFLINE, READY, PLAYING, STOPPING, DONE, MISSING, DECODE_ERROR, I2S_ERROR } state_t;
static const char *const names[] = {
    "unavailable", "ready", "playing", "stopping", "done", "missing", "decode_error", "i2s_error"
};
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t worker;
static state_t state = OFFLINE;

static state_t snapshot(void)
{
    portENTER_CRITICAL(&lock);
    state_t value = state;
    portEXIT_CRITICAL(&lock);
    return value;
}

const char *bk_audio_state(void) { return names[snapshot()]; }

bool bk_audio_busy(void)
{
    state_t s = snapshot();
    return s == PLAYING || s == STOPPING;
}

const char *bk_audio_play(bool tone)
{
    portENTER_CRITICAL(&lock);
    state_t s = state;
    if (s != OFFLINE && s != PLAYING && s != STOPPING) state = PLAYING;
    portEXIT_CRITICAL(&lock);
    if (s == OFFLINE) return "audio_unavailable";
    if (s == PLAYING || s == STOPPING) return "busy";
    xTaskNotify(worker, tone ? 2 : 1, eSetValueWithOverwrite);
    return NULL;
}

void bk_audio_stop(void)
{
    portENTER_CRITICAL(&lock);
    if (state == PLAYING) {
        state = STOPPING;
        gpio_set_level(BK_AMP_SD, 0);
    }
    portEXIT_CRITICAL(&lock);
}

static bool start_tx(i2s_chan_handle_t *tx, unsigned rate)
{
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    channel.dma_desc_num = DMA_COUNT;
    channel.dma_frame_num = DMA_FRAMES;
    channel.auto_clear = true;
    i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED, .bclk = BK_I2S_BCLK, .ws = BK_I2S_WS,
            .dout = BK_I2S_DOUT, .din = I2S_GPIO_UNUSED,
        },
    };
    if (i2s_new_channel(&channel, tx, NULL) != ESP_OK ||
        i2s_channel_init_std_mode(*tx, &config) != ESP_OK ||
        i2s_channel_enable(*tx) != ESP_OK) return false;
    gpio_input_enable(BK_I2S_BCLK);
    gpio_input_enable(BK_I2S_WS);
    gpio_input_enable(BK_I2S_DOUT);
    gpio_input_enable(BK_AMP_SD);
    // A concurrent stop must never be followed by a late amplifier enable.
    portENTER_CRITICAL(&lock);
    if (state == PLAYING) gpio_set_level(BK_AMP_SD, 1);
    portEXIT_CRITICAL(&lock);
    return true;
}

static bool transmit(i2s_chan_handle_t tx, const int16_t *pcm, size_t bytes)
{
    size_t sent = 0;
    return i2s_channel_write(tx, pcm, bytes, &sent, 100) == ESP_OK && sent == bytes;
}

// Read the ESP32 pads without changing their I2S output routing. This checks
// activity only, not timing, the other end of the wires or audible output.
typedef struct {
    unsigned frames, peak, bclk, ws, data, sd;
} audio_probe_t;

static void probe_output(audio_probe_t *p, const int16_t *pcm, size_t bytes)
{
    p->frames += bytes / 4;
    for (size_t i = 0; i < bytes / sizeof(*pcm); i += 2) {
        unsigned level = abs((int)pcm[i]);
        if (level > p->peak) p->peak = level;
    }
    for (int i = 0; i < 256; ++i) {
        p->bclk |= 1u << gpio_get_level(BK_I2S_BCLK);
        p->ws   |= 1u << gpio_get_level(BK_I2S_WS);
        p->data |= 1u << gpio_get_level(BK_I2S_DOUT);
        p->sd   |= 1u << gpio_get_level(BK_AMP_SD);
    }
}

static const char *levels(unsigned mask)
{
    return mask == 3 ? "both" : mask == 2 ? "high" : mask == 1 ? "low" : "unknown";
}

static state_t drain_tx(i2s_chan_handle_t tx, audio_probe_t probe)
{
    static const int16_t silence[DMA_FRAMES * 2] = {0};
    for (int i = 0; i <= DMA_COUNT; ++i) {
        if (snapshot() != PLAYING) return READY;
        if (!transmit(tx, silence, sizeof silence)) return I2S_ERROR;
    }
    ESP_LOGI("audio", "frames=%u peak=%u BCLK=%s WS=%s DATA=%s SD=%s",
             probe.frames, probe.peak, levels(probe.bclk), levels(probe.ws),
             levels(probe.data), levels(probe.sd));
    return DONE;
}

static state_t stream_tone(i2s_chan_handle_t *tx)
{
    int16_t pcm[DMA_FRAMES * 2];
    audio_probe_t probe = {0};
    _Static_assert(TONE_FRAMES % DMA_FRAMES == 0, "Tone must use whole DMA buffers");
    if (!start_tx(tx, TONE_RATE)) return I2S_ERROR;
    ESP_LOGI("audio", "1 kHz sine, 48000 Hz mono, 1 s");
    for (unsigned base = 0; base < TONE_FRAMES; base += DMA_FRAMES) {
        if (snapshot() != PLAYING) return READY;
        for (unsigned i = 0; i < DMA_FRAMES; ++i)
            pcm[2*i] = pcm[2*i+1] = tone_sample(base + i);
        if (!transmit(*tx, pcm, sizeof pcm)) return I2S_ERROR;
        probe_output(&probe, pcm, sizeof pcm);
    }
    return drain_tx(*tx, probe);
}

static state_t stream(FILE *file, esp_audio_simple_dec_handle_t decoder, i2s_chan_handle_t *tx)
{
    // Only the audio worker uses these buffers. One MPEG-1 Layer III frame at most.
    static uint8_t input[1024];
    static int16_t pcm[1152 * 2];
    unsigned rate = 0;
    audio_probe_t probe = {0};
    int64_t deadline = esp_timer_get_time() + MAX_PLAY_MS * 1000LL;
    while (!feof(file)) {
        if (snapshot() != PLAYING) return READY;
        size_t n = fread(input, 1, sizeof(input), file);
        if (ferror(file)) return MISSING;
        if (!n) break;
        esp_audio_simple_dec_raw_t raw = { .buffer = input, .len = n, .eos = feof(file) };
        while (raw.len) {
            if (snapshot() != PLAYING) return READY;
            if (esp_timer_get_time() >= deadline) return DECODE_ERROR;
            esp_audio_simple_dec_out_t out = { .buffer = (uint8_t *)pcm, .len = sizeof(pcm) };
            raw.consumed = 0;
            if (esp_audio_simple_dec_process(decoder, &raw, &out) != ESP_AUDIO_ERR_OK ||
                raw.consumed > raw.len || (!raw.consumed && !out.decoded_size)) return DECODE_ERROR;
            raw.buffer += raw.consumed;
            raw.len -= raw.consumed;
            if (!out.decoded_size) continue;

            esp_audio_simple_dec_info_t info = {0};
            if (esp_audio_simple_dec_get_info(decoder, &info) != ESP_AUDIO_ERR_OK ||
                info.bits_per_sample != 16 || info.sample_rate < 8000 || info.sample_rate > 48000 ||
                (rate && rate != info.sample_rate)) return DECODE_ERROR;
            size_t bytes = mono_slots(pcm, out.decoded_size, info.channel, sizeof(pcm));
            if (!bytes) return DECODE_ERROR;
            if (!rate) {
                rate = info.sample_rate;
                if (!start_tx(tx, rate)) return I2S_ERROR;
                ESP_LOGI("audio", "ding.mp3: %u Hz, mono", rate);
            }
            if (!transmit(*tx, pcm, bytes)) return I2S_ERROR;
            probe_output(&probe, pcm, bytes);
        }
    }
    return rate ? drain_tx(*tx, probe) : DECODE_ERROR;
}

static state_t play_mp3(i2s_chan_handle_t *tx)
{
    static bool registered;
    if (!registered) {
        if (esp_mp3_dec_register() != ESP_AUDIO_ERR_OK) return DECODE_ERROR;
        registered = true;
    }
    FILE *file = fopen(BK_AUDIO_FILE, "rb");
    if (!file) return MISSING;
    esp_audio_simple_dec_cfg_t cfg = { .dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3 };
    esp_audio_simple_dec_handle_t decoder = NULL;
    state_t result = DECODE_ERROR;
    if (esp_audio_simple_dec_open(&cfg, &decoder) == ESP_AUDIO_ERR_OK) {
        result = stream(file, decoder, tx);
        esp_audio_simple_dec_close(decoder);
    }
    fclose(file);
    return result;
}

static void audio_task(void *arg)
{
    for (;;) {
        uint32_t request;
        if (!xTaskNotifyWait(0, UINT32_MAX, &request, portMAX_DELAY)) continue;
        i2s_chan_handle_t tx = NULL;
        state_t result = request == 2 ? stream_tone(&tx) : play_mp3(&tx);
        gpio_set_level(BK_AMP_SD, 0);
        if (tx) {
            i2s_channel_disable(tx);
            i2s_del_channel(tx);
        }
        portENTER_CRITICAL(&lock);
        state = state == STOPPING ? READY : result;
        portEXIT_CRITICAL(&lock);
        ESP_LOGI("audio", "%s: %s", request == 2 ? "tone" : "ding.mp3", bk_audio_state());
    }
}

void bk_audio_init(void)
{
    gpio_config_t output = {
        .pin_bit_mask = 1ULL << BK_AMP_SD, .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
    };
    if (gpio_set_level(BK_AMP_SD, 0) != ESP_OK || gpio_config(&output) != ESP_OK ||
        xTaskCreate(audio_task, "audio", 8192, NULL, 7, &worker) != pdPASS) {
        ESP_LOGE("audio", "Audio unavailable");
        return;
    }
    state = READY;
}
#endif
