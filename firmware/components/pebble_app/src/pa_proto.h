/*
 * Protocol v1 (docs/protocol.md): decode bridge frames into the model, encode device frames.
 * Pure C + cJSON. Forward compatible: unknown frames/fields are ignored, unknown enum values
 * map to neutral defaults, oversized or malformed input is rejected without side effects.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pa_model.h"
#include "pebble_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PA_PROTO_VERSION   1
#define PA_MAX_FRAME_BYTES (16 * 1024) /* protocol.md: bridge MUST keep frames <= 16 KiB */
#define PA_TX_BUF          320         /* every device -> bridge frame fits in this */

typedef enum {
    PA_RX_OK = 0,      /* handled */
    PA_RX_IGNORED,     /* well-formed but unknown/irrelevant frame type */
    PA_RX_TOO_LARGE,
    PA_RX_BAD_JSON,
    PA_RX_BAD_FRAME,   /* JSON but not an object / no "t" */
} pa_rx_result_t;

typedef enum {
    PA_FRAME_NONE = 0,
    PA_FRAME_HELLO,
    PA_FRAME_STATE,
    PA_FRAME_TASK,
    PA_FRAME_TASK_DEL,
    PA_FRAME_QUOTA,
    PA_FRAME_NOTIFY,
    PA_FRAME_PING,
    PA_FRAME_OTA,
    PA_FRAME_SETTINGS,
    PA_FRAME_RESPOND_RESULT,
    PA_FRAME_VOICE_TRANSCRIPT, /* v1.2 */
    PA_FRAME_VOICE_REPLY,
    PA_FRAME_VOICE_RESULT,
    PA_FRAME_AUDIO_START,
    PA_FRAME_AUDIO_END,
} pa_frame_t;

/* Decode one frame and apply it to `m`. `kind` (optional) receives the frame type.
 * A `ping` is answered by the caller (see pa_proto_fmt_pong). */
pa_rx_result_t pa_proto_handle(pa_model_t *m, const char *json, size_t len, uint32_t uptime_ms,
                               pa_frame_t *kind);

/* Enum parsers (exposed for tests). Unknown → neutral value. */
pa_phase_t pa_proto_phase(const char *s);
pa_nkind_t pa_proto_nkind(const char *s);
pa_level_t pa_proto_level(const char *s);
pa_vintent_t pa_proto_vintent(const char *s);
const char *pa_proto_vintent_name(pa_vintent_t i); /* "auto" for PA_VI_NONE */

/* Device → bridge encoders. Return length written (excluding NUL) or 0 if it did not fit. */
/* `uid`/`gen`: transport v2 enrollment (32 hex device_id, generation); NULL or invalid = v1 hello. */
size_t pa_proto_fmt_hello(char *buf, size_t n, const pebble_board_info_t *info, const char *device_id,
                          const char *uid, uint32_t gen);
size_t pa_proto_fmt_pong(char *buf, size_t n);
size_t pa_proto_fmt_ack(char *buf, size_t n, const char *notify_id);
size_t pa_proto_fmt_focus(char *buf, size_t n, const char *task_id_or_null);
/* `respond` (only for a request that carried `options` and an `offer`, which it echoes). */
size_t pa_proto_fmt_respond(char *buf, size_t n, const char *task_id, const char *request_id, const char *option_id,
                            const char *offer);
size_t pa_proto_fmt_status(char *buf, size_t n, int batt, bool charging, int rssi, uint32_t uptime_s);
/* v1.2 voice. `mode` is an intent or PA_VI_NONE for "auto"; task and project may be NULL. */
size_t pa_proto_fmt_voice_start(char *buf, size_t n, const char *id, pa_vintent_t mode, const char *task);
size_t pa_proto_fmt_voice_end(char *buf, size_t n, const char *id, bool cancel);
/* `offer` (optional) echoes the transcript's single-use offer. */
size_t pa_proto_fmt_voice_confirm(char *buf, size_t n, const char *id, const char *action, const char *project,
                                  const char *offer);

#ifdef __cplusplus
}
#endif
