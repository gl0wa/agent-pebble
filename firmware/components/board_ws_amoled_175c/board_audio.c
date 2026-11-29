/*
 * Audio cues on the ES8311 codec + NS4150B amplifier (PA enable on GPIO46), through esp_codec_dev.
 *
 * The three cues are synthesised once at init (FM tones with exponential envelopes, 16 kHz mono)
 * into PSRAM. A small task plays them from a queue, so play_sound() never blocks. The codec device is
 * opened per cue and closed afterwards: closing mutes the DAC, drops the PA enable line and stops
 * the I2S clocks, so the amplifier is off while idle. Only the TX I2S channel is created (the mics
 * are not used yet), which keeps the internal-RAM cost to the DMA descriptors and the task stack.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "board_priv.h"

#include "bsp/esp32_s3_touch_amoled_1_75c.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define RATE          16000
#define LEAD_MS       15  /* silence while the amplifier settles */
#define TAIL_MS       80  /* flush the DMA ring before closing */
#define CUE_MAX_MS    400
#define AUDIO_STACK   3072
#define DEFAULT_VOL   60

static const char *TAG = "audio";

typedef struct {
    int16_t *pcm;
    size_t samples;
} cue_t;

typedef struct {
    float at_ms, dur_ms; /* start and length */
    float freq;          /* carrier, Hz */
    float ratio, index;  /* FM modulator ratio and initial index */
    float decay_ms;      /* amplitude decay constant */
    float amp;           /* 0..1 */
} note_t;

static cue_t s_cues[4];
static QueueHandle_t s_q;
static esp_codec_dev_handle_t s_dev;
static int (*s_volume_cb)(void);
static volatile uint32_t s_played;

static void render(cue_t *c, const note_t *notes, int n)
{
    size_t total = (size_t)RATE * (LEAD_MS + TAIL_MS) / 1000;
    for (int i = 0; i < n; i++) {
        size_t end = (size_t)((LEAD_MS + notes[i].at_ms + notes[i].dur_ms) * RATE / 1000) + (size_t)RATE * TAIL_MS / 1000;
        if (end > total) {
            total = end;
        }
    }
    float *mix = heap_caps_calloc(total, sizeof(float), MALLOC_CAP_SPIRAM);
    c->pcm = heap_caps_malloc(total * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!mix || !c->pcm) {
        free(mix);
        free(c->pcm);
        c->pcm = NULL;
        return;
    }
    for (int i = 0; i < n; i++) {
        const note_t *nt = &notes[i];
        size_t start = (size_t)((LEAD_MS + nt->at_ms) * RATE / 1000);
        size_t len = (size_t)(nt->dur_ms * RATE / 1000);
        for (size_t k = 0; k < len && start + k < total; k++) {
            float t = (float)k / RATE;
            float ms = t * 1000.0f;
            float env = expf(-ms / nt->decay_ms);
            if (ms < 4.0f) {
                env *= ms / 4.0f; /* attack */
            }
            float rel = nt->dur_ms - ms;
            if (rel < 12.0f) {
                env *= rel / 12.0f; /* release, no click at the end */
            }
            float idx = nt->index * expf(-ms / (nt->decay_ms * 0.6f));
            float mod = idx * sinf(2.0f * (float)M_PI * nt->freq * nt->ratio * t);
            mix[start + k] += nt->amp * env * sinf(2.0f * (float)M_PI * nt->freq * t + mod);
        }
    }
    for (size_t k = 0; k < total; k++) {
        float v = mix[k];
        v = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v;
        c->pcm[k] = (int16_t)(v * 30000.0f);
    }
    c->samples = total;
    free(mix);
}

static void build_cues(void)
{
    /* DONE: a soft rising fifth, C6 then G6, warm FM (ratio 1). */
    static const note_t done[] = {
        {0, 140, 1046.5f, 1.0f, 1.2f, 90, 0.45f},
        {100, 230, 1568.0f, 1.0f, 1.0f, 110, 0.45f},
    };
    /* ATTENTION: three bright "ding-dong-ding" pulses, A6 E6 A6, bell-like ratio 2. */
    static const note_t attention[] = {
        {0, 85, 1760.0f, 2.0f, 1.5f, 60, 0.5f},
        {110, 85, 1318.5f, 2.0f, 1.5f, 60, 0.5f},
        {220, 120, 1760.0f, 2.0f, 1.5f, 70, 0.5f},
    };
    /* ERROR: a falling tritone, A5 to D#5, gritty inharmonic FM (ratio 1.41). */
    static const note_t error[] = {
        {0, 150, 880.0f, 1.41f, 3.0f, 140, 0.5f},
        {160, 180, 622.3f, 1.41f, 3.0f, 140, 0.5f},
    };
    render(&s_cues[PEBBLE_SOUND_DONE], done, 2);
    render(&s_cues[PEBBLE_SOUND_ATTENTION], attention, 3);
    render(&s_cues[PEBBLE_SOUND_ERROR], error, 2);
}

static void audio_task(void *arg)
{
    uint8_t cue;
    for (;;) {
        if (xQueueReceive(s_q, &cue, portMAX_DELAY) != pdTRUE || cue >= 4 || !s_cues[cue].pcm) {
            continue;
        }
        int vol = s_volume_cb ? s_volume_cb() : DEFAULT_VOL;
        if (vol <= 0) {
            continue;
        }
        esp_codec_dev_sample_info_t fs = {
            .sample_rate = RATE,
            .channel = 1,
            .bits_per_sample = 16,
        };
        if (esp_codec_dev_open(s_dev, &fs) != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "codec open failed");
            continue;
        }
        esp_codec_dev_set_out_vol(s_dev, vol > 100 ? 100 : vol);
        esp_codec_dev_write(s_dev, s_cues[cue].pcm, s_cues[cue].samples * sizeof(int16_t));
        esp_codec_dev_close(s_dev); /* mute, PA off, I2S stopped */
        s_played++;
    }
}

esp_err_t board_audio_init(i2c_master_bus_handle_t bus, int (*volume_cb)(void))
{
    s_volume_cb = volume_cb;
    i2s_chan_handle_t tx = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = 256;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, NULL), TAG, "i2s channel");
    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = BSP_I2S_MCLK,
            .bclk = BSP_I2S_SCLK,
            .ws = BSP_I2S_LCLK,
            .dout = BSP_I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std), TAG, "i2s std");

    audio_codec_i2s_cfg_t i2s_cfg = {.port = I2S_NUM_0, .tx_handle = tx};
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    audio_codec_i2c_cfg_t i2c_cfg = {.port = BSP_I2C_NUM, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = bus};
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    ESP_RETURN_ON_FALSE(data_if && ctrl_if && gpio_if, ESP_ERR_NO_MEM, TAG, "codec interfaces");
    es8311_codec_cfg_t es_cfg = {
        .ctrl_if = ctrl_if,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = BSP_POWER_AMP_IO,
        .use_mclk = true,
        .hw_gain = {.pa_voltage = 5.0, .codec_dac_voltage = 3.3},
    };
    const audio_codec_if_t *codec = es8311_codec_new(&es_cfg);
    ESP_RETURN_ON_FALSE(codec, ESP_ERR_NOT_FOUND, TAG, "ES8311 not found");
    esp_codec_dev_cfg_t dev_cfg = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = codec, .data_if = data_if};
    s_dev = esp_codec_dev_new(&dev_cfg);
    ESP_RETURN_ON_FALSE(s_dev, ESP_ERR_NO_MEM, TAG, "codec dev");

    build_cues();
    s_q = xQueueCreate(4, sizeof(uint8_t));
    ESP_RETURN_ON_FALSE(s_q, ESP_ERR_NO_MEM, TAG, "queue");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(audio_task, "audio", AUDIO_STACK, NULL, 3, NULL, 0) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task");
    ESP_LOGI(TAG, "ready: cues %u/%u/%u samples", (unsigned)s_cues[1].samples, (unsigned)s_cues[2].samples,
             (unsigned)s_cues[3].samples);
    return ESP_OK;
}

void board_audio_play(pebble_sound_t s)
{
    uint8_t c = (uint8_t)s;
    if (s_q && c > PEBBLE_SOUND_NONE && c <= PEBBLE_SOUND_ERROR) {
        xQueueSend(s_q, &c, 0); /* drop if four cues are already waiting */
    }
}

uint32_t board_audio_played(void)
{
    return s_played;
}
