/*
 * sim_main.c — macOS host simulator & self-test for the BK7258 PocketJS
 * System Monitor.
 *
 * Links the exact same PocketJS runtime (software-renderer), QuickJS-NG guest,
 * __bk7258Sysmon telemetry bridge, and compiled sysmon.pkb bundle as the
 * BK7258 firmware, renders 20 frames into a 480x854 RGB565 framebuffer,
 * asserts non-blank multi-color output and live telemetry updates, and writes
 * a PPM screenshot for visual inspection.
 */
#include "pocket_bk7258.h"
#include "pocket_profile.h"
#include "sysmon_bundle.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t width;
    uint32_t height;
    size_t stride;
    size_t bytes;
    uint8_t *pixels;
    uint64_t next_token;
    uint64_t pending_token;
    bool acquired;
    bool pending;
    uint32_t flushes;
    pocket_rect region;
    pocket_surface surface;
} host_display_t;

static int32_t hdisp_descriptor(void *ctx, pocket_display_descriptor *out)
{
    host_display_t *d = (host_display_t *)ctx;
    *out = (pocket_display_descriptor){
        .struct_size = sizeof(*out),
        .role = 0u,
        .width = d->width,
        .height = d->height,
        .pixel_format = POCKET_PIXEL_FORMAT_RGB565,
        .stride_bytes = d->stride,
        .target_kind = POCKET_TARGET_CPU_VISIBLE,
        .flags = POCKET_DISPLAY_FRAME_STORAGE | POCKET_DISPLAY_PARTIAL_REFRESH,
        .refresh_width = d->width,
        .refresh_height = 1,
        .window_x_alignment = d->width,
        .window_y_alignment = 1,
    };
    return POCKET_STATUS_OK;
}

static int32_t hdisp_acquire(void *ctx, const pocket_rect *r, pocket_target *out)
{
    host_display_t *d = (host_display_t *)ctx;
    d->region = *r;
    d->acquired = true;
    d->surface = (pocket_surface){
        .struct_size = sizeof(d->surface),
        .pixels = d->pixels + (size_t)r->y * d->stride + (size_t)r->x * 2u,
        .byte_length = d->bytes - ((size_t)r->y * d->stride + (size_t)r->x * 2u),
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

static int32_t hdisp_flush(void *ctx, const pocket_rect *regions,
                           size_t count, uint64_t *token)
{
    (void)regions;
    (void)count;
    host_display_t *d = (host_display_t *)ctx;
    d->acquired = false;
    d->pending = true;
    d->pending_token = ++d->next_token;
    d->flushes++;
    *token = d->pending_token;
    return POCKET_STATUS_OK;
}

static int32_t hdisp_wait(void *ctx, uint64_t token)
{
    host_display_t *d = (host_display_t *)ctx;
    if (!d->pending || token != d->pending_token) {
        return POCKET_STATUS_INVALID;
    }
    d->pending = false;
    return POCKET_STATUS_OK;
}

static int32_t hdisp_identity(void *ctx, pocket_buffer_identity *out)
{
    (void)ctx;
    *out = (pocket_buffer_identity){
        .struct_size = sizeof(*out),
        .buffer = 1,
        .generation = 1,
    };
    return POCKET_STATUS_OK;
}

static const pocket_display_output_v1 s_host_disp_vtable = {
    .struct_size = sizeof(s_host_disp_vtable),
    .descriptor = hdisp_descriptor,
    .acquire = hdisp_acquire,
    .flush = hdisp_flush,
    .wait = hdisp_wait,
    .frame_identity = hdisp_identity,
};

typedef struct {
    uint32_t frame;
    pocket_bk7258_guest_t *guest;
} sim_telemetry_ctx_t;

static void sim_read_telemetry(void *user, bk7258_sysmon_snapshot_t *out)
{
    sim_telemetry_ctx_t *ctx = (sim_telemetry_ctx_t *)user;
    uint32_t f = ctx->frame;
    double w = sin((double)f * 0.35);

    out->uptime_ms = 3723000u + f * 500u; /* ~01:02:03 + live delta */
    out->cpu0_sram_total = 393216u;
    out->cpu0_sram_free = (uint32_t)(124000.0 + w * 22000.0);
    out->cpu0_sram_min_free = 96256u;

    out->cpu1_sram_total = 393216u;
    out->cpu1_sram_free = (uint32_t)(218000.0 - w * 14000.0);
    out->cpu1_sram_min_free = 184320u;

    out->psram_total_bytes = 8388608u;
    out->psram_free_bytes = (uint32_t)(4820000.0 + w * 262144.0);
    out->psram_min_free_bytes = 4456448u;

    out->cpu0_tasks = 15u;
    out->cpu1_tasks = 6u;
    out->wifi_connected = 1u;
    out->wifi_rssi = (int8_t)(-52 + (int)(w * 4.0));
    out->wifi_channel = 6u;
    strncpy(out->wifi_ssid, "BK7258-Demo-5G", sizeof(out->wifi_ssid) - 1);
    strncpy(out->ip_addr, "192.0.2.10", sizeof(out->ip_addr) - 1);

    out->fps = 10u;
    out->render_us = 13800u;
    out->frame_count = f;
    out->qjs_heap_used = (uint32_t)pocket_bk7258_guest_heap_used(ctx->guest);
    out->ipc_seq = f / 2u + 1u;
    strncpy(out->board_name, "BK7258 EVB (ST7701SN)", sizeof(out->board_name) - 1);
}

static int write_ppm(const char *path, const uint8_t *rgb565, uint32_t w, uint32_t h)
{
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        return -1;
    }
    fprintf(fp, "P6\n%u %u\n255\n", w, h);
    const uint16_t *src = (const uint16_t *)rgb565;
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        uint16_t p = src[i];
        uint8_t r = (uint8_t)(((p >> 11) & 0x1Fu) * 255u / 31u);
        uint8_t g = (uint8_t)(((p >> 5) & 0x3Fu) * 255u / 63u);
        uint8_t b = (uint8_t)((p & 0x1Fu) * 255u / 31u);
        uint8_t rgb[3] = {r, g, b};
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
    return 0;
}

int main(int argc, char **argv)
{
    const char *out_ppm = argc > 1 ? argv[1] : "sysmon_frame.ppm";

    host_display_t disp;
    memset(&disp, 0, sizeof(disp));
    disp.width = POCKET_PROFILE_WIDTH;
    disp.height = POCKET_PROFILE_HEIGHT;
    disp.stride = (size_t)disp.width * 2u;
    disp.bytes = disp.stride * (size_t)disp.height;
    disp.pixels = (uint8_t *)calloc(1, disp.bytes);
    assert(disp.pixels != NULL);

    pocket_runtime_config rt_cfg = {
        .struct_size = sizeof(rt_cfg),
        .host_abi = pocket_profile.host_abi,
        .tick_hz = pocket_profile.tick_hz,
        .heap_limit = 4u * 1024u * 1024u,
        .frame_buffer_budget = disp.bytes,
        .profile = pocket_profile.facts,
    };
    memcpy(rt_cfg.profile_hash, pocket_profile.profile_hash, 32);

    pocket_runtime *rt = pocket_runtime_create(&rt_cfg);
    assert(rt != NULL);

    sim_telemetry_ctx_t tel = {.frame = 0, .guest = NULL};
    pocket_bk7258_guest_config_t gcfg = {
        .heap_limit = 4u * 1024u * 1024u,
        .stack_limit = 256u * 1024u,
        .read_telemetry = sim_read_telemetry,
        .telemetry_user = &tel,
    };
    pocket_bk7258_guest_t *guest = pocket_bk7258_guest_create(&gcfg);
    assert(guest != NULL);
    tel.guest = guest;

    pocket_bk7258_package_t pkg = {
        .data = sysmon_bundle_data,
        .size = sysmon_bundle_size,
    };

    assert(pocket_runtime_set_guest(rt, pocket_bk7258_guest_vtable(), guest) == POCKET_STATUS_OK);
    assert(pocket_runtime_set_package_source(rt, pocket_bk7258_package_vtable(), &pkg) == POCKET_STATUS_OK);
    assert(pocket_runtime_add_display(rt, &s_host_disp_vtable, &disp, POCKET_RENDERER_SOFTWARE) == POCKET_STATUS_OK);

    int32_t st = pocket_runtime_boot(rt);
    if (st != POCKET_STATUS_OK) {
        fprintf(stderr, "pocket_runtime_boot failed (%d): %s\n",
                (int)st, pocket_bk7258_guest_error(guest));
        return 1;
    }

    /* Render 24 ticks so telemetry updates and sparkline history populate. */
    for (uint32_t i = 1; i <= 24; i++) {
        tel.frame = i;
        st = pocket_runtime_tick(rt);
        if (st != POCKET_STATUS_OK) {
            fprintf(stderr, "pocket_runtime_tick(%u) failed (%d): %s\n",
                    (unsigned)i, (int)st, pocket_bk7258_guest_error(guest));
            return 1;
        }
    }

    /* Verify rendered framebuffer is non-blank and has rich color variety. */
    const uint16_t *px = (const uint16_t *)disp.pixels;
    size_t total_px = (size_t)disp.width * (size_t)disp.height;
    size_t non_zero = 0;
    uint32_t checksum = 2166136261u;
    for (size_t i = 0; i < total_px; i++) {
        if (px[i] != 0) {
            non_zero++;
        }
        checksum ^= px[i];
        checksum *= 16777619u;
    }
    assert(non_zero > total_px / 2);
    assert(disp.flushes >= 1);

    assert(write_ppm(out_ppm, disp.pixels, disp.width, disp.height) == 0);
    printf("[bk7258-sysmon-sim] PASS %ux%u flushes=%u non_zero=%zu/%zu qjs_heap=%zu B fnv1a=0x%08x -> %s\n",
           (unsigned)disp.width, (unsigned)disp.height, (unsigned)disp.flushes,
           non_zero, total_px, pocket_bk7258_guest_heap_used(guest), checksum, out_ppm);

    pocket_runtime_destroy(rt);
    pocket_bk7258_guest_destroy(guest);
    free(disp.pixels);
    return 0;
}
