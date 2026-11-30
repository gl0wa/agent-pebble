/*
 * Audio on the ES8311 codec + NS4150B amplifier (PA enable on GPIO46) and the ES7210 microphone ADC,
 * through esp_codec_dev. Both codecs share I2S0: TX (ES8311) and RX (ES7210) are created as one
 * full-duplex pair, but only one direction runs at a time (half duplex).
 *
 * One task owns the codecs and runs one job at a time from a command queue:
 * - cues: three FM cues synthesised once at boot into PSRAM (16 kHz mono, < 400 ms each);
 * - a stream: PCM16 from the bridge (protocol v1.2 `audio.start`), fed by the WebSocket task into a
 *   PSRAM ring and played with a ~200 ms jitter buffer, a fade at both ends and a silent tail;
 * - the microphone: both mics (ES7210 MIC1/MIC2 = I2S left/right) at 16 kHz, a 100 Hz high-pass,
 *   a channel pick or mix, digital gain and a limiter, the first 100 ms dropped (ADC/HPF settling),
 *   then 40 ms PCM16 frames to a sink (the bridge WebSocket).
 * A codec device is opened per job and closed afterwards: closing mutes the DAC, drops the PA
 * enable, powers the ADC down and stops the I2S clocks, so everything is off while idle.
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
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define RATE          16000
#define LEAD_MS       15   /* silence while the amplifier settles */
#define TAIL_MS       80   /* flush the DMA ring before closing */
#define CUE_MAX_MS    400
#define AUDIO_STACK   4096 /* in PSRAM */
#define DEFAULT_VOL   60
#define DMA_DESC      4
#define DMA_FRAMES    256  /* 16 ms per descriptor at 16 kHz */

/* stream */
#define RING_BYTES    (128 * 1024) /* power of two: 4 s at 16 kHz */
#define PREBUF_MS     200
#define REBUF_MS      100          /* after an underrun */
#define PREBUF_MAX_MS 1500         /* start anyway with what is there */
#define STREAM_MAX_MS 25000        /* protocol: TTS at most 20 s */
#define CHUNK_MS      20
#define FADE_SAMPLES  80           /* 5 ms at 16 kHz */
#define FEED_WAIT_MS  400          /* ring full: block the WS task at most this long per call */
#define RATE_MIN      8000
#define RATE_MAX      48000

/* microphone */
#define MIC_CHUNK     320          /* 20 ms read from the ADC (stereo frames) */
#define MIC_FRAME     640          /* 40 ms per WebSocket frame (1280 bytes) */
#define MIC_SKIP_MS   100
#define MIC_MAX_MS    31000        /* the app ends at 30 s; this is a backstop */
#define MIC_PGA_DB    30           /* ES7210 PGA, kv "mic_pga" */
#define MIC_GAIN_DB   12           /* digital gain after the HPF, kv "mic_gain" */
#define MIC_HPF_HZ    100.0f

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

enum { CMD_CUE = 0, CMD_STREAM_START, CMD_STREAM_STOP, CMD_MIC_START, CMD_MIC_STOP };

typedef struct {
    uint8_t kind;
    uint8_t arg;   /* cue id; STREAM_STOP: 1 = drop what is buffered */
    uint32_t rate; /* STREAM_START */
} cmd_t;

typedef struct {
    float b0, b1, b2, a1, a2;
    float x1, x2, y1, y2;
} biquad_t;

static cue_t s_cues[4];
static QueueHandle_t s_q;
static SemaphoreHandle_t s_mic_done;
static esp_codec_dev_handle_t s_dev, s_in;
static i2s_chan_handle_t s_tx, s_rx;
static int (*s_volume_cb)(void);
static int (*s_kv_cb)(const char *key, int def);
static bool (*s_sink)(const void *pcm, size_t len);
static volatile uint32_t s_played;
static cmd_t s_pending;
static bool s_has_pending;

/* stream ring: written only by the WebSocket task, read only by the audio task */
static uint8_t *s_ring;
static volatile uint32_t s_wr, s_rd;
static volatile bool s_stream_rx;  /* accepting binary frames */
static volatile bool s_mic_req;    /* the app wants the mic (between mic(true) and mic(false)) */
static volatile bool s_mic_on;
static volatile bool s_playing;    /* stream audio is being written (DMA underflow counts then) */
static volatile uint8_t s_level;
static int16_t *s_io;              /* PSRAM: 20 ms of stereo mic input or mono output */
static int16_t *s_frame;           /* PSRAM: one outgoing mic frame */

static struct {
    uint32_t streams, bytes_in, dropped, overflow, underruns, played_ms, first_ms, dma_underflow;
} s_st;
static struct {
    uint32_t captures, frames, drops, ms, clips, rx_ovf, errors, first_ms;
    float rms_l, rms_r, rms_db, peak_db;
    uint8_t ch; /* 0 = mix, 1 = left (MIC1), 2 = right (MIC2) */
} s_mic;

/* ------------------------------------------------------------------ cues */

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

static int volume(void)
{
    int v = s_volume_cb ? s_volume_cb() : DEFAULT_VOL;
    return v < 0 ? 0 : v > 100 ? 100 : v;
}

/* esp_codec_dev disables the channel before reconfiguring it, which logs an error (forwarded to the
 * bridge as a `log` frame) when the channel is idle. Enable it first; the open restarts it anyway. */
static void pre_enable(i2s_chan_handle_t ch)
{
    if (ch) {
        i2s_channel_enable(ch);
    }
}

static bool open_out(uint32_t rate, int vol)
{
    pre_enable(s_tx);
    esp_codec_dev_sample_info_t fs = {.sample_rate = rate, .channel = 1, .bits_per_sample = 16};
    if (esp_codec_dev_open(s_dev, &fs) != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "codec open failed");
        return false;
    }
    esp_codec_dev_set_out_vol(s_dev, vol);
    return true;
}

static void play_cue(uint8_t cue)
{
    int vol = volume();
    if (cue >= 4 || !s_cues[cue].pcm || vol <= 0 || !open_out(RATE, vol)) {
        return;
    }
    esp_codec_dev_write(s_dev, s_cues[cue].pcm, s_cues[cue].samples * sizeof(int16_t));
    esp_codec_dev_close(s_dev); /* mute, PA off, I2S stopped */
    s_played++;
}

/* Take the next command without blocking. Returns false if there is none. */
static bool poll_cmd(cmd_t *c)
{
    return xQueueReceive(s_q, c, 0) == pdTRUE;
}

static void defer(const cmd_t *c)
{
    s_pending = *c;
    s_has_pending = true;
}

static uint32_t ms_since(int64_t t0_us)
{
    return (uint32_t)((esp_timer_get_time() - t0_us) / 1000);
}

/* ---------------------------------------------------------------- stream */

static inline uint32_t ring_avail(void)
{
    return s_wr - s_rd;
}

static void ring_read(void *dst, uint32_t n)
{
    uint32_t pos = s_rd & (RING_BYTES - 1);
    uint32_t first = n < RING_BYTES - pos ? n : RING_BYTES - pos;
    memcpy(dst, s_ring + pos, first);
    if (n > first) {
        memcpy((uint8_t *)dst + first, s_ring, n - first);
    }
    __sync_synchronize();
    s_rd += n;
}

void board_audio_rx(const uint8_t *data, size_t len)
{
    if (!s_ring || !s_stream_rx) {
        s_st.dropped += len;
        return;
    }
    s_st.bytes_in += len;
    int waited = 0;
    while (len) {
        uint32_t space = RING_BYTES - ring_avail();
        if (!space) {
            /* Ring full: the bridge sends faster than real time. Hold the WebSocket task (TCP
             * back-pressure) while the player catches up, but never for long. */
            if (waited >= FEED_WAIT_MS || !s_stream_rx) {
                s_st.overflow += len;
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            waited += 10;
            continue;
        }
        uint32_t n = len < space ? (uint32_t)len : space;
        uint32_t pos = s_wr & (RING_BYTES - 1);
        uint32_t first = n < RING_BYTES - pos ? n : RING_BYTES - pos;
        memcpy(s_ring + pos, data, first);
        if (n > first) {
            memcpy(s_ring, data + first, n - first);
        }
        __sync_synchronize();
        s_wr += n;
        data += n;
        len -= n;
    }
}

static void fade(int16_t *pcm, size_t n, bool in)
{
    size_t f = n < FADE_SAMPLES ? n : FADE_SAMPLES;
    for (size_t i = 0; i < f; i++) {
        size_t k = in ? i : n - 1 - i;
        pcm[k] = (int16_t)((int32_t)pcm[k] * (int32_t)i / (int32_t)f);
    }
}

static void write_silence(uint32_t rate, uint32_t ms)
{
    size_t n = rate * CHUNK_MS / 1000;
    memset(s_io, 0, n * sizeof(int16_t));
    for (uint32_t t = 0; t < ms; t += CHUNK_MS) {
        esp_codec_dev_write(s_dev, s_io, n * sizeof(int16_t));
    }
}

/* Play the stream until it ends (STREAM_STOP and the ring drained), is dropped, or times out. */
static void run_stream(uint32_t rate)
{
    s_st.streams++;
    int64_t t0 = esp_timer_get_time();
    int vol = volume();
    bool out = vol > 0 && open_out(rate, vol);
    const uint32_t bps = rate * 2; /* bytes per second */
    const uint32_t chunk = bps * CHUNK_MS / 1000;
    uint32_t target = bps * PREBUF_MS / 1000;
    bool ending = false, buffering = true, started = false, fade_in = true;
    int64_t buf_t0 = t0;
    if (out) {
        write_silence(rate, LEAD_MS);
    }
    for (;;) {
        cmd_t c;
        while (poll_cmd(&c)) {
            if (c.kind == CMD_STREAM_STOP) {
                ending = true;
                if (c.arg) {
                    s_rd = s_wr; /* drop what is buffered */
                }
            } else if (c.kind == CMD_STREAM_START) {
                ending = false; /* a new stream right behind the old one: keep going */
            } else if (c.kind == CMD_MIC_START) {
                s_stream_rx = false;
                s_rd = s_wr;
                ending = true;
                defer(&c); /* half duplex: the mic wins */
            }
            /* cues while streaming are dropped */
        }
        if (ms_since(t0) > STREAM_MAX_MS) {
            s_stream_rx = false;
            break;
        }
        uint32_t avail = ring_avail() & ~1u;
        if (!out) { /* volume 0: consume and discard */
            if (avail) {
                s_rd += avail;
            }
            if (ending) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(CHUNK_MS));
            continue;
        }
        if (buffering) {
            if (avail >= target || (ending && avail) || (avail && ms_since(buf_t0) > PREBUF_MAX_MS)) {
                buffering = false;
                fade_in = true;
                if (!started) {
                    started = true;
                    s_st.first_ms = ms_since(t0);
                }
            } else if (ending) {
                break;
            } else {
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }
        }
        uint32_t n = avail >= chunk ? chunk : avail;
        if (n < chunk && !ending) {
            s_st.underruns++; /* the network fell behind: refill a little before going on */
            buffering = true;
            target = bps * REBUF_MS / 1000;
            buf_t0 = esp_timer_get_time();
            continue;
        }
        if (!n) {
            break; /* ended and drained */
        }
        ring_read(s_io, n);
        size_t samples = n / 2;
        if (fade_in) {
            fade(s_io, samples, true);
            fade_in = false;
        }
        bool last = ending && ring_avail() < 2;
        if (last) {
            fade(s_io, samples, false);
        }
        s_playing = true;
        esp_codec_dev_write(s_dev, s_io, n);
        s_st.played_ms += (uint32_t)(samples * 1000 / rate);
        if (last) {
            break;
        }
    }
    s_playing = false;
    if (out) {
        write_silence(rate, TAIL_MS);
        esp_codec_dev_close(s_dev);
    }
}

/* -------------------------------------------------------------- microphone */

static void hpf_init(biquad_t *f, float fc, float fs)
{
    float w0 = 2.0f * (float)M_PI * fc / fs, cw = cosf(w0), alpha = sinf(w0) / (2.0f * 0.7071f);
    float a0 = 1.0f + alpha;
    memset(f, 0, sizeof(*f));
    f->b0 = (1.0f + cw) / 2.0f / a0;
    f->b1 = -(1.0f + cw) / a0;
    f->b2 = f->b0;
    f->a1 = -2.0f * cw / a0;
    f->a2 = (1.0f - alpha) / a0;
}

static inline float hpf(biquad_t *f, float x)
{
    float y = f->b0 * x + f->b1 * f->x1 + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;
    f->x2 = f->x1;
    f->x1 = x;
    f->y2 = f->y1;
    f->y1 = y;
    return y;
}

static bool IRAM_ATTR on_rx_ovf(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    if (s_mic_on) {
        s_mic.rx_ovf++;
    }
    return false;
}

static bool IRAM_ATTR on_tx_ovf(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    if (s_playing) {
        s_st.dma_underflow++;
    }
    return false;
}

static void emit(size_t n)
{
    if (!n) {
        return;
    }
    if (s_sink && s_sink(s_frame, n * sizeof(int16_t))) {
        s_mic.frames++;
    } else {
        s_mic.drops++;
    }
}

static float db(float rms)
{
    return rms > 0.5f ? 20.0f * log10f(rms / 32768.0f) : -96.0f;
}

static void run_mic(void)
{
    s_mic_on = true;
    s_mic.captures++;
    s_level = 0;
    int ch = s_kv_cb ? s_kv_cb("mic_ch", 0) : 0;
    int pga = s_kv_cb ? s_kv_cb("mic_pga", MIC_PGA_DB) : MIC_PGA_DB;
    int gain_db = s_kv_cb ? s_kv_cb("mic_gain", MIC_GAIN_DB) : MIC_GAIN_DB;
    pga = pga < 0 ? 0 : pga > 37 ? 37 : pga;
    gain_db = gain_db < -12 ? -12 : gain_db > 30 ? 30 : gain_db;
    float gain = powf(10.0f, (float)gain_db / 20.0f);

    bool stop = false;
    int64_t t0 = esp_timer_get_time();
    esp_codec_dev_sample_info_t fs = {.sample_rate = RATE, .channel = 2, .bits_per_sample = 16};
    pre_enable(s_rx);
    pre_enable(s_tx); /* full duplex: RX runs on TX's clocks, which the open reconfigures and restarts */
    if (esp_codec_dev_open(s_in, &fs) != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "mic open failed");
        i2s_channel_disable(s_tx);
        s_mic.errors++;
        s_mic_on = false;
        return; /* the MIC_STOP that follows releases the caller */
    }
    esp_codec_dev_set_in_gain(s_in, (float)pga);

    biquad_t fl, fr;
    hpf_init(&fl, MIC_HPF_HZ, RATE);
    fr = fl;
    uint32_t skip = RATE * MIC_SKIP_MS / 1000, fill = 0, samples = 0;
    double el = 0, er = 0, eo = 0;
    float peak = 0;
    bool first = true;
    s_mic.ch = (uint8_t)(ch == 1 || ch == 2 ? ch : 0);
    while (!stop && ms_since(t0) < MIC_MAX_MS) {
        cmd_t c;
        while (poll_cmd(&c)) {
            if (c.kind == CMD_MIC_STOP) {
                stop = true;
            } else if (c.kind == CMD_STREAM_START) {
                s_stream_rx = false; /* half duplex: no playback while recording */
            }
        }
        if (stop) {
            break;
        }
        if (esp_codec_dev_read(s_in, s_io, MIC_CHUNK * 2 * sizeof(int16_t)) != ESP_CODEC_DEV_OK) {
            s_mic.errors++;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        double eo_chunk = 0;
        uint32_t out_n = 0;
        for (int i = 0; i < MIC_CHUNK; i++) {
            float l = hpf(&fl, s_io[2 * i]), r = hpf(&fr, s_io[2 * i + 1]);
            if (skip) { /* ADC and filter settling: measure, but send nothing */
                skip--;
                el += (double)l * l;
                er += (double)r * r;
                if (!skip && ch == 0) {
                    /* A dead channel: use the other one alone, else mix both (~3 dB less uncorrelated noise). */
                    s_mic.ch = el < er * 0.001 ? 2 : er < el * 0.001 ? 1 : 0; /* dead: -30 dB */
                    el = er = 0;
                }
                continue;
            }
            el += (double)l * l;
            er += (double)r * r;
            float v = s_mic.ch == 1 ? l : s_mic.ch == 2 ? r : 0.5f * (l + r);
            v *= gain;
            if (v > 32767.0f || v < -32768.0f) {
                s_mic.clips++;
                v = v > 0 ? 32767.0f : -32768.0f;
            }
            float a = fabsf(v);
            peak = a > peak ? a : peak;
            eo_chunk += (double)v * v;
            s_frame[fill++] = (int16_t)v;
            out_n++;
            if (fill == MIC_FRAME) {
                if (first) {
                    first = false;
                    s_mic.first_ms = ms_since(t0);
                }
                emit(fill);
                fill = 0;
            }
        }
        if (out_n) {
            samples += out_n;
            eo += eo_chunk;
            /* VU: -60 dBFS = 0, -10 dBFS = 100; fast attack, slow release. */
            float lvl = (db(sqrtf((float)(eo_chunk / out_n))) + 60.0f) * 2.0f;
            lvl = lvl < 0 ? 0 : lvl > 100 ? 100 : lvl;
            uint8_t prev = s_level;
            s_level = (uint8_t)(lvl > prev ? lvl : prev * 0.8f + lvl * 0.2f);
        }
    }
    emit(fill); /* the partial last frame */
    esp_codec_dev_close(s_in);
    i2s_channel_disable(s_tx); /* the close leaves TX (the clock master) running: stop the clocks */
    s_mic.ms = samples * 1000 / RATE;
    if (samples) {
        s_mic.rms_l = db(sqrtf((float)(el / samples)));
        s_mic.rms_r = db(sqrtf((float)(er / samples)));
        s_mic.rms_db = db(sqrtf((float)(eo / samples)));
        s_mic.peak_db = db(peak);
    }
    s_level = 0;
    s_mic_on = false;
    if (stop) {
        xSemaphoreGive(s_mic_done);
    }
}

/* -------------------------------------------------------------------- task */

static void dispatch(const cmd_t *c)
{
    switch (c->kind) {
    case CMD_CUE:
        play_cue(c->arg);
        break;
    case CMD_STREAM_START:
        if (s_stream_rx) {
            run_stream(c->rate);
        }
        break;
    case CMD_MIC_START:
        if (s_in) {
            run_mic();
        }
        break;
    case CMD_MIC_STOP:
        xSemaphoreGive(s_mic_done); /* nothing was running (or it already ended): release the caller */
        break;
    default:
        break; /* STREAM_STOP with no stream */
    }
}

static void audio_task(void *arg)
{
    for (;;) {
        cmd_t c;
        if (s_has_pending) {
            s_has_pending = false;
            c = s_pending;
        } else if (xQueueReceive(s_q, &c, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        dispatch(&c);
    }
}

static bool post(uint8_t kind, uint8_t arg, uint32_t rate, TickType_t wait)
{
    cmd_t c = {.kind = kind, .arg = arg, .rate = rate};
    return s_q && xQueueSend(s_q, &c, wait) == pdTRUE;
}

/* ------------------------------------------------------------------- init */

static const audio_codec_if_t *new_es7210(i2c_master_bus_handle_t bus)
{
    audio_codec_i2c_cfg_t i2c_cfg = {.port = BSP_I2C_NUM, .addr = ES7210_CODEC_DEFAULT_ADDR, .bus_handle = bus};
    const audio_codec_ctrl_if_t *ctrl = audio_codec_new_i2c_ctrl(&i2c_cfg);
    if (!ctrl) {
        return NULL;
    }
    es7210_codec_cfg_t cfg = {
        .ctrl_if = ctrl,
        .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2, /* the two MEMS mics, I2S left/right */
    };
    return es7210_codec_new(&cfg);
}

esp_err_t board_audio_init(i2c_master_bus_handle_t bus, int (*volume_cb)(void), int (*kv_cb)(const char *, int))
{
    s_volume_cb = volume_cb;
    s_kv_cb = kv_cb;
    i2s_chan_handle_t tx = NULL, rx = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    chan_cfg.dma_desc_num = DMA_DESC;
    chan_cfg.dma_frame_num = DMA_FRAMES;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, &rx), TAG, "i2s channels");
    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = BSP_I2S_MCLK,
            .bclk = BSP_I2S_SCLK,
            .ws = BSP_I2S_LCLK,
            .dout = BSP_I2S_DOUT,
            .din = BSP_I2S_DSIN,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(rx, &std), TAG, "i2s rx");
    i2s_event_callbacks_t tx_cbs = {.on_send_q_ovf = on_tx_ovf};
    i2s_event_callbacks_t rx_cbs = {.on_recv_q_ovf = on_rx_ovf};
    i2s_channel_register_event_callback(tx, &tx_cbs, NULL);
    i2s_channel_register_event_callback(rx, &rx_cbs, NULL);
    s_tx = tx;
    s_rx = rx;

    audio_codec_i2s_cfg_t i2s_cfg = {.port = I2S_NUM_0, .tx_handle = tx, .rx_handle = rx};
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

    const audio_codec_if_t *adc = new_es7210(bus);
    if (adc) {
        esp_codec_dev_cfg_t in_cfg = {.dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = adc, .data_if = data_if};
        s_in = esp_codec_dev_new(&in_cfg);
    }
    if (!s_in) {
        ESP_LOGW(TAG, "ES7210 not found: no microphone");
    }

    s_ring = heap_caps_malloc(RING_BYTES, MALLOC_CAP_SPIRAM);
    s_io = heap_caps_malloc(MIC_CHUNK * 2 * sizeof(int16_t) > RATE_MAX * CHUNK_MS / 1000 * sizeof(int16_t)
                                ? MIC_CHUNK * 2 * sizeof(int16_t)
                                : RATE_MAX * CHUNK_MS / 1000 * sizeof(int16_t),
                            MALLOC_CAP_SPIRAM);
    s_frame = heap_caps_malloc(MIC_FRAME * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(s_ring && s_io && s_frame, ESP_ERR_NO_MEM, TAG, "buffers");

    build_cues();
    s_q = xQueueCreate(8, sizeof(cmd_t));
    s_mic_done = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_q && s_mic_done, ESP_ERR_NO_MEM, TAG, "queue");
    /* The stack lives in PSRAM: the task never runs from a flash-disabled context. */
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCoreWithCaps(audio_task, "audio", AUDIO_STACK, NULL, 6, NULL, 0,
                                                        MALLOC_CAP_SPIRAM) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task");
    ESP_LOGI(TAG, "ready: cues %u/%u/%u samples, mic %s", (unsigned)s_cues[1].samples, (unsigned)s_cues[2].samples,
             (unsigned)s_cues[3].samples, s_in ? "ES7210" : "none");
    return ESP_OK;
}

/* -------------------------------------------------------------- public API */

void board_audio_play(pebble_sound_t s)
{
    uint8_t c = (uint8_t)s;
    if (c > PEBBLE_SOUND_NONE && c <= PEBBLE_SOUND_ERROR && !s_mic_req && !s_stream_rx) {
        post(CMD_CUE, c, 0, 0); /* dropped if the queue is full */
    }
}

uint32_t board_audio_played(void)
{
    return s_played;
}

bool board_audio_has_mic(void)
{
    return s_in != NULL;
}

void board_audio_set_sink(bool (*sink)(const void *pcm, size_t len))
{
    s_sink = sink;
}

bool board_audio_mic(bool on)
{
    if (!s_in) {
        return false;
    }
    if (on) {
        if (s_mic_req) {
            return true;
        }
        s_stream_rx = false; /* half duplex: stop any playback */
        s_mic_req = true;
        if (!post(CMD_MIC_START, 0, 0, pdMS_TO_TICKS(50))) {
            s_mic_req = false;
            return false;
        }
        return true;
    }
    if (!s_mic_req) {
        return true;
    }
    s_mic_req = false;
    xSemaphoreTake(s_mic_done, 0);
    /* Wait until the last frame is queued, so the caller's voice.end follows the audio. */
    if (post(CMD_MIC_STOP, 0, 0, pdMS_TO_TICKS(50))) {
        xSemaphoreTake(s_mic_done, pdMS_TO_TICKS(300));
    }
    return true;
}

uint8_t board_audio_mic_level(void)
{
    return s_mic_on ? s_level : 0;
}

void board_audio_stream(bool on, uint32_t rate)
{
    if (on) {
        if (s_mic_req || rate < RATE_MIN || rate > RATE_MAX) {
            return;
        }
        s_stream_rx = true; /* binary frames from now on go to the ring */
        post(CMD_STREAM_START, 0, rate, pdMS_TO_TICKS(20));
    } else {
        bool was = s_stream_rx;
        s_stream_rx = false;
        if (was || rate) {
            post(CMD_STREAM_STOP, rate ? 1 : 0, 0, pdMS_TO_TICKS(20));
        }
    }
}

void board_audio_json(cJSON *a)
{
    cJSON_AddNumberToObject(a, "played", s_played);
    cJSON *m = cJSON_AddObjectToObject(a, "mic");
    cJSON_AddBoolToObject(m, "ok", s_in != NULL);
    cJSON_AddBoolToObject(m, "on", s_mic_on);
    cJSON_AddNumberToObject(m, "rate", RATE);
    cJSON_AddNumberToObject(m, "captures", s_mic.captures);
    cJSON_AddNumberToObject(m, "frames", s_mic.frames);
    cJSON_AddNumberToObject(m, "drops", s_mic.drops);
    cJSON_AddNumberToObject(m, "ms", s_mic.ms);
    cJSON_AddNumberToObject(m, "first_ms", s_mic.first_ms);
    cJSON_AddNumberToObject(m, "ch", s_mic.ch);
    cJSON_AddNumberToObject(m, "rms_l_db", roundf(s_mic.rms_l * 10) / 10);
    cJSON_AddNumberToObject(m, "rms_r_db", roundf(s_mic.rms_r * 10) / 10);
    cJSON_AddNumberToObject(m, "rms_db", roundf(s_mic.rms_db * 10) / 10);
    cJSON_AddNumberToObject(m, "peak_db", roundf(s_mic.peak_db * 10) / 10);
    cJSON_AddNumberToObject(m, "clips", s_mic.clips);
    cJSON_AddNumberToObject(m, "rx_ovf", s_mic.rx_ovf);
    cJSON_AddNumberToObject(m, "errors", s_mic.errors);
    cJSON *s = cJSON_AddObjectToObject(a, "stream");
    cJSON_AddBoolToObject(s, "rx", s_stream_rx);
    cJSON_AddNumberToObject(s, "streams", s_st.streams);
    cJSON_AddNumberToObject(s, "bytes_in", s_st.bytes_in);
    cJSON_AddNumberToObject(s, "dropped", s_st.dropped);
    cJSON_AddNumberToObject(s, "overflow", s_st.overflow);
    cJSON_AddNumberToObject(s, "underruns", s_st.underruns);
    cJSON_AddNumberToObject(s, "dma_underflow", s_st.dma_underflow);
    cJSON_AddNumberToObject(s, "played_ms", s_st.played_ms);
    cJSON_AddNumberToObject(s, "first_ms", s_st.first_ms);
}
