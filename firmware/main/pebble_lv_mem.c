/*
 * LVGL memory hooks (LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM on the device): LVGL objects,
 * styles and layers go to PSRAM, falling back to internal RAM. Draw buffers are allocated
 * separately in internal DMA RAM by the board component.
 *
 * SPDX-License-Identifier: MIT
 */
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "stdlib/lv_mem_private.h"

#define LV_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

void lv_mem_init(void) {}
void lv_mem_deinit(void) {}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes)
{
    (void)mem;
    (void)bytes;
    return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool)
{
    (void)pool;
}

void *lv_malloc_core(size_t size)
{
    void *p = heap_caps_malloc(size, LV_CAPS);
    return p ? p : heap_caps_malloc(size, MALLOC_CAP_8BIT);
}

void *lv_realloc_core(void *p, size_t new_size)
{
    void *n = heap_caps_realloc(p, new_size, LV_CAPS);
    return n ? n : heap_caps_realloc(p, new_size, MALLOC_CAP_8BIT);
}

void lv_free_core(void *p)
{
    heap_caps_free(p);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon_p)
{
    lv_memzero(mon_p, sizeof(*mon_p));
    mon_p->total_size = heap_caps_get_total_size(LV_CAPS);
    mon_p->free_size = heap_caps_get_free_size(LV_CAPS);
    mon_p->free_biggest_size = heap_caps_get_largest_free_block(LV_CAPS);
    mon_p->used_pct = mon_p->total_size ? 100 - (100 * mon_p->free_size / mon_p->total_size) : 0;
}

lv_result_t lv_mem_test_core(void)
{
    return heap_caps_check_integrity(LV_CAPS, false) ? LV_RESULT_OK : LV_RESULT_INVALID;
}
