/*
 * pocket_bk7258_hooks.c — PocketJS host hooks (alloc/free/realloc/log/panic)
 * backed by BK7258 PSRAM heap so SRAM stays free for FreeRTOS & DMA.
 */
#include "pocket_runtime.h"

#include <common/bk_include.h>
#include <components/log.h>
#include <components/system.h>
#include <os/mem.h>
#include <os/os.h>
#include <stdint.h>
#include <string.h>

#define TAG "pocket_hk"

/* Aligned allocation wrapper over psram_malloc(). Stores the raw pointer right
 * before the aligned address, identical to platforms/zephyr/hooks/hooks.c. */
void *pocket_host_alloc(size_t size, size_t align)
{
    if (align == 0 || (align & (align - 1)) != 0) {
        return NULL;
    }
    if (align < sizeof(void *)) {
        align = sizeof(void *);
    }
    if (size == 0) {
        size = 1;
    }
    if (align - 1 > SIZE_MAX - sizeof(void *) ||
        size > SIZE_MAX - sizeof(void *) - (align - 1)) {
        return NULL;
    }
    void *base = psram_malloc(size + sizeof(void *) + align - 1);
    if (base == NULL) {
        return NULL;
    }
    uintptr_t addr = ((uintptr_t)base + sizeof(void *) + align - 1) & ~(uintptr_t)(align - 1);
    ((void **)addr)[-1] = base;
    return (void *)addr;
}

void pocket_host_free(void *ptr, size_t size, size_t align)
{
    (void)size;
    (void)align;
    if (ptr != NULL) {
        psram_free(((void **)ptr)[-1]);
    }
}

void *pocket_host_realloc(void *ptr, size_t old_size, size_t align, size_t new_size)
{
    void *next = pocket_host_alloc(new_size, align);
    if (next == NULL) {
        return NULL;
    }
    if (ptr != NULL) {
        size_t copy = old_size < new_size ? old_size : new_size;
        memcpy(next, ptr, copy);
        pocket_host_free(ptr, old_size, align);
    }
    return next;
}

void pocket_host_log(int32_t level, const char *message, size_t length)
{
    if (message == NULL || length == 0) {
        return;
    }
    char buf[192];
    size_t n = length < sizeof(buf) - 1 ? length : sizeof(buf) - 1;
    memcpy(buf, message, n);
    buf[n] = '\0';
    if (level < 0) {
        BK_LOGE(TAG, "[%d] %s\n", (int)level, buf);
    } else {
        BK_LOGI(TAG, "[%d] %s\n", (int)level, buf);
    }
}

void pocket_host_panic(const char *message, size_t length)
{
    pocket_host_log(-1, message, length);
    BK_LOGE(TAG, "PocketJS panic — halting task\n");
    for (;;) {
        rtos_delay_milliseconds(1000);
    }
}

void pocket_host_boot_stage(int32_t stage)
{
    BK_LOGI(TAG, "boot_stage=%d\n", (int)stage);
}
