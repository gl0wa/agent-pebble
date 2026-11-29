/*
 * Crash reports (protocol v1.1 `crash` frame).
 *
 * A wrapper around esp_panic_handler (linked with -Wl,--wrap=esp_panic_handler) saves the
 * exception PC, a short backtrace and the task name into RTC no-init memory, which survives the
 * panic reboot. On the next boot, if esp_reset_reason() says panic, interrupt/task watchdog or
 * brownout, hal->crash_report() returns one `crash` frame built from that record.
 *
 * The ELF core dump in flash is not used: on an interrupt-watchdog panic, writing it faulted inside
 * xthal_window_spill ("Re-entered core dump!"), so it is disabled in sdkconfig.defaults. The record
 * also notes nested panics like that one (`nested`, `nested_pc`).
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include <time.h>
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_cpu_utils.h"
#include "esp_debug_helpers.h"
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
#include "esp_core_dump.h"
#endif
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_private/panic_internal.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "xtensa_context.h"
#include "pebble_platform.h"

#define CRASH_MAGIC  0x50424331u /* "PBC1" */
#define CRASH_BT_MAX 12

typedef struct {
    uint32_t magic;
    uint32_t pc;
    uint32_t bt[CRASH_BT_MAX];
    uint8_t bt_len;
    uint8_t exception; /* panic_exception_t */
    uint8_t nested;    /* panics while already handling one (e.g. inside the core dump) */
    uint8_t core;
    uint32_t nested_pc;
    char task[16];
    uint32_t check;
} crash_rec_t;

static RTC_NOINIT_ATTR crash_rec_t s_rec;
static const char *TAG = "crash";
static char *s_frame;        /* built once at boot, handed out once */
static bool s_frame_taken;
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
static char s_coredump[48] = "none";
#else
static char s_coredump[48] = "disabled";
#endif /* what the boot-time core dump check found (diagnostics) */

extern void __real_esp_panic_handler(panic_info_t *info);

static uint32_t IRAM_ATTR rec_check(const crash_rec_t *r)
{
    const uint32_t *w = (const uint32_t *)r;
    uint32_t h = 0x811c9dc5u;
    for (size_t i = 0; i < offsetof(crash_rec_t, check) / 4; i++) {
        h = (h ^ w[i]) * 16777619u;
    }
    return h;
}

void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t *info)
{
    static bool s_in_panic; /* .bss: cleared on every boot */
    if (s_in_panic) {
        if (s_rec.magic == CRASH_MAGIC && s_rec.nested < 255) {
            const XtExcFrame *f = info->frame;
            s_rec.nested++;
            s_rec.nested_pc = f ? f->pc : 0;
            s_rec.check = rec_check(&s_rec);
        }
        __real_esp_panic_handler(info);
        return;
    }
    s_in_panic = true;

    memset(&s_rec, 0, sizeof(s_rec));
    s_rec.magic = CRASH_MAGIC;
    s_rec.exception = (uint8_t)(g_panic_abort ? PANIC_EXCEPTION_ABORT : info->exception);
    s_rec.core = (uint8_t)info->core;
    const XtExcFrame *f = info->frame;
    if (f) {
        esp_backtrace_frame_t fr = {.pc = f->pc, .sp = f->a1, .next_pc = f->a0, .exc_frame = f};
        s_rec.pc = esp_cpu_process_stack_pc(fr.pc);
        while (s_rec.bt_len < CRASH_BT_MAX && fr.next_pc != 0) {
            if (!esp_backtrace_get_next_frame(&fr)) {
                break;
            }
            s_rec.bt[s_rec.bt_len++] = esp_cpu_process_stack_pc(fr.pc);
        }
    }
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(info->core);
    const char *name = t ? pcTaskGetName(t) : NULL;
    if (name && esp_ptr_byte_accessible(name)) {
        for (int i = 0; i < (int)sizeof(s_rec.task) - 1 && name[i]; i++) {
            s_rec.task[i] = name[i];
        }
    }
    s_rec.check = rec_check(&s_rec);
    __real_esp_panic_handler(info);
}

static const char *reason_str(esp_reset_reason_t r, const crash_rec_t *rec)
{
    if (rec && rec->exception == PANIC_EXCEPTION_IWDT) {
        return "int_wdt";
    }
    if (rec && rec->exception == PANIC_EXCEPTION_TWDT) {
        return "task_wdt";
    }
    switch (r) {
    case ESP_RST_PANIC:    return rec && rec->exception == PANIC_EXCEPTION_ABORT ? "abort" : "panic";
    case ESP_RST_INT_WDT:  return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT:      return "wdt";
    case ESP_RST_BROWNOUT: return "brownout";
    default:               return NULL;
    }
}

static void add_hex(cJSON *arr_or_obj, const char *key, uint32_t v)
{
    char s[12];
    snprintf(s, sizeof(s), "0x%08" PRIx32, v);
    if (key) {
        cJSON_AddStringToObject(arr_or_obj, key, s);
    } else {
        cJSON_AddItemToArray(arr_or_obj, cJSON_CreateString(s));
    }
}

/* Diagnostics only: report whether the ELF core dump in flash is usable, then erase it. */
static void check_coredump(void)
{
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    esp_err_t err = esp_core_dump_image_check();
    if (err == ESP_OK) {
        esp_core_dump_summary_t *sum = calloc(1, sizeof(*sum));
        if (sum && esp_core_dump_get_summary(sum) == ESP_OK) {
            ESP_LOGW(TAG, "core dump: task %.16s pc 0x%08" PRIx32 " depth %" PRIu32 "%s", sum->exc_task, sum->exc_pc,
                     sum->exc_bt_info.depth, sum->exc_bt_info.corrupted ? " (corrupted)" : "");
            snprintf(s_coredump, sizeof(s_coredump), "ok pc 0x%08" PRIx32 " depth %" PRIu32, sum->exc_pc,
                     sum->exc_bt_info.depth);
        } else {
            ESP_LOGW(TAG, "core dump: present, summary failed");
            strlcpy(s_coredump, "summary failed", sizeof(s_coredump));
        }
        free(sum);
        esp_core_dump_image_erase();
    } else if (err != ESP_ERR_NOT_FOUND && err != ESP_ERR_INVALID_SIZE) { /* INVALID_SIZE: empty */
        ESP_LOGW(TAG, "core dump: invalid (%s)", esp_err_to_name(err));
        snprintf(s_coredump, sizeof(s_coredump), "invalid %s", esp_err_to_name(err));
        esp_core_dump_image_erase();
    }
#endif
}

void pebble_crash_init(void)
{
    check_coredump();
    esp_reset_reason_t r = esp_reset_reason();
    bool rec_ok = s_rec.magic == CRASH_MAGIC && s_rec.check == rec_check(&s_rec);
    const char *reason = reason_str(r, rec_ok ? &s_rec : NULL);
    if (reason && rec_ok && r == ESP_RST_BROWNOUT) {
        rec_ok = false; /* a stale record from an earlier panic */
    }
    if (reason) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "t", "crash");
        cJSON_AddStringToObject(o, "reason", reason);
        cJSON_AddStringToObject(o, "fw", esp_app_get_description()->version);
        if (rec_ok) {
            add_hex(o, "pc", s_rec.pc);
            cJSON *bt = cJSON_AddArrayToObject(o, "bt");
            for (int i = 0; i < s_rec.bt_len; i++) {
                add_hex(bt, NULL, s_rec.bt[i]);
            }
            if (s_rec.task[0]) {
                cJSON_AddStringToObject(o, "task", s_rec.task);
            }
            cJSON_AddNumberToObject(o, "core", s_rec.core);
            if (s_rec.nested) {
                cJSON_AddNumberToObject(o, "nested", s_rec.nested);
                add_hex(o, "nested_pc", s_rec.nested_pc);
            }
        }
        s_frame = cJSON_PrintUnformatted(o);
        cJSON_Delete(o);
        ESP_LOGW(TAG, "previous boot ended with %s (pc 0x%08" PRIx32 ", task %s)", reason,
                 rec_ok ? s_rec.pc : 0, rec_ok && s_rec.task[0] ? s_rec.task : "?");
    }
    memset(&s_rec, 0, sizeof(s_rec)); /* report each crash once */
}

/* hal->crash_report: the frame once (the app sends it right after hello). "at" is the boot time,
 * which is within a second or two of the crash; it is only added once the clock is valid. */
const char *pebble_crash_report(void)
{
    if (!s_frame || s_frame_taken) {
        return NULL;
    }
    s_frame_taken = true;
    int64_t now = pebble_hal()->epoch_s ? pebble_hal()->epoch_s() : 0;
    if (now > 0) {
        cJSON *o = cJSON_Parse(s_frame);
        if (o) {
            cJSON_AddNumberToObject(o, "at", (double)(now - esp_timer_get_time() / 1000000));
            char *s = cJSON_PrintUnformatted(o);
            cJSON_Delete(o);
            if (s) {
                free(s_frame);
                s_frame = s;
            }
        }
    }
    return s_frame;
}

/* For GET /info: the crash frame of this boot (also after it was sent), or NULL. */
const char *pebble_crash_coredump_status(void)
{
    return s_coredump;
}

const char *pebble_crash_last(bool *sent)
{
    *sent = s_frame_taken;
    return s_frame;
}

#if CONFIG_PEBBLE_DEBUG_ENDPOINTS
static void crash_now(void *arg)
{
    const char *kind = arg;
    ESP_LOGW(TAG, "deliberate crash: %s", kind);
    vTaskDelay(pdMS_TO_TICKS(200)); /* let the log frame and the HTTP reply out */
    if (strcmp(kind, "abort") == 0) {
        abort();
    } else if (strcmp(kind, "wdt") == 0) {
        portDISABLE_INTERRUPTS();
        for (;;) {
        }
    }
    volatile uintptr_t bad = 0x10;
    *(volatile uint32_t *)bad = 0xdead; /* StoreProhibited */
    vTaskDelete(NULL);
}

bool pebble_crash_debug_trigger(const char *kind)
{
    static const char *const kinds[] = {"panic", "abort", "wdt"};
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        if (strcmp(kind, kinds[i]) == 0) {
            return xTaskCreate(crash_now, "crashtest", 3072, (void *)kinds[i], 5, NULL) == pdPASS;
        }
    }
    return false;
}
#endif
