/* SPDX-License-Identifier: MIT */
#include "pa_util.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

size_t pa_utf8_next(const char *s, uint32_t *cp)
{
    const unsigned char *u = (const unsigned char *)s;
    uint32_t c = u[0];
    size_t len;
    uint32_t min;

    if (c < 0x80) {
        *cp = c;
        return 1;
    } else if ((c & 0xE0) == 0xC0) {
        len = 2; c &= 0x1F; min = 0x80;
    } else if ((c & 0xF0) == 0xE0) {
        len = 3; c &= 0x0F; min = 0x800;
    } else if ((c & 0xF8) == 0xF0) {
        len = 4; c &= 0x07; min = 0x10000;
    } else {
        *cp = 0xFFFD;
        return 1;
    }
    for (size_t i = 1; i < len; i++) {
        if ((u[i] & 0xC0) != 0x80) {
            *cp = 0xFFFD;
            return i; /* resync at the offending byte (also stops at NUL) */
        }
        c = (c << 6) | (u[i] & 0x3F);
    }
    if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
        c = 0xFFFD;
    }
    *cp = c;
    return len;
}

void pa_strlcpy_utf8(char *dst, const char *src, size_t n)
{
    if (n == 0) {
        return;
    }
    size_t o = 0;
    if (src) {
        while (*src) {
            uint32_t cp;
            size_t len = pa_utf8_next(src, &cp);
            if (cp == 0xFFFD) {
                /* Invalid sequence: emit '?' and skip it. A literal U+FFFD (3 bytes) is kept as '?' too. */
                if (o + 1 >= n) {
                    break;
                }
                dst[o++] = '?';
            } else if (cp < 0x20 || cp == 0x7F) {
                if (o + 1 >= n) {
                    break;
                }
                dst[o++] = ' ';
            } else {
                if (o + len >= n) {
                    break;
                }
                memcpy(dst + o, src, len);
                o += len;
            }
            src += len;
        }
    }
    dst[o] = '\0';
}

bool pa_json_escape(char *dst, size_t n, const char *src)
{
    size_t o = 0;
    if (n == 0) {
        return false;
    }
    for (; src && *src; src++) {
        unsigned char c = (unsigned char)*src;
        char tmp[8];
        const char *rep = NULL;
        size_t rl = 1;
        switch (c) {
        case '"': rep = "\\\""; rl = 2; break;
        case '\\': rep = "\\\\"; rl = 2; break;
        case '\n': rep = "\\n"; rl = 2; break;
        case '\r': rep = "\\r"; rl = 2; break;
        case '\t': rep = "\\t"; rl = 2; break;
        default:
            if (c < 0x20) {
                snprintf(tmp, sizeof(tmp), "\\u%04x", c);
                rep = tmp;
                rl = 6;
            }
            break;
        }
        if (o + rl >= n) {
            dst[o] = '\0';
            return false;
        }
        if (rep) {
            memcpy(dst + o, rep, rl);
        } else {
            dst[o] = (char)c;
        }
        o += rl;
    }
    dst[o] = '\0';
    return true;
}

void pa_fmt_duration(char *dst, size_t n, int64_t secs)
{
    if (secs < 0) {
        secs = 0;
    }
    if (secs < 60) {
        snprintf(dst, n, "%ds", (int)secs);
    } else if (secs < 3600) {
        snprintf(dst, n, "%dm", (int)(secs / 60));
    } else if (secs < 86400) {
        snprintf(dst, n, "%dh %02dm", (int)(secs / 3600), (int)((secs % 3600) / 60));
    } else {
        snprintf(dst, n, "%dd %dh", (int)(secs / 86400), (int)((secs % 86400) / 3600));
    }
}

void pa_fmt_duration_short(char *dst, size_t n, int64_t secs)
{
    if (secs < 0) {
        secs = 0;
    }
    if (secs < 60) {
        snprintf(dst, n, "%ds", (int)secs);
    } else if (secs < 3600) {
        snprintf(dst, n, "%dm", (int)(secs / 60));
    } else if (secs < 86400) {
        snprintf(dst, n, "%dh", (int)(secs / 3600));
    } else {
        snprintf(dst, n, "%dd", (int)(secs / 86400));
    }
}
