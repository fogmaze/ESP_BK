#include "accessories.h"
#include "board_pins.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

enum { SAMPLE_LIMIT = 16000 };
// Converted from data/ding.mp3 to mono signed PCM at 8 kHz.
static const uint8_t default_chime[] = {
#embed "ding.pcm"
};
_Static_assert(sizeof(default_chime) <= SAMPLE_LIMIT, "default clip exceeds slot");
static int8_t clips[2][SAMPLE_LIMIT], staging[SAMPLE_LIMIT];
static unsigned lengths[2], used, expected, destination;
static SemaphoreHandle_t audio_mutex;
static atomic_int selected, volume = 30, economy, reading, measured, percent = -1;
static adc_oneshot_unit_handle_t adc;
static nvs_handle_t prefs;
typedef struct { int raw, reference, empty, full; } calibration_t;
static calibration_t calibration;
static SemaphoreHandle_t battery_mutex;
static i2s_chan_handle_t tx;

int audio_volume(void) { return atomic_load(&volume); }
void sound_select(int slot) { atomic_store(&selected, slot); }
int battery_percent(void) { return atomic_load(&percent); }
int battery_mv(void) { return atomic_load(&measured); }
int battery_raw(void) { return atomic_load(&reading); }
bool economy_enabled(void) { return atomic_load(&economy); }
void accessories_disconnect(void) { expected = used = 0; }

static void sample_voltage(void *arg)
{
    for (;;) {
        int sum = 0, raw = 0;
        for (int i = 0; i < 16; i++) {
            if (adc_oneshot_read(adc, ADC_CHANNEL_6, &raw) != ESP_OK || raw < 1 || raw >= 4095) {
                sum = 0;
                break;
            }
            sum += raw;
        }
        raw = sum / 16;
        xSemaphoreTake(battery_mutex, portMAX_DELAY);
        int mv = raw && calibration.raw ? raw * calibration.reference / calibration.raw : 0;
        int level = mv ? (mv - calibration.empty) * 100 / (calibration.full - calibration.empty) : -1;
        atomic_store(&reading, raw);
        atomic_store(&measured, mv);
        atomic_store(&percent, mv ? (level < 0 ? 0 : level > 100 ? 100 : level) : -1);
        xSemaphoreGive(battery_mutex);
        vTaskDelay(pdMS_TO_TICKS(economy_enabled() ? 5000 : 500));
    }
}

static void playback(void *arg)
{
    unsigned offset = 0;
    int previous = 0;
    for (;;) {
        int slot = atomic_load(&selected);
        int16_t frames[64 * 2];
        xSemaphoreTake(audio_mutex, portMAX_DELAY);
        unsigned length = slot ? lengths[slot-1] : 0;
        if (!length || !atomic_load(&volume)) slot = 0;
        if (slot != previous) {
            if (previous) {
                gpio_set_level(BK_AMP_SD, 0);
                ESP_ERROR_CHECK(i2s_channel_disable(tx));
            }
            if (slot) ESP_ERROR_CHECK(i2s_channel_enable(tx));
            offset = 0;
        }
        previous = slot;
        if (slot) {
            int gain = atomic_load(&volume);
            for (int i = 0; i < 64; i++) {
                offset %= length;
                frames[2*i] = frames[2*i+1] = clips[slot-1][offset++] * 256 * gain / 100;
            }
        }
        xSemaphoreGive(audio_mutex);
        if (slot) {
            size_t written;
            ESP_ERROR_CHECK(i2s_channel_write(tx, frames, sizeof(frames), &written, 100));
            gpio_set_level(BK_AMP_SD, 1);
        } else vTaskDelay(pdMS_TO_TICKS(10));
    }
}

const char *accessory_command(const char *cmd, const char *topic)
{
    int a,b,c; char tail;
    if (!strcmp(cmd,"audio_begin")) {
        if (sscanf(topic,"%1d_%5d%c",&a,&b,&tail)!=2 || a<1 || a>2 || b<1 || b>SAMPLE_LIMIT) return "invalid_clip";
        destination=a-1; expected=b; used=0;
    } else if (!strcmp(cmd,"audio_chunk")) {
        size_t n=strlen(topic);
        if (!expected || !n || n%2 || used+n/2>expected || strspn(topic,"0123456789abcdef")!=n) return "invalid_chunk";
        for (size_t i=0;i<n;i+=2) {
            char pair[]={topic[i],topic[i+1],0};
            staging[used++]=(int8_t)strtol(pair,NULL,16);
        }
        if (used==expected) {
            xSemaphoreTake(audio_mutex,portMAX_DELAY);
            memcpy(clips[destination],staging,used);
            lengths[destination]=used;
            xSemaphoreGive(audio_mutex);
            expected=used=0;
        }
    } else if (!strcmp(cmd,"set_volume") || !strcmp(cmd,"set_economy")) {
        bool power=!strcmp(cmd,"set_economy");
        if (sscanf(topic,"%3d%c",&a,&tail)!=1 || a<0 || a>(power?1:100)) return "invalid_config";
        if (nvs_set_i32(prefs,power?"economy":"volume",a)!=ESP_OK || nvs_commit(prefs)!=ESP_OK) return "storage_error";
        atomic_store(power?&economy:&volume,a);
    } else if (!strcmp(cmd,"set_battery")) {
        if (sscanf(topic,"%4d_%4d_%4d%c",&a,&b,&c,&tail)!=3 || b<1000 || c>9000 || b>=c || a<b || a>c) return "invalid_calibration";
        calibration_t next={battery_raw(),a,b,c};
        if (!next.raw) return "adc_unavailable";
        if (nvs_set_blob(prefs,"battery",&next,sizeof(next))!=ESP_OK || nvs_commit(prefs)!=ESP_OK) return "storage_error";
        xSemaphoreTake(battery_mutex,portMAX_DELAY);
        calibration=next;
        atomic_store(&percent,-1);
        xSemaphoreGive(battery_mutex);
    } else return "unknown_command";
    return NULL;
}

void accessories_start(void)
{
    for (unsigned slot=0; slot<2; slot++) {
        memcpy(clips[slot],default_chime,sizeof(default_chime));
        lengths[slot]=sizeof(default_chime);
    }
    audio_mutex=xSemaphoreCreateMutex(); battery_mutex=xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(audio_mutex && battery_mutex ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(nvs_open("accessories",NVS_READWRITE,&prefs));
    int32_t setting;
    if (nvs_get_i32(prefs,"volume",&setting)==ESP_OK && setting>=0 && setting<=100) atomic_store(&volume,setting);
    if (nvs_get_i32(prefs,"economy",&setting)==ESP_OK) atomic_store(&economy,setting==1);
    calibration_t saved;
    size_t size=sizeof(saved);
    if (nvs_get_blob(prefs,"battery",&saved,&size)==ESP_OK && size==sizeof(saved) && saved.raw>0 && saved.raw<4095 && saved.empty>=1000 && saved.full<=9000 && saved.empty<saved.full && saved.reference>=saved.empty && saved.reference<=saved.full) calibration=saved;
    adc_oneshot_unit_init_cfg_t unit={.unit_id=ADC_UNIT_1};
    adc_oneshot_chan_cfg_t ch={.atten=ADC_ATTEN_DB_12,.bitwidth=ADC_BITWIDTH_12};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit,&adc));
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc,ADC_CHANNEL_6,&ch));
    i2s_chan_config_t channel=I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO,I2S_ROLE_MASTER);
    channel.dma_desc_num=3; channel.dma_frame_num=64;
    ESP_ERROR_CHECK(i2s_new_channel(&channel,&tx,NULL));
    i2s_std_config_t cfg={
        .clk_cfg=I2S_STD_CLK_DEFAULT_CONFIG(8000),
        .slot_cfg=I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,I2S_SLOT_MODE_STEREO),
        .gpio_cfg={.mclk=I2S_GPIO_UNUSED,.bclk=BK_I2S_BCLK,.ws=BK_I2S_WS,.dout=BK_I2S_DOUT,.din=I2S_GPIO_UNUSED}
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx,&cfg));
    ESP_ERROR_CHECK(xTaskCreate(playback,"speaker",3072,NULL,5,NULL)==pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(sample_voltage,"battery",3072,NULL,3,NULL)==pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
