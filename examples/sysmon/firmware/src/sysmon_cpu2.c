/*
 * sysmon_cpu2.c — BK7258 CPU2 standalone PocketJS System Monitor runtime.
 *
 * Runs entirely on CPU2 so CPU0 (V2 app/MQTT/BLE/RTMP) and CPU1 (camera/H.264)
 * are completely unaffected. Directly opens ST7701SN 480x854 RGB565 via
 * lcd_display_service_init() + lcd_display_open(), reads CPU0 telemetry from
 * shared PSRAM (BK7258_SYSMON_SHM_ADDR), and ticks PocketJS + QuickJS-NG.
 */
#include <common/bk_include.h>
#if CONFIG_SYS_CPU2

#include "pocket_bk7258.h"
#include "pocket_profile.h"
#include "sysmon_bundle.h"
#include "sysmon_ipc.h"

#include <components/log.h>
#include <driver/lcd.h>
#include <driver/media_types.h>
#include <os/mem.h>
#include <os/os.h>
#include <string.h>

#if CONFIG_CACHE_ENABLE
#include "cache.h"
#endif

extern unsigned long uxTaskGetNumberOfTasks(void);

#define TAG "sysmon_c2"

#define POCKETJS_HEAP_LIMIT_BYTES  (3072u * 1024u)
#define POCKETJS_QJS_STACK_BYTES   (64u * 1024u)
#define POCKETJS_TASK_STACK_BYTES  (96u * 1024u)

static uint32_t s_fps = 0;
static uint32_t s_render_us = 0;
static uint32_t s_frame_count = 0;
static uint32_t s_hb = 0;
static pocket_bk7258_guest_t *s_guest = NULL;

static void publish_cpu2_status(uint32_t stage, int32_t err)
{
    volatile bk7258_sysmon_cpu2_status_t *st =
        (volatile bk7258_sysmon_cpu2_status_t *)(uintptr_t)BK7258_SYSMON_CPU2_STATUS_ADDR;
    st->magic = BK7258_SYSMON_CPU2_MAGIC;
    st->stage = stage;
    st->heartbeat = ++s_hb;
    st->frame_count = s_frame_count;
    st->fps = s_fps;
    st->render_us = s_render_us;
    st->sram_free_bytes = (uint32_t)rtos_get_free_heap_size();
    st->psram_free_bytes = (uint32_t)rtos_get_psram_free_heap_size();
    st->last_err = err;
}

static void read_cpu0_shm(bk7258_sysmon_cpu0_stats_t *out)
{
    bk7258_sysmon_cpu0_stats_t *shm =
        (bk7258_sysmon_cpu0_stats_t *)(uintptr_t)BK7258_SYSMON_SHM_ADDR;
#if CONFIG_CACHE_ENABLE
    flush_dcache((void *)shm, sizeof(*out));
#endif
    bk7258_sysmon_cpu0_stats_t snap;
    memcpy(&snap, shm, sizeof(snap));
    if (snap.magic == BK7258_SYSMON_IPC_MAGIC) {
        *out = snap;
    } else {
        memset(out, 0, sizeof(*out));
    }
}

static void fill_telemetry_snapshot(void *user, bk7258_sysmon_snapshot_t *out)
{
    (void)user;
    memset(out, 0, sizeof(*out));

    bk7258_sysmon_cpu0_stats_t c0;
    read_cpu0_shm(&c0);

    out->uptime_ms = c0.uptime_ms != 0 ? c0.uptime_ms : rtos_get_time();
    out->cpu0_sram_total = c0.cpu0_sram_total;
    out->cpu0_sram_free = c0.cpu0_sram_free;
    out->cpu0_sram_min_free = c0.cpu0_sram_min_free;

    /* Show CPU2 (PocketJS UI core) SRAM in the second memory bar. */
    out->cpu1_sram_total = (uint32_t)rtos_get_total_heap_size();
    out->cpu1_sram_free = (uint32_t)rtos_get_free_heap_size();
    out->cpu1_sram_min_free = (uint32_t)rtos_get_minimum_free_heap_size();

    out->psram_total_bytes = (uint32_t)rtos_get_psram_total_heap_size();
    out->psram_free_bytes = (uint32_t)rtos_get_psram_free_heap_size();
    out->psram_min_free_bytes = (uint32_t)rtos_get_psram_minimum_free_heap_size();
    out->cpu0_psram_total = c0.psram_total_bytes;
    out->cpu0_psram_free = c0.psram_free_bytes;

    out->cpu0_tasks = c0.cpu0_tasks;
    out->cpu1_tasks = (uint32_t)uxTaskGetNumberOfTasks();

    out->wifi_connected = c0.wifi_connected;
    out->wifi_rssi = c0.wifi_rssi;
    out->wifi_channel = c0.wifi_channel;
    strncpy(out->wifi_ssid,
            c0.wifi_ssid[0] ? c0.wifi_ssid : "DISCONNECTED",
            sizeof(out->wifi_ssid) - 1);
    strncpy(out->ip_addr,
            c0.ip_addr[0] ? c0.ip_addr : "0.0.0.0",
            sizeof(out->ip_addr) - 1);

    out->fps = s_fps;
    out->render_us = s_render_us;
    out->frame_count = s_frame_count;
    out->qjs_heap_used = (uint32_t)pocket_bk7258_guest_heap_used(s_guest);
    out->ipc_seq = c0.seq;
    strncpy(out->board_name, "BK7258 CPU2 (ST7701SN)", sizeof(out->board_name) - 1);

    out->mqtt_connected = c0.mqtt_connected;
    out->mqtt_tls = c0.mqtt_tls;
    out->mqtt_inflight = c0.mqtt_inflight;
    out->mqtt_pub_sent = c0.mqtt_pub_sent;
    out->mqtt_fail = c0.mqtt_fail;
    out->ble_adv = c0.ble_adv;
    out->ble_locked = c0.ble_locked;
    out->rec_active = c0.rec_active;
    out->cam_up = c0.cam_up;
    out->cam_state = c0.cam_state;
    out->cam_fps = c0.cam_fps;
    out->cam_frames = c0.cam_frames;
    out->rtmp_connected = c0.rtmp_connected;
    out->rtmp_sent_frames = c0.rtmp_sent_frames;
    out->rtmp_sent_bytes = c0.rtmp_sent_bytes;
    out->rtmp_kbps = c0.rtmp_kbps;
    out->rtmp_lost_bytes = c0.rtmp_lost_bytes;
    out->rtmp_ring_used = c0.rtmp_ring_used;
    out->motion_active = c0.motion_active;
    out->motion_episodes = c0.motion_episodes;
    out->motion_frames = c0.motion_frames;
}

static void cam_overlay_thread(beken_thread_arg_t arg)
{
    pocket_bk7258_display_t *disp = (pocket_bk7258_display_t *)arg;
    for (;;) {
        pocket_bk7258_display_refresh_cam_front(disp);
        rtos_delay_milliseconds(100);
    }
}

static void pocketjs_cpu2_thread(beken_thread_arg_t arg)
{
    (void)arg;
    publish_cpu2_status(2, 0);
    BK_LOGI(TAG, "CPU2 PocketJS init (%ux%u @ %u Hz, bundle=%u B, psram=%u B)\n",
            (unsigned)POCKET_PROFILE_WIDTH,
            (unsigned)POCKET_PROFILE_HEIGHT,
            (unsigned)pocket_profile.tick_hz,
            (unsigned)sysmon_bundle_size,
            (unsigned)rtos_get_psram_free_heap_size());

    pocket_bk7258_display_t *display =
        pocket_bk7258_display_create(POCKET_PROFILE_WIDTH, POCKET_PROFILE_HEIGHT);
    if (display == NULL) {
        publish_cpu2_status(2, -10);
        BK_LOGE(TAG, "pocket_bk7258_display_create failed\n");
        rtos_delete_thread(NULL);
        return;
    }
    publish_cpu2_status(3, 0);

    pocket_runtime_config rt_cfg = {
        .struct_size = sizeof(rt_cfg),
        .host_abi = pocket_profile.host_abi,
        .tick_hz = pocket_profile.tick_hz,
        .heap_limit = POCKETJS_HEAP_LIMIT_BYTES,
        .frame_buffer_budget = pocket_bk7258_display_budget_bytes(display),
        .profile = pocket_profile.facts,
    };
    memcpy(rt_cfg.profile_hash, pocket_profile.profile_hash, 32);

    pocket_runtime *runtime = pocket_runtime_create(&rt_cfg);
    if (runtime == NULL) {
        BK_LOGE(TAG, "pocket_runtime_create failed\n");
        pocket_bk7258_display_destroy(display);
        rtos_delete_thread(NULL);
        return;
    }

    pocket_bk7258_guest_config_t guest_cfg = {
        .heap_limit = POCKETJS_HEAP_LIMIT_BYTES,
        .stack_limit = POCKETJS_QJS_STACK_BYTES,
        .read_telemetry = fill_telemetry_snapshot,
        .telemetry_user = NULL,
    };
    s_guest = pocket_bk7258_guest_create(&guest_cfg);
    if (s_guest == NULL) {
        BK_LOGE(TAG, "pocket_bk7258_guest_create failed\n");
        pocket_runtime_destroy(runtime);
        pocket_bk7258_display_destroy(display);
        rtos_delete_thread(NULL);
        return;
    }

    pocket_bk7258_package_t pkg = {
        .data = sysmon_bundle_data,
        .size = sysmon_bundle_size,
    };

    int32_t st = pocket_runtime_set_guest(runtime, pocket_bk7258_guest_vtable(), s_guest);
    if (st == POCKET_STATUS_OK) {
        st = pocket_runtime_set_package_source(runtime, pocket_bk7258_package_vtable(), &pkg);
    }
    if (st == POCKET_STATUS_OK) {
        st = pocket_runtime_add_display(runtime, pocket_bk7258_display_vtable(),
                                        display, POCKET_RENDERER_SOFTWARE);
    }
    if (st == POCKET_STATUS_OK) {
        st = pocket_runtime_boot(runtime);
    }
    if (st != POCKET_STATUS_OK) {
        volatile bk7258_sysmon_cpu2_status_t *cst =
            (volatile bk7258_sysmon_cpu2_status_t *)(uintptr_t)BK7258_SYSMON_CPU2_STATUS_ADDR;
        const char *emsg = pocket_bk7258_guest_error(s_guest);
        if (emsg != NULL) {
            size_t n = 0;
            while (n < sizeof(cst->err_msg) - 1 && emsg[n] != '\0') {
                cst->err_msg[n] = emsg[n];
                n++;
            }
            cst->err_msg[n] = '\0';
        }
        publish_cpu2_status(3, st);
        BK_LOGE(TAG, "pocket_runtime_boot failed (%d): %s\n",
                (int)st, pocket_bk7258_guest_error(s_guest));
        pocket_runtime_destroy(runtime);
        pocket_bk7258_guest_destroy(s_guest);
        s_guest = NULL;
        pocket_bk7258_display_destroy(display);
        rtos_delete_thread(NULL);
        return;
    }
    publish_cpu2_status(4, 0);

    /* Start lightweight 10 Hz camera preview overlay task (blits 160x120 -> 320x240
     * RGB565 directly into front buffer in <0.4 ms whenever CPU1 publishes a frame). */
    beken_thread_t cam_tid = NULL;
    (void)rtos_create_thread(&cam_tid, 5, "cam_blit", cam_overlay_thread, 2048, display);

    uint32_t tick_ms = pocket_profile.tick_hz > 0 ? (1000u / pocket_profile.tick_hz) : 100u;
    if (tick_ms < 10u) {
        tick_ms = 10u;
    }
    uint32_t fps_window_start = rtos_get_time();
    uint32_t fps_window_frames = 0;

    BK_LOGI(TAG, "CPU2 PocketJS booted OK — entering %u ms tick loop\n", (unsigned)tick_ms);

    for (;;) {
        uint32_t t0_ms = rtos_get_time();
        int32_t tick_st = pocket_runtime_tick(runtime);
        uint32_t t1_ms = rtos_get_time();
        if (tick_st != POCKET_STATUS_OK) {
            publish_cpu2_status(5, tick_st);
            BK_LOGE(TAG, "pocket_runtime_tick failed (%d): %s\n",
                    (int)tick_st, pocket_bk7258_guest_error(s_guest));
            rtos_delay_milliseconds(1000);
            continue;
        }
        uint32_t used_ms = t1_ms >= t0_ms ? (t1_ms - t0_ms) : 0u;
        s_render_us = used_ms * 1000u;
        s_frame_count++;
        fps_window_frames++;

        uint32_t elapsed_ms = t1_ms - fps_window_start;
        if (elapsed_ms >= 1000u) {
            s_fps = (fps_window_frames * 1000u) / elapsed_ms;
            fps_window_frames = 0;
            fps_window_start = t1_ms;
        }
        publish_cpu2_status(5, 0);

        uint32_t sleep_ms = tick_ms > used_ms ? (tick_ms - used_ms) : 10u;
        rtos_delay_milliseconds(sleep_ms);
    }
}

void sysmon_cpu2_start(void)
{
    publish_cpu2_status(1, 0);
    beken_thread_t tid = NULL;
    bk_err_t ret = rtos_create_psram_thread(&tid, 4, "pocketjs",
                                            pocketjs_cpu2_thread,
                                            POCKETJS_TASK_STACK_BYTES, NULL);
    if (ret != BK_OK) {
        publish_cpu2_status(1, (int32_t)ret);
        BK_LOGE(TAG, "rtos_create_psram_thread(pocketjs) failed: %d\n", (int)ret);
    }
}

#endif /* CONFIG_SYS_CPU2 */
