/*
 * sysmon_cpu1_cam_tap.c — Zero-SDK-modification DVP camera preview tap on CPU1.
 *
 * Linked ONLY on CONFIG_SYS_CPU1 in the isolated tri-core test project
 * (media_transfer_sysmon_cpu2) with `-Wl,--wrap=bk_yuv_buf_register_isr`.
 *
 * Calls the original dvp_camera.c ISRs first (leaving H.264 encoding, OSD, and
 * motion detection 100% untouched), and every 3rd VSYNC (~5 Hz) downsamples
 * the 640x480 UYVY 16-row macroblock stripes 4x4 into a 160x120 RGB565 preview
 * in shared PSRAM (BK7258_SYSMON_CAM_ADDR = 0x606E0000) for CPU2 to composite
 * onto the ST7701SN display.
 */
#include <common/bk_include.h>
#if CONFIG_SYS_CPU1

#include "sysmon_ipc.h"

#include <driver/yuv_buf.h>
#include <os/os.h>
#include <stdint.h>

#if CONFIG_CACHE_ENABLE
extern void flush_dcache(void *va, long size);
#endif

extern bk_err_t __real_bk_yuv_buf_register_isr(yuv_buf_isr_type_t type_id,
                                               yuv_buf_isr_t isr, void *param);

static yuv_buf_isr_t s_orig_sm0 = NULL;
static void *s_orig_sm0_param = NULL;
static yuv_buf_isr_t s_orig_sm1 = NULL;
static void *s_orig_sm1_param = NULL;
static yuv_buf_isr_t s_orig_vsync = NULL;
static void *s_orig_vsync_param = NULL;

static volatile uint8_t s_stripe = 0;
static volatile uint8_t s_sample_this_frame = 0;
static uint32_t s_vsync_cnt = 0;
static uint32_t s_fps_window_ms = 0;
static uint32_t s_fps_window_frames = 0;
static uint32_t s_cam_fps = 0;
static uint32_t s_total_frames = 0;

static inline uint16_t uyvy_to_rgb565(int y, int u, int v)
{
    int c = y - 16;
    int d = u - 128;
    int e = v - 128;
    int r = (298 * c + 409 * e + 128) >> 8;
    int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
    int b = (298 * c + 516 * d + 128) >> 8;
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* Downsample one 640x16 UYVY stripe 4x4 -> 160x4 RGB565 (~15 us). */
static void tap_sample_stripe(const uint8_t *base, uint8_t st)
{
    if (!s_sample_this_frame || base == NULL || st >= 30u) {
        return;
    }
    volatile bk7258_sysmon_cam_frame_t *cam =
        (volatile bk7258_sysmon_cam_frame_t *)(uintptr_t)BK7258_SYSMON_CAM_ADDR;

    if (st == 0u) {
        cam->magic = BK7258_SYSMON_CAM_MAGIC;
        cam->width = BK7258_SYSMON_CAM_W;
        cam->height = BK7258_SYSMON_CAM_H;
        uint32_t seq = cam->seq;
        cam->seq = (seq + 1u) | 1u; /* odd = write in progress */
#if CONFIG_CACHE_ENABLE
        flush_dcache((void *)cam, 32);
#endif
    }

    const uint32_t src_w = 640u;
    const uint32_t src_row_bytes = src_w * 2u; /* UYVY = 2 B/px */
    const uint32_t dst_y0 = (uint32_t)st * 4u; /* 16 / 4 = 4 rows per stripe */

    for (uint32_t r = 0; r < 4u; r++) {
        const uint8_t *src = base + (r * 4u) * src_row_bytes;
        uint16_t *dst = (uint16_t *)&cam->pixels[(dst_y0 + r) * BK7258_SYSMON_CAM_W];
        for (uint32_t x = 0; x < BK7258_SYSMON_CAM_W; x++) {
            /* Every 4th pixel = 8 bytes stride in UYVY (U, Y0, V, Y1). */
            const uint8_t *p = src + x * 8u;
            dst[x] = uyvy_to_rgb565((int)p[1], (int)p[0], (int)p[2]);
        }
    }

    if (st == 29u) {
        uint32_t now = (uint32_t)rtos_get_time();
        s_total_frames++;
        cam->frame_count = s_total_frames;
        cam->cam_fps = s_cam_fps;
        cam->timestamp_ms = now;
#if CONFIG_CACHE_ENABLE
        flush_dcache((void *)cam->pixels, sizeof(cam->pixels));
#endif
        cam->seq = (cam->seq + 1u) & ~1u; /* even = complete frame ready */
#if CONFIG_CACHE_ENABLE
        flush_dcache((void *)cam, 32);
#endif
    }
}

static void tap_sm0_isr(yuv_buf_unit_t id, void *param)
{
    if (s_orig_sm0 != NULL) {
        s_orig_sm0(id, s_orig_sm0_param);
    }
    uint8_t st = s_stripe;
    if (st < 30u) {
        s_stripe = st + 1u;
        if (s_sample_this_frame) {
            const uint8_t *base = (const uint8_t *)bk_yuv_buf_get_em_base_addr();
            tap_sample_stripe(base, st);
        }
    }
}

static void tap_sm1_isr(yuv_buf_unit_t id, void *param)
{
    if (s_orig_sm1 != NULL) {
        s_orig_sm1(id, s_orig_sm1_param);
    }
    uint8_t st = s_stripe;
    if (st < 30u) {
        s_stripe = st + 1u;
        if (s_sample_this_frame) {
            const uint8_t *base =
                (const uint8_t *)bk_yuv_buf_get_em_base_addr() + (640u * 16u * 2u);
            tap_sample_stripe(base, st);
        }
    }
}

static void tap_vsync_isr(yuv_buf_unit_t id, void *param)
{
    if (s_orig_vsync != NULL) {
        s_orig_vsync(id, s_orig_vsync_param);
    }
    s_stripe = 0;
    s_vsync_cnt++;
    s_fps_window_frames++;
    uint32_t now = (uint32_t)rtos_get_time();
    if (s_fps_window_ms == 0) {
        s_fps_window_ms = now;
    } else if (now - s_fps_window_ms >= 1000u) {
        s_cam_fps = (s_fps_window_frames * 1000u) / (now - s_fps_window_ms);
        s_fps_window_frames = 0;
        s_fps_window_ms = now;
    }
    /* Sample every 3rd DVP frame (~5 Hz at 15 fps) to keep ISR overhead tiny. */
    s_sample_this_frame = ((s_vsync_cnt % 3u) == 0u) ? 1u : 0u;
}

bk_err_t __wrap_bk_yuv_buf_register_isr(yuv_buf_isr_type_t type_id,
                                        yuv_buf_isr_t isr, void *param)
{
    if (type_id == YUV_BUF_SM0_WR) {
        s_orig_sm0 = isr;
        s_orig_sm0_param = param;
        return __real_bk_yuv_buf_register_isr(type_id,
                                              isr != NULL ? tap_sm0_isr : NULL,
                                              param);
    }
    if (type_id == YUV_BUF_SM1_WR) {
        s_orig_sm1 = isr;
        s_orig_sm1_param = param;
        return __real_bk_yuv_buf_register_isr(type_id,
                                              isr != NULL ? tap_sm1_isr : NULL,
                                              param);
    }
    if (type_id == YUV_BUF_VSYNC_NEGEDGE) {
        s_orig_vsync = isr;
        s_orig_vsync_param = param;
        return __real_bk_yuv_buf_register_isr(type_id,
                                              isr != NULL ? tap_vsync_isr : NULL,
                                              param);
    }
    return __real_bk_yuv_buf_register_isr(type_id, isr, param);
}

#endif /* CONFIG_SYS_CPU1 */
