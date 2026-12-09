/*
 * bk7258_pocket_bsp.c — Minimal AVDK C BSP glue for bk7258-pocketjs on CPU2.
 *
 * Provides only the 6 irreducible AVDK hardware/RTOS calls that Rust calls via
 * extern "C": PSRAM alloc/free, dcache flush, RTOS time/delay, and direct
 * ST7701SN RGB565 panel presentation.
 */
#include <common/bk_include.h>
#if CONFIG_SYS_CPU2

#include <components/log.h>
#include <driver/lcd.h>
#include <driver/media_types.h>
#include <os/mem.h>
#include <os/os.h>
#include <stddef.h>
#include <stdint.h>
#include "lcd_panel_devices.h"

#if CONFIG_CACHE_ENABLE
#include "cache.h"
#endif

extern unsigned long uxTaskGetNumberOfTasks(void);

#define TAG "bk_pocket_bsp"

void pocket_host_log(uint32_t level, const uint8_t *msg, size_t len)
{
    (void)level;
    if (msg != NULL && len > 0) {
        BK_LOGI(TAG, "%.*s\n", (int)len, (const char *)msg);
    }
}

void pocket_host_panic(const uint8_t *msg, size_t len)
{
    if (msg != NULL && len > 0) {
        BK_LOGE(TAG, "PANIC: %.*s\n", (int)len, (const char *)msg);
    }
    for (;;) {
        rtos_delay_milliseconds(1000);
    }
}

void *bk7258_pocket_psram_alloc(size_t size)
{
    return psram_malloc(size);
}

void bk7258_pocket_psram_free(void *ptr)
{
    if (ptr != NULL) {
        psram_free(ptr);
    }
}

void bk7258_pocket_dcache_flush(void *addr, size_t size)
{
#if CONFIG_CACHE_ENABLE
    if (addr != NULL && size > 0) {
        flush_dcache(addr, (long)size);
    }
#else
    (void)addr;
    (void)size;
#endif
}

uint32_t bk7258_pocket_time_ms(void)
{
    return (uint32_t)rtos_get_time();
}

void bk7258_pocket_delay_ms(uint32_t ms)
{
    rtos_delay_milliseconds(ms);
}

uint32_t bk7258_pocket_sram_total(void)    { return (uint32_t)rtos_get_total_heap_size(); }
uint32_t bk7258_pocket_sram_free(void)     { return (uint32_t)rtos_get_free_heap_size(); }
uint32_t bk7258_pocket_sram_min_free(void) { return (uint32_t)rtos_get_minimum_free_heap_size(); }
uint32_t bk7258_pocket_psram_total_bytes(void)    { return (uint32_t)rtos_get_psram_total_heap_size(); }
uint32_t bk7258_pocket_psram_free_bytes(void)     { return (uint32_t)rtos_get_psram_free_heap_size(); }
uint32_t bk7258_pocket_psram_min_free_bytes(void) { return (uint32_t)rtos_get_psram_minimum_free_heap_size(); }
uint32_t bk7258_pocket_task_count(void)    { return (uint32_t)uxTaskGetNumberOfTasks(); }

static volatile uint32_t s_pending_fb_addr = 0;
static beken_semaphore_t s_vsync_sem = NULL;
static int s_lcd_started = 0;

static void bsp_lcd_rgb_eof_isr(void)
{
    uint32_t next = s_pending_fb_addr;
    if (next != 0) {
        s_pending_fb_addr = 0;
        lcd_driver_set_display_base_addr(next);
        if (s_vsync_sem != NULL) {
            rtos_set_semaphore(&s_vsync_sem);
        }
    }
}

int32_t bk7258_pocket_lcd_present(uint32_t width, uint32_t height, void *fb_addr, size_t fb_bytes)
{
    bk7258_pocket_dcache_flush(fb_addr, fb_bytes);
    if (!s_lcd_started) {
        if (s_vsync_sem == NULL) {
            (void)rtos_init_semaphore(&s_vsync_sem, 1);
        }
        const lcd_device_t *dev = &lcd_device_st7701sn;
        if (lcd_driver_init(dev) != BK_OK) {
            BK_LOGE(TAG, "lcd_driver_init(st7701sn) failed\n");
            return -1;
        }
        bk_lcd_isr_register(RGB_OUTPUT_EOF, bsp_lcd_rgb_eof_isr);
        lcd_driver_ppi_set((uint16_t)width, (uint16_t)height);
        bk_lcd_set_yuv_mode(PIXEL_FMT_RGB565);
        lcd_driver_set_display_base_addr((uint32_t)(uintptr_t)fb_addr);
        lcd_driver_display_enable();
        lcd_driver_backlight_open();
        s_lcd_started = 1;
        BK_LOGI(TAG, "ST7701SN %ux%u RGB565 started via bk7258-pocketjs\n",
                (unsigned)width, (unsigned)height);
    } else {
        s_pending_fb_addr = (uint32_t)(uintptr_t)fb_addr;
        if (s_vsync_sem != NULL) {
            (void)rtos_get_semaphore(&s_vsync_sem, 100);
        }
    }
    return 0;
}

int32_t bk7258_pocket_spawn_thread(const char *name, uint8_t prio, uint32_t stack_bytes,
                                   void (*entry)(void *), void *arg, int use_psram_stack)
{
    beken_thread_t tid = NULL;
    bk_err_t ret;
    if (use_psram_stack) {
        ret = rtos_create_psram_thread(&tid, prio, name,
                                       (beken_thread_function_t)entry,
                                       stack_bytes, (beken_thread_arg_t)arg);
    } else {
        ret = rtos_create_thread(&tid, prio, name,
                                 (beken_thread_function_t)entry,
                                 stack_bytes, (beken_thread_arg_t)arg);
    }
    return (ret == BK_OK) ? 0 : (int32_t)ret;
}

#endif /* CONFIG_SYS_CPU2 */
