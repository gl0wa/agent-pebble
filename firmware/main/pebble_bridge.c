/*
 * Bridge WebSocket client (docs/protocol.md): resolve the bridge (mDNS _agentpebble._tcp or a
 * configured host:port), connect to ws://host:port/device with a bearer token, reassemble large
 * frames and hand them to the app core under the LVGL lock. The app core produces hello, pong,
 * status, ack and focus itself (hal->send); the platform only adds rate-limited `log` frames.
 *
 * One manager task owns the client. Sends from other tasks (the UI, the log hook, the microphone)
 * only enqueue, so the UI never blocks on the network and the WS task never waits for the UI thread
 * to send. Text and binary frames share one FIFO, so voice.start / PCM / voice.end stay in order.
 *
 * Voice (v1.2): binary frames from the bridge are PCM for the current audio stream and go straight
 * to the board's player (pebble_board_audio_rx), which drops them unless a stream is active.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdarg.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "mdns.h"
#include "lvgl.h"
#include "pebble_board.h"
#include "pebble_platform.h"

#define MAX_FRAME          (32 * 1024) /* protocol max is 16 KiB; leave headroom */
#define WS_BUFFER          4096
#define RX_SILENCE_MS      45000
#define TX_QUEUE_LEN       32     /* 16 text frames + ~0.6 s of 40 ms mic frames */
#define TX_BIN_MAX         4096   /* protocol: binary frames <= 4096 bytes */
#define LOG_TOKENS_MAX     5      /* log frames: burst of 5 ... */
#define LOG_TOKEN_EVERY_MS 2000   /* ... then one per 2 s */
#define AUTH_RETRY_S       60

#define EV_CONNECTED    BIT0
#define EV_DISCONNECTED BIT1
#define EV_AUTH_FAILED  BIT2
#define EV_RESTART      BIT3
#define EV_TX           BIT4 /* a frame was queued for sending */

static const char *TAG = "bridge";

typedef struct {
    size_t len;
    bool bin;
    char data[]; /* NUL-terminated (text) */
} tx_msg_t;

static EventGroupHandle_t s_ev;
static QueueHandle_t s_txq;
static esp_websocket_client_handle_t s_client;
static volatile bool s_connected;
static volatile int64_t s_last_rx_us;
static vprintf_like_t s_orig_vprintf;
static struct {
    uint32_t tx_frames, tx_bytes, tx_drops, rx_frames, rx_bytes;
} s_bin;

/* Frame reassembly (touched only by the WS client task). */
static char *s_rx;
static size_t s_rx_len, s_rx_cap;

static void set_detail(pebble_conn_state_t st, const char *fmt, ...)
{
    char buf[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    pebble_ui_connection(st, buf);
}

/* ------------------------------------------------------------------ sending */

static bool enqueue_msg(const void *data, size_t len, bool bin)
{
    if (!s_txq) {
        return false;
    }
    /* Binary (audio) frames in PSRAM: small mallocs default to internal RAM, which is scarce. */
    tx_msg_t *m = bin ? heap_caps_malloc(sizeof(tx_msg_t) + len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                      : malloc(sizeof(tx_msg_t) + len + 1);
    if (!m) {
        return false;
    }
    m->len = len;
    m->bin = bin;
    memcpy(m->data, data, len);
    m->data[len] = 0;
    bool queued = xQueueSend(s_txq, &m, 0) == pdTRUE;
    if (queued && s_ev) {
        xEventGroupSetBits(s_ev, EV_TX);
    }
    if (!queued) {
        free(m);
        return false;
    }
    return true;
}

static bool enqueue(const char *json, size_t len)
{
    return enqueue_msg(json, len, false);
}

bool pebble_bridge_send(const char *json, size_t len)
{
    return s_connected && enqueue(json, len);
}

bool pebble_bridge_send_bin(const void *data, size_t len)
{
    bool ok = s_connected && len <= TX_BIN_MAX && enqueue_msg(data, len, true);
    if (!ok) {
        s_bin.tx_drops++;
    }
    return ok;
}

void pebble_bridge_json(cJSON *o)
{
    cJSON *b = cJSON_AddObjectToObject(o, "ws_bin");
    cJSON_AddNumberToObject(b, "tx_frames", s_bin.tx_frames);
    cJSON_AddNumberToObject(b, "tx_bytes", s_bin.tx_bytes);
    cJSON_AddNumberToObject(b, "tx_drops", s_bin.tx_drops);
    cJSON_AddNumberToObject(b, "rx_frames", s_bin.rx_frames);
    cJSON_AddNumberToObject(b, "rx_bytes", s_bin.rx_bytes);
    cJSON_AddNumberToObject(b, "txq_free", s_txq ? uxQueueSpacesAvailable(s_txq) : 0);
}

bool pebble_bridge_connected(void)
{
    return s_connected;
}

static void send_json(cJSON *obj)
{
    char *s = cJSON_PrintUnformatted(obj);
    if (s) {
        enqueue(s, strlen(s));
        cJSON_free(s);
    }
    cJSON_Delete(obj);
}

/* ---------------------------------------------------------------- receiving */

/* Platform-level look at a frame before the app sees it: clock and rollback handshake.
 * The app core itself answers ping and sends hello/status/ack/focus through hal->send. */
static void inspect_frame(const char *json, size_t len)
{
    if (len > 1024) {
        return; /* state frames: nothing for the platform */
    }
    cJSON *o = cJSON_ParseWithLength(json, len);
    if (!o) {
        return;
    }
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(o, "t");
    const cJSON *now = cJSON_GetObjectItemCaseSensitive(o, "now");
    if (cJSON_IsNumber(now)) {
        pebble_set_time_from_bridge((int64_t)now->valuedouble);
    }
    if (cJSON_IsString(t)) {
        if (strcmp(t->valuestring, "hello") == 0) {
            ESP_LOGI(TAG, "bridge hello");
            pebble_mark_app_valid("bridge handshake");
        }
    }
    cJSON_Delete(o);
}

static void deliver(const char *json, size_t len)
{
    s_last_rx_us = esp_timer_get_time();
    inspect_frame(json, len);
    pebble_lvgl_lock();
    pebble_app_on_message(json, len);
    pebble_lvgl_unlock();
}

static bool rx_reserve(size_t need)
{
    if (need > MAX_FRAME) {
        return false;
    }
    if (need <= s_rx_cap) {
        return true;
    }
    size_t cap = need < 4096 ? 4096 : need;
    char *p = heap_caps_realloc(s_rx, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) {
        return false;
    }
    s_rx = p;
    s_rx_cap = cap;
    return true;
}

static void on_data(const esp_websocket_event_data_t *d)
{
    static bool in_msg, in_bin, overflow;

    s_last_rx_us = esp_timer_get_time();
    if (d->op_code == WS_TRANSPORT_OPCODES_BINARY && d->payload_offset == 0) {
        in_bin = true; /* new binary message: PCM for the audio stream */
        in_msg = false;
        s_bin.rx_frames++;
    } else if (d->op_code == WS_TRANSPORT_OPCODES_TEXT && d->payload_offset == 0) {
        in_msg = true; /* new text message */
        in_bin = false;
        overflow = false;
        s_rx_len = 0;
    } else if (d->op_code != WS_TRANSPORT_OPCODES_CONT && d->op_code != WS_TRANSPORT_OPCODES_TEXT &&
               d->op_code != WS_TRANSPORT_OPCODES_BINARY) {
        return; /* ping/pong/close: handled by the client */
    }
    if (in_bin) {
        /* Pieces of any size (and odd lengths) are fine: the player buffers bytes. */
        if (d->data_len > 0) {
            s_bin.rx_bytes += d->data_len;
            pebble_board_audio_rx((const uint8_t *)d->data_ptr, d->data_len);
        }
        if (d->payload_offset + d->data_len >= d->payload_len && d->fin) {
            in_bin = false;
        }
        return;
    }
    if (!in_msg) {
        return;
    }
    if (!overflow && d->data_len > 0) {
        if (rx_reserve(s_rx_len + d->data_len)) {
            memcpy(s_rx + s_rx_len, d->data_ptr, d->data_len);
            s_rx_len += d->data_len;
        } else {
            overflow = true;
        }
    }
    /* A WS frame is delivered in buffer-sized pieces; a message may also span several frames. */
    bool frame_done = d->payload_offset + d->data_len >= d->payload_len;
    if (frame_done && d->fin) {
        in_msg = false;
        if (overflow) {
            ESP_LOGW(TAG, "dropped oversized frame");
        } else if (s_rx_len) {
            deliver(s_rx, s_rx_len);
        }
        s_rx_len = 0;
    }
}

static void ws_event(void *arg, esp_event_base_t base, int32_t id, void *event_data)
{
    esp_websocket_event_data_t *d = event_data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        s_connected = true;
        s_last_rx_us = esp_timer_get_time();
        xEventGroupSetBits(s_ev, EV_CONNECTED);
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
        s_connected = false;
        xEventGroupSetBits(s_ev, EV_DISCONNECTED);
        break;
    case WEBSOCKET_EVENT_ERROR:
        if (d && d->error_handle.esp_ws_handshake_status_code == 401) {
            xEventGroupSetBits(s_ev, EV_AUTH_FAILED);
        } else if (d && d->error_handle.esp_ws_handshake_status_code) {
            ESP_LOGW(TAG, "handshake HTTP %d", d->error_handle.esp_ws_handshake_status_code);
        }
        s_connected = false;
        xEventGroupSetBits(s_ev, EV_DISCONNECTED);
        break;
    case WEBSOCKET_EVENT_DATA:
        on_data(d);
        break;
    default:
        break;
    }
}

/* --------------------------------------------------------------- resolving */

typedef struct {
    char host[64];
    uint16_t port;
    char path[32];
} target_t;

static bool resolve(const pebble_cfg_t *cfg, target_t *t)
{
    strlcpy(t->path, "/device", sizeof(t->path));
    if (strcmp(cfg->bridge, "auto") != 0) {
        const char *colon = strrchr(cfg->bridge, ':');
        size_t hl = colon - cfg->bridge;
        if (hl >= sizeof(t->host)) {
            return false;
        }
        memcpy(t->host, cfg->bridge, hl);
        t->host[hl] = 0;
        t->port = atoi(colon + 1);
        return true;
    }

    mdns_result_t *res = NULL;
    if (mdns_query_ptr("_agentpebble", "_tcp", 3000, 4, &res) != ESP_OK || !res) {
        return false;
    }
    bool found = false;
    for (mdns_result_t *r = res; r && !found; r = r->next) {
        for (mdns_ip_addr_t *a = r->addr; a; a = a->next) {
            if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                snprintf(t->host, sizeof(t->host), IPSTR, IP2STR(&a->addr.u_addr.ip4));
                t->port = r->port;
                for (size_t i = 0; i < r->txt_count; i++) {
                    if (strcmp(r->txt[i].key, "path") == 0 && r->txt[i].value && r->txt[i].value[0] == '/') {
                        strlcpy(t->path, r->txt[i].value, sizeof(t->path));
                    }
                }
                found = true;
                break;
            }
        }
    }
    mdns_query_results_free(res);
    return found;
}

/* ------------------------------------------------------------ log forwarding */

static int log_hook(const char *fmt, va_list ap)
{
    va_list copy;
    va_copy(copy, ap);
    int r = s_orig_vprintf(fmt, ap);

    static int64_t last_refill_us;
    static int tokens = LOG_TOKENS_MAX;
    if (s_connected && !xPortInIsrContext() && fmt && (fmt[0] == 'E' || fmt[0] == 'W' || fmt[0] == '\033')) {
        char line[160];
        vsnprintf(line, sizeof(line), fmt, copy);
        /* Format: [color]L (time) tag: msg[color]\n */
        char *p = line;
        if (*p == '\033') {
            p = strchr(p, 'm');
            p = p ? p + 1 : line;
        }
        char lvl = *p;
        int64_t now = esp_timer_get_time();
        if (now - last_refill_us > LOG_TOKEN_EVERY_MS * 1000LL) {
            last_refill_us = now;
            if (tokens < LOG_TOKENS_MAX) {
                tokens++;
            }
        }
        char *tag = strchr(p, ')');
        char *msg = tag ? strstr(tag, ": ") : NULL;
        if ((lvl == 'E' || lvl == 'W') && tag && msg && tokens > 0) {
            tokens--;
            tag += 2;
            *msg = 0;
            msg += 2;
            char *end = strchr(msg, '\033');
            if (!end) {
                end = strchr(msg, '\n');
            }
            if (end) {
                *end = 0;
            }
            cJSON *o = cJSON_CreateObject();
            if (o) {
                char l[2] = {lvl, 0};
                cJSON_AddStringToObject(o, "t", "log");
                cJSON_AddStringToObject(o, "lvl", l);
                cJSON_AddStringToObject(o, "tag", tag);
                cJSON_AddStringToObject(o, "msg", msg);
                send_json(o);
            }
        }
    }
    va_end(copy);
    return r;
}

/* ------------------------------------------------------------- manager task */

static void drain_tx(void)
{
    tx_msg_t *m;
    while (xQueueReceive(s_txq, &m, 0) == pdTRUE) {
        if (s_client && s_connected) {
            int r = m->bin ? esp_websocket_client_send_bin(s_client, m->data, m->len, pdMS_TO_TICKS(2000))
                           : esp_websocket_client_send_text(s_client, m->data, m->len, pdMS_TO_TICKS(2000));
            if (r < 0) {
                ESP_LOGW(TAG, "send failed");
            } else if (m->bin) {
                s_bin.tx_frames++;
                s_bin.tx_bytes += m->len;
            }
        }
        free(m);
    }
}

static void wait_restart_or(uint32_t seconds)
{
    xEventGroupWaitBits(s_ev, EV_RESTART, pdTRUE, pdFALSE, pdMS_TO_TICKS(seconds * 1000));
}

static void run_session(const target_t *t, const char *token, bool *auth_failed)
{
    char uri[128];
    snprintf(uri, sizeof(uri), "ws://%s:%u%s", t->host, t->port, t->path);
    char headers[100];
    snprintf(headers, sizeof(headers), "Authorization: Bearer %s\r\n", token);

    esp_websocket_client_config_t cfg = {
        .uri = uri,
        .headers = headers,
        .buffer_size = WS_BUFFER,
        .task_stack = 6144,
        .disable_auto_reconnect = true,
        .network_timeout_ms = 10000,
        .ping_interval_sec = 20,
        .pingpong_timeout_sec = 45,
    };
    xEventGroupClearBits(s_ev, EV_CONNECTED | EV_DISCONNECTED | EV_AUTH_FAILED);
    s_client = esp_websocket_client_init(&cfg);
    memset(headers, 0, sizeof(headers));
    if (!s_client) {
        return;
    }
    esp_websocket_register_events(s_client, WEBSOCKET_EVENT_ANY, ws_event, NULL);
    esp_websocket_client_start(s_client);

    bool announced = false;
    for (;;) {
        /* EV_CONNECTED stays set for the whole session, so wait on it only until it has been seen:
         * waiting on a bit that is already set returns at once and turned this loop into a busy spin
         * at priority 5, starving the LVGL task (2-7 s per frame while a bridge was connected). */
        EventBits_t wait = EV_DISCONNECTED | EV_AUTH_FAILED | EV_RESTART | EV_TX | (announced ? 0 : EV_CONNECTED);
        EventBits_t b = xEventGroupWaitBits(s_ev, wait, pdFALSE, pdFALSE, pdMS_TO_TICKS(100));
        xEventGroupClearBits(s_ev, EV_TX);
        if (b & EV_AUTH_FAILED) {
            *auth_failed = true;
            break;
        }
        if (b & (EV_DISCONNECTED | EV_RESTART)) {
            break;
        }
        if ((b & EV_CONNECTED) && !announced) {
            announced = true;
            ESP_LOGI(TAG, "connected to %s:%u", t->host, t->port);
            set_detail(PEBBLE_CONN_CONNECTED, "%s", t->host);
        }
        drain_tx();
        int64_t now = esp_timer_get_time();
        if (announced && now - s_last_rx_us > RX_SILENCE_MS * 1000LL) {
            ESP_LOGW(TAG, "no frame for %d s, reconnecting", RX_SILENCE_MS / 1000);
            break;
        }
    }
    s_connected = false;
    esp_websocket_client_destroy(s_client);
    s_client = NULL;
    drain_tx(); /* free anything queued for the dead connection */
}

static void bridge_task(void *arg)
{
    uint32_t backoff = 0;
    for (;;) {
        xEventGroupClearBits(s_ev, EV_RESTART);
        pebble_cfg_t cfg;
        pebble_config_get(&cfg);
        memset(cfg.pass, 0, sizeof(cfg.pass));

        if (pebble_ble_prov_active()) { /* BLE provisioning owns Wi-Fi and the RAM; it restarts us */
            memset(&cfg, 0, sizeof(cfg));
            wait_restart_or(5);
            continue;
        }
        if (!cfg.ssid[0] || !cfg.token[0]) {
            pebble_ui_connection(PEBBLE_CONN_NO_WIFI, "not provisioned");
            wait_restart_or(3600);
            continue;
        }
        if (!pebble_net_has_ip()) {
            pebble_ui_connection(PEBBLE_CONN_NO_WIFI, cfg.ssid);
            pebble_net_wait_ip(1000);
            continue;
        }

        target_t t;
        bool is_auto = strcmp(cfg.bridge, "auto") == 0;
        pebble_ui_connection(PEBBLE_CONN_SEARCHING, is_auto ? "mDNS" : cfg.bridge);
        bool auth_failed = false;
        if (resolve(&cfg, &t)) {
            set_detail(PEBBLE_CONN_CONNECTING, "%s:%u", t.host, t.port);
            int64_t started = esp_timer_get_time();
            run_session(&t, cfg.token, &auth_failed);
            if (esp_timer_get_time() - started > 60 * 1000000LL) {
                backoff = 0; /* it was a real session, not a failing connect */
            }
        } else {
            ESP_LOGI(TAG, "no bridge found (%s)", is_auto ? "mDNS" : cfg.bridge);
        }
        memset(&cfg, 0, sizeof(cfg));

        if (auth_failed) {
            ESP_LOGW(TAG, "bridge rejected the token (401)");
            pebble_ui_connection(PEBBLE_CONN_AUTH_FAILED, "re-pair");
            wait_restart_or(AUTH_RETRY_S);
            continue;
        }
        backoff = backoff ? backoff * 2 : 1;
        if (backoff > 30) {
            backoff = 30;
        }
        wait_restart_or(backoff);
    }
}

void pebble_bridge_start(void)
{
    s_ev = xEventGroupCreate();
    s_txq = xQueueCreate(TX_QUEUE_LEN, sizeof(tx_msg_t *));
    s_orig_vprintf = esp_log_set_vprintf(log_hook);
    xTaskCreate(bridge_task, "bridge", 6144, NULL, 5, NULL);
}

void pebble_bridge_restart(void)
{
    if (s_ev) {
        xEventGroupSetBits(s_ev, EV_RESTART);
    }
}
