/*
 * Small string and time helpers shared by the protocol, model and UI.
 * Pure C: no LVGL, no allocation. SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Copy `src` (NUL-terminated or NULL) into `dst[n]`, truncating at a UTF-8 code point boundary
 * and replacing control characters and invalid UTF-8 with spaces / U+FFFD-free '?' bytes.
 * Always NUL-terminates when n > 0. */
void pa_strlcpy_utf8(char *dst, const char *src, size_t n);

/* Decode one UTF-8 code point from `s`; returns bytes consumed (>= 1), stores 0xFFFD on error. */
size_t pa_utf8_next(const char *s, uint32_t *cp);

/* Escape `src` as the inside of a JSON string into dst[n]. Returns false if it did not fit. */
bool pa_json_escape(char *dst, size_t n, const char *src);

/* "45s", "12m", "1h 05m", "3d 4h". secs < 0 is treated as 0. */
void pa_fmt_duration(char *dst, size_t n, int64_t secs);

/* Compact variant for tight rows: "45s", "12m", "1h", "3d". */
void pa_fmt_duration_short(char *dst, size_t n, int64_t secs);

#ifdef __cplusplus
}
#endif
