/*
 * pocket_bk7258_display.c — PocketJS pocket_display_output_v1 adapter for the
 * BK7258 ST7701SN 480x854 RGB565 display via AVDK lcd_display_frame_request().
 *
 * Uses double RGB565 framebuffers in PSRAM with persistent buffer identity so
 * PocketJS's partial-damage software rasterizer only repaints changed regions.
 */
#include "pocket_bk7258.h"

#include <common/bk_include.h>
#include <components/log.h>
#include <driver/lcd.h>
#include <driver/media_types.h>
#include <os/mem.h>
#include <os/os.h>
#include <string.h>

#if CONFIG_SYS_CPU2
#include "lcd_panel_devices.h"
#include "sysmon_ipc.h"
#if CONFIG_CACHE_ENABLE
#include "cache.h"
#endif
#else
#include "display_service.h"
#endif

#define TAG "pocket_disp"

struct pocket_bk7258_display {
    uint32_t width;
    uint32_t height;
    size_t stride;
    size_t fb_bytes;
    uint8_t *fb[2];
    frame_buffer_t frame_desc[2];
    uint32_t active_idx;
    uint64_t next_token;
    uint64_t pending_token;
    bool acquired;
    bool pending;
    pocket_rect region;
    pocket_surface surface;
};

/* Framebuffers are permanently owned by pocket_bk7258_display; SDK release is a no-op. */
static void fb_noop_free(frame_buffer_t *fb)
{
    (void)fb;
}

static const frame_buffer_callback_t s_fb_cb = {
    .free = fb_noop_free,
};

pocket_bk7258_display_t *pocket_bk7258_display_create(uint32_t width, uint32_t height)
{
    if (width == 0 || height == 0) {
        return NULL;
    }
    pocket_bk7258_display_t *d =
        (pocket_bk7258_display_t *)psram_malloc(sizeof(*d));
    if (d == NULL) {
        return NULL;
    }
    memset(d, 0, sizeof(*d));
    d->width = width;
    d->height = height;
    d->stride = (size_t)width * 2u; /* RGB565 */
    d->fb_bytes = d->stride * (size_t)height;

    for (int i = 0; i < 2; i++) {
        d->fb[i] = (uint8_t *)psram_malloc(d->fb_bytes);
        if (d->fb[i] == NULL) {
            BK_LOGE(TAG, "psram_malloc fb[%d] (%u B) failed\n", i, (unsigned)d->fb_bytes);
            pocket_bk7258_display_destroy(d);
            return NULL;
        }
        memset(d->fb[i], 0, d->fb_bytes);
        d->frame_desc[i].fmt = PIXEL_FMT_RGB565;
        d->frame_desc[i].width = (uint16_t)width;
        d->frame_desc[i].height = (uint16_t)height;
        d->frame_desc[i].frame = d->fb[i];
        d->frame_desc[i].base_addr = d->fb[i];
        d->frame_desc[i].size = (uint32_t)d->fb_bytes;
        d->frame_desc[i].length = (uint32_t)d->fb_bytes;
        d->frame_desc[i].cb = &s_fb_cb;
    }
    BK_LOGI(TAG, "display ready %ux%u RGB565 (2x %u B in PSRAM)\n",
            (unsigned)width, (unsigned)height, (unsigned)d->fb_bytes);
    return d;
}

size_t pocket_bk7258_display_budget_bytes(const pocket_bk7258_display_t *d)
{
    return d != NULL ? d->fb_bytes * 2u : 0u;
}

void pocket_bk7258_display_destroy(pocket_bk7258_display_t *d)
{
    if (d == NULL) {
        return;
    }
    for (int i = 0; i < 2; i++) {
        if (d->fb[i] != NULL) {
            psram_free(d->fb[i]);
        }
    }
    psram_free(d);
}

static int32_t disp_descriptor(void *context, pocket_display_descriptor *out)
{
    pocket_bk7258_display_t *d = (pocket_bk7258_display_t *)context;
    if (d == NULL || out == NULL || out->struct_size < sizeof(*out)) {
        return POCKET_STATUS_INVALID;
    }
    *out = (pocket_display_descriptor){
        .struct_size = sizeof(*out),
        .role = 0u,
        .width = d->width,
        .height = d->height,
        .pixel_format = POCKET_PIXEL_FORMAT_RGB565,
        .stride_bytes = d->stride,
        .target_kind = POCKET_TARGET_CPU_VISIBLE,
        .flags = POCKET_DISPLAY_FRAME_STORAGE | POCKET_DISPLAY_DOUBLE_BUFFERED |
                 POCKET_DISPLAY_PARTIAL_REFRESH,
        .refresh_width = d->width,
        .refresh_height = 1,
        .window_x_alignment = d->width,
        .window_y_alignment = 1,
    };
    return POCKET_STATUS_OK;
}

static int32_t disp_acquire(void *context, const pocket_rect *region, pocket_target *out)
{
    pocket_bk7258_display_t *d = (pocket_bk7258_display_t *)context;
    if (d == NULL || region == NULL || out == NULL ||
        region->struct_size < sizeof(*region) || out->struct_size < sizeof(*out) ||
        region->width == 0 || region->height == 0 ||
        region->x + region->width > d->width || region->y + region->height > d->height) {
        return POCKET_STATUS_INVALID;
    }
    if (d->pending) {
        return POCKET_STATUS_FAILED;
    }
    uint8_t *fb = d->fb[d->active_idx];
    d->region = *region;
    d->acquired = true;
    d->surface = (pocket_surface){
        .struct_size = sizeof(d->surface),
        .pixels = fb + (size_t)region->y * d->stride + (size_t)region->x * 2u,
        .byte_length = d->fb_bytes - ((size_t)region->y * d->stride + (size_t)region->x * 2u),
        .region = &d->region,
        .stride_bytes = d->stride,
        .pixel_format = POCKET_PIXEL_FORMAT_RGB565,
    };
    *out = (pocket_target){
        .struct_size = sizeof(*out),
        .kind = POCKET_TARGET_CPU_VISIBLE,
        .region = &d->region,
        .pixel_format = POCKET_PIXEL_FORMAT_RGB565,
        .surface = &d->surface,
    };
    return POCKET_STATUS_OK;
}

#if CONFIG_SYS_CPU2
static volatile uint32_t s_cpu2_pending_addr = 0;
static beken_semaphore_t s_cpu2_vsync_sem = NULL;
static bool s_cpu2_lcd_started = false;
static uint32_t s_last_cam_seq = 0;

/* Camera preview box coordinates inside the 480x854 PocketJS dashboard:
 * Left-aligned 320x240 (exact 2x scale of 160x120 RGB565 from CPU1 DVP tap). */
#define SYSMON_CAM_DST_X 24u
#define SYSMON_CAM_DST_Y 96u

static void cpu2_blit_cam_preview(pocket_bk7258_display_t *d, uint8_t *fb_bytes, bool force)
{
    if (d == NULL || fb_bytes == NULL) {
        return;
    }
    const volatile bk7258_sysmon_cam_frame_t *cam =
        (const volatile bk7258_sysmon_cam_frame_t *)(uintptr_t)BK7258_SYSMON_CAM_ADDR;
    if (cam->magic != BK7258_SYSMON_CAM_MAGIC) {
        return;
    }
    uint32_t seq = cam->seq;
    if (seq == 0u || (seq & 1u) != 0u) {
        return; /* no frame yet or CPU1 mid-write */
    }
    if (!force && seq == s_last_cam_seq) {
        return;
    }
    if (cam->width != BK7258_SYSMON_CAM_W || cam->height != BK7258_SYSMON_CAM_H) {
        return;
    }

    const uint32_t stride_px = d->width;
    uint16_t *dst_base = (uint16_t *)fb_bytes + SYSMON_CAM_DST_Y * stride_px + SYSMON_CAM_DST_X;
    const uint16_t *src = (const uint16_t *)cam->pixels;

    for (uint32_t y = 0; y < BK7258_SYSMON_CAM_H; y++) {
        const uint16_t *srow = src + y * BK7258_SYSMON_CAM_W;
        uint32_t *drow0 = (uint32_t *)(dst_base + (y * 2u) * stride_px);
        uint32_t *drow1 = (uint32_t *)(dst_base + (y * 2u + 1u) * stride_px);
        for (uint32_t x = 0; x < BK7258_SYSMON_CAM_W; x++) {
            uint32_t px = srow[x];
            uint32_t pair = px | (px << 16);
            drow0[x] = pair;
            drow1[x] = pair;
        }
    }
    s_last_cam_seq = seq;
}

void pocket_bk7258_display_refresh_cam_front(pocket_bk7258_display_t *d)
{
    if (d == NULL || !s_cpu2_lcd_started) {
        return;
    }
    /* Front buffer currently being scanned by LCD DMA is active_idx ^ 1. */
    uint32_t front_idx = d->active_idx ^ 1u;
    cpu2_blit_cam_preview(d, d->fb[front_idx], false);
}

static void cpu2_lcd_rgb_eof_isr(void)
{
    uint32_t next = s_cpu2_pending_addr;
    if (next != 0) {
        s_cpu2_pending_addr = 0;
        lcd_driver_set_display_base_addr(next);
        if (s_cpu2_vsync_sem != NULL) {
            rtos_set_semaphore(&s_cpu2_vsync_sem);
        }
    }
}
#else
void pocket_bk7258_display_refresh_cam_front(pocket_bk7258_display_t *d)
{
    (void)d;
}
#endif

static int32_t disp_flush(void *context, const pocket_rect *regions,
                          size_t count, uint64_t *token)
{
    pocket_bk7258_display_t *d = (pocket_bk7258_display_t *)context;
    if (d == NULL || regions == NULL || count == 0 || token == NULL ||
        !d->acquired || d->pending) {
        return POCKET_STATUS_INVALID;
    }
    d->acquired = false;

    uint32_t idx = d->active_idx;
    d->frame_desc[idx].sequence++;
    d->frame_desc[idx].timestamp = rtos_get_time();

#if CONFIG_SYS_CPU2
    /* Composite latest live camera frame into the newly rendered back buffer
     * right before swapping so buffer swaps never flicker the camera box. */
    cpu2_blit_cam_preview(d, d->fb[idx], true);
#if CONFIG_CACHE_ENABLE
    flush_dcache((void *)d->fb[idx], d->fb_bytes);
#endif
    if (!s_cpu2_lcd_started) {
        volatile bk7258_sysmon_cpu2_status_t *c2st =
            (volatile bk7258_sysmon_cpu2_status_t *)(uintptr_t)BK7258_SYSMON_CPU2_STATUS_ADDR;
        c2st->stage = 31;
        if (s_cpu2_vsync_sem == NULL) {
            (void)rtos_init_semaphore(&s_cpu2_vsync_sem, 1);
        }
        const lcd_device_t *dev = &lcd_device_st7701sn;
        if (lcd_driver_init(dev) != BK_OK) {
            c2st->last_err = -31;
            BK_LOGE(TAG, "CPU2: lcd_driver_init(st7701sn) failed\n");
            return POCKET_STATUS_FAILED;
        }
        c2st->stage = 32;
        bk_lcd_isr_register(RGB_OUTPUT_EOF, cpu2_lcd_rgb_eof_isr);
        lcd_driver_ppi_set((uint16_t)d->width, (uint16_t)d->height);
        bk_lcd_set_yuv_mode(PIXEL_FMT_RGB565);
        lcd_driver_set_display_base_addr((uint32_t)d->fb[idx]);
        lcd_driver_display_enable();
        c2st->stage = 33;
        lcd_driver_backlight_open();
        c2st->stage = 34;
        s_cpu2_lcd_started = true;
        BK_LOGI(TAG, "CPU2: ST7701SN %ux%u RGB565 display started directly\n",
                (unsigned)d->width, (unsigned)d->height);
    } else {
        s_cpu2_pending_addr = (uint32_t)d->fb[idx];
        if (s_cpu2_vsync_sem != NULL) {
            (void)rtos_get_semaphore(&s_cpu2_vsync_sem, 100);
        }
    }
#else
    bk_err_t ret = lcd_display_frame_request(&d->frame_desc[idx]);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "lcd_display_frame_request failed: %d\n", (int)ret);
        return POCKET_STATUS_FAILED;
    }
#endif

    /* Advance to the alternate buffer for the next frame; PocketJS tracks
     * per-buffer damage history via frame_identity(). */
    d->active_idx ^= 1u;
    d->pending_token = ++d->next_token;
    d->pending = true;
    *token = d->pending_token;
    return POCKET_STATUS_OK;
}

static int32_t disp_wait(void *context, uint64_t token)
{
    pocket_bk7258_display_t *d = (pocket_bk7258_display_t *)context;
    if (d == NULL || !d->pending || token != d->pending_token) {
        return POCKET_STATUS_INVALID;
    }
    d->pending = false;
    return POCKET_STATUS_OK;
}

static int32_t disp_identity(void *context, pocket_buffer_identity *out)
{
    pocket_bk7258_display_t *d = (pocket_bk7258_display_t *)context;
    if (d == NULL || out == NULL || out->struct_size < sizeof(*out)) {
        return POCKET_STATUS_INVALID;
    }
    *out = (pocket_buffer_identity){
        .struct_size = sizeof(*out),
        .buffer = (uint64_t)(d->active_idx + 1u),
        .generation = 1u,
    };
    return POCKET_STATUS_OK;
}

static const pocket_display_output_v1 s_disp_vtable = {
    .struct_size = sizeof(s_disp_vtable),
    .descriptor = disp_descriptor,
    .acquire = disp_acquire,
    .flush = disp_flush,
    .wait = disp_wait,
    .frame_identity = disp_identity,
};

const pocket_display_output_v1 *pocket_bk7258_display_vtable(void)
{
    return &s_disp_vtable;
}
