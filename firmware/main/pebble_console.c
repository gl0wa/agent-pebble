/*
 * USB console line protocol (docs/provisioning.md). Log output shares the port, so every reply is
 * a single line starting with PEBBLE_OK or PEBBLE_ERR, written in one call so it cannot interleave.
 * A leading newline ends any partial log line, so the marker starts its own line.
 *
 *   pebble.info | pebble.provision {json} | pebble.enroll {json} | pebble.confirm | pebble.forget
 *   pebble.reboot | pebble.ble | pebble.bench | pebble.selftest   (the last two: development helpers)
 *
 * pebble.provision sets Wi-Fi (and the bridge address) only. pebble.enroll (transport v2) commits the
 * whole device record in one NVS write and answers PEBBLE_OK {"device_id":…,"gen":…} only after the
 * commit; the same gen again is idempotent, a lower gen is rejected. pebble.confirm marks a freshly
 * updated image as locally confirmed (as does a successful enroll): the USB link is the local proof.
 *
 * Secrets in provision/enroll lines are wiped from memory after use and never echoed or logged.
 *
 * SPDX-License-Identifier: MIT
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <unistd.h>
#include "pebble_platform.h"

#define CMD_LINE_MAX 768


static void reply(bool ok, const char *body)
{
    size_t n = strlen(body) + 16;
    char *line = malloc(n);
    if (!line) {
        return;
    }
    int len = snprintf(line, n, "\n%s %s\n", ok ? "PEBBLE_OK" : "PEBBLE_ERR", body);
    fwrite(line, 1, len, stdout);
    fflush(stdout);
    free(line);
}

static void reply_owned(char *json)
{
    if (json) {
        reply(true, json);
        free(json);
    } else {
        reply(false, "out of memory");
    }
}

static void wipe_json(cJSON *obj)
{
    for (cJSON *it = obj ? obj->child : NULL; it; it = it->next) {
        if (cJSON_IsString(it)) {
            memset(it->valuestring, 0, strlen(it->valuestring));
        }
    }
}

static void enroll(const char *args)
{
    cJSON *obj = args ? cJSON_Parse(args) : NULL;
    if (!cJSON_IsObject(obj)) {
        reply(false, "expected a JSON object");
    } else {
        const char *err = "failed";
        bool same = false;
        if (pebble_config_enroll(obj, &same, &err) == ESP_OK) {
            char dev[33], body[80];
            pebble_config_ids(dev, NULL);
            snprintf(body, sizeof(body), "{\"device_id\":\"%s\",\"gen\":%" PRIu32 "}", dev, pebble_config_gen());
            reply(true, body); /* only after the commit */
            pebble_ota_local_confirm("usb enroll");
            if (!same) {
                pebble_net_reconfigure();
                pebble_bridge_restart();
            }
        } else {
            reply(false, err);
        }
    }
    wipe_json(obj);
    cJSON_Delete(obj);
}

static void handle(char *line)
{
    char *args = strchr(line, ' ');
    if (args) {
        *args++ = 0;
        while (*args == ' ') {
            args++;
        }
    }
    if (strcmp(line, "pebble.info") == 0) {
        reply_owned(pebble_info_json(false));
    } else if (strcmp(line, "pebble.provision") == 0 || strcmp(line, "pebble.wifi") == 0) {
        cJSON *obj = args ? cJSON_Parse(args) : NULL;
        if (!cJSON_IsObject(obj)) {
            reply(false, "expected a JSON object");
        } else {
            const char *err = "failed";
            bool profiles = strcmp(line, "pebble.wifi") == 0;
            if ((profiles ? pebble_config_wifi(obj, &err) : pebble_config_provision(obj, &err)) == ESP_OK) {
                reply(true, "{}");
                pebble_net_reconfigure();
                pebble_bridge_restart();
            } else {
                reply(false, err);
            }
        }
        wipe_json(obj); /* secrets held by cJSON */
        cJSON_Delete(obj);
    } else if (strcmp(line, "pebble.enroll") == 0) {
        enroll(args);
    } else if (strcmp(line, "pebble.confirm") == 0) {
        pebble_ota_local_confirm("usb console");
        reply(true, "{}");
    } else if (strcmp(line, "pebble.forget") == 0) {
        pebble_config_forget();
        reply(true, "{}");
        pebble_net_reconfigure();
        pebble_bridge_restart();
    } else if (strcmp(line, "pebble.ble") == 0) {
        char body[32];
        snprintf(body, sizeof(body), "{\"ble\":\"%s\"}", pebble_ble_prov_request());
        reply(true, body);
    } else if (strcmp(line, "pebble.reboot") == 0) {
        reply(true, "{}");
        pebble_reboot_later(200);
    } else if (strcmp(line, "pebble.bench") == 0) {
        reply_owned(pebble_debug_bench());
    } else if (strcmp(line, "pebble.selftest") == 0) {
        reply_owned(pebble_debug_flash_selftest());
    } else {
        reply(false, "unknown command");
    }
}

static void console_task(void *arg)
{
    char *line = malloc(CMD_LINE_MAX + 1);
    size_t len = 0;
    bool overflow = false;
    uint8_t buf[64];
    int fd = fileno(stdin);
    for (;;) {
        /* Driver-less USB-Serial/JTAG reads never block and return what the RX FIFO holds. */
        int n = read(fd, buf, sizeof(buf));
        if (n <= 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        for (int i = 0; i < n; i++) {
            char c = (char)buf[i];
            if (c == '\r') {
                continue;
            }
            if (c != '\n') {
                if (len < CMD_LINE_MAX) {
                    line[len++] = c;
                } else {
                    overflow = true;
                }
                continue;
            }
            line[len] = 0;
            if (overflow) {
                reply(false, "line too long");
            } else if (strncmp(line, "pebble.", 7) == 0) {
                handle(line);
            }
            memset(line, 0, len);
            len = 0;
            overflow = false;
        }
    }
}

/*
 * The console stays on the default (driver-less) USB-Serial/JTAG VFS and polls stdin. With the
 * interrupt-driven driver, output buffered while no host was reading (USB cable in, port closed)
 * could wedge the TX path; the driver-less path just drops output after a short timeout.
 */
void pebble_console_start(void)
{
    setvbuf(stdin, NULL, _IONBF, 0);
    xTaskCreate(console_task, "console", 6144, NULL, 3, NULL);
}
