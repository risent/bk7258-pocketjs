/*
 * sysmon_cpu1.c — BK7258 CPU1 (Media/LCD) PocketJS UI runtime runner.
 *
 * Receives CPU0 system telemetry over media_ipc, merges it with CPU1 SRAM/task
 * and PocketJS FPS/render metrics, and ticks the embedded PocketJS SolidJS UI
 * at the host contract cadence into the ST7701SN 480x854 RGB565 display.
 */
#include <common/bk_include.h>
#if CONFIG_SYS_CPU1

#include "pocket_bk7258.h"
#include "pocket_profile.h"
#include "sysmon_bundle.h"
#include "sysmon_ipc.h"

#include <components/log.h>
#include <os/mem.h>
#include <os/os.h>
#include <string.h>

extern unsigned long uxTaskGetNumberOfTasks(void);

#define TAG "sysmon_c1"

#define POCKETJS_HEAP_LIMIT_BYTES  (2560u * 1024u)
#define POCKETJS_QJS_STACK_BYTES   (48u * 1024u)
#define POCKETJS_TASK_STACK_BYTES  (64u * 1024u)

static beken_mutex_t s_stats_lock = NULL;
static bk7258_sysmon_cpu0_stats_t s_cpu0_stats;
static volatile bool s_ui_started = false;
static uint32_t s_fps = 0;
static uint32_t s_render_us = 0;
static uint32_t s_frame_count = 0;

static void fill_telemetry_snapshot(void *user, bk7258_sysmon_snapshot_t *out)
{
    pocket_bk7258_guest_t *guest = (pocket_bk7258_guest_t *)user;
    memset(out, 0, sizeof(*out));

    if (s_stats_lock != NULL) {
        rtos_lock_mutex(&s_stats_lock);
    }
    bk7258_sysmon_cpu0_stats_t c0 = s_cpu0_stats;
    if (s_stats_lock != NULL) {
        rtos_unlock_mutex(&s_stats_lock);
    }

    out->uptime_ms = c0.uptime_ms != 0 ? c0.uptime_ms : rtos_get_time();
    out->cpu0_sram_total = c0.cpu0_sram_total;
    out->cpu0_sram_free = c0.cpu0_sram_free;
    out->cpu0_sram_min_free = c0.cpu0_sram_min_free;

    out->cpu1_sram_total = (uint32_t)rtos_get_total_heap_size();
    out->cpu1_sram_free = (uint32_t)rtos_get_free_heap_size();
    out->cpu1_sram_min_free = (uint32_t)rtos_get_minimum_free_heap_size();

    out->psram_total_bytes = (uint32_t)rtos_get_psram_total_heap_size();
    out->psram_free_bytes = (uint32_t)rtos_get_psram_free_heap_size();
    out->psram_min_free_bytes = (uint32_t)rtos_get_psram_minimum_free_heap_size();

    out->cpu0_tasks = c0.cpu0_tasks;
    out->cpu1_tasks = (uint32_t)uxTaskGetNumberOfTasks();

    out->wifi_connected = c0.wifi_connected;
    out->wifi_rssi = c0.wifi_rssi;
    out->wifi_channel = c0.wifi_channel;
    strncpy(out->wifi_ssid, c0.wifi_ssid, sizeof(out->wifi_ssid) - 1);
    strncpy(out->ip_addr, c0.ip_addr, sizeof(out->ip_addr) - 1);

    out->fps = s_fps;
    out->render_us = s_render_us;
    out->frame_count = s_frame_count;
    out->qjs_heap_used = (uint32_t)pocket_bk7258_guest_heap_used(guest);
    out->ipc_seq = c0.seq;
    strncpy(out->board_name, "BK7258 EVB (ST7701SN)", sizeof(out->board_name) - 1);
}

static void pocketjs_ui_thread(beken_thread_arg_t arg)
{
    (void)arg;
    BK_LOGI(TAG, "starting PocketJS runtime (%ux%u @ %u Hz, bundle=%u B)\n",
            (unsigned)POCKET_PROFILE_WIDTH,
            (unsigned)POCKET_PROFILE_HEIGHT,
            (unsigned)pocket_profile.tick_hz,
            (unsigned)sysmon_bundle_size);

    pocket_bk7258_display_t *display =
        pocket_bk7258_display_create(POCKET_PROFILE_WIDTH, POCKET_PROFILE_HEIGHT);
    if (display == NULL) {
        BK_LOGE(TAG, "pocket_bk7258_display_create failed\n");
        rtos_delete_thread(NULL);
        return;
    }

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
    pocket_bk7258_guest_t *guest = pocket_bk7258_guest_create(&guest_cfg);
    if (guest == NULL) {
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

    int32_t st = pocket_runtime_set_guest(runtime, pocket_bk7258_guest_vtable(), guest);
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
        BK_LOGE(TAG, "pocket_runtime_boot failed (%d): %s\n",
                (int)st, pocket_bk7258_guest_error(guest));
        pocket_runtime_destroy(runtime);
        pocket_bk7258_guest_destroy(guest);
        pocket_bk7258_display_destroy(display);
        rtos_delete_thread(NULL);
        return;
    }

    uint32_t tick_ms = pocket_profile.tick_hz > 0 ? (1000u / pocket_profile.tick_hz) : 100u;
    if (tick_ms < 10u) {
        tick_ms = 10u;
    }
    uint32_t fps_window_start = rtos_get_time();
    uint32_t fps_window_frames = 0;

    BK_LOGI(TAG, "PocketJS booted OK — entering %u ms tick loop\n", (unsigned)tick_ms);

    for (;;) {
        uint32_t t0_ms = rtos_get_time();
        int32_t tick_st = pocket_runtime_tick(runtime);
        uint32_t t1_ms = rtos_get_time();
        if (tick_st != POCKET_STATUS_OK) {
            BK_LOGE(TAG, "pocket_runtime_tick failed (%d): %s\n",
                    (int)tick_st, pocket_bk7258_guest_error(guest));
            rtos_delay_milliseconds(1000);
            continue;
        }
        uint32_t used_ms = t1_ms >= t0_ms ? (t1_ms - t0_ms) : 0u;
        s_render_us = used_ms * 1000u;
        s_frame_count++;
        fps_window_frames++;

        uint32_t now_ms = t1_ms;
        uint32_t elapsed_ms = now_ms - fps_window_start;
        if (elapsed_ms >= 1000u) {
            s_fps = (fps_window_frames * 1000u) / elapsed_ms;
            fps_window_frames = 0;
            fps_window_start = now_ms;
        }

        uint32_t sleep_ms = tick_ms > used_ms ? (tick_ms - used_ms) : 10u;
        rtos_delay_milliseconds(sleep_ms);
    }
}

int sysmon_cpu1_on_ipc(uint8_t *data, uint32_t size, void *param)
{
    (void)param;
    if (data == NULL || size < sizeof(bk7258_sysmon_cpu0_stats_t)) {
        return 0;
    }
    const bk7258_sysmon_cpu0_stats_t *msg = (const bk7258_sysmon_cpu0_stats_t *)data;
    if (msg->magic != BK7258_SYSMON_IPC_MAGIC) {
        return 0;
    }

    if (s_stats_lock == NULL) {
        rtos_init_mutex(&s_stats_lock);
    }
    if (s_stats_lock != NULL) {
        rtos_lock_mutex(&s_stats_lock);
    }
    s_cpu0_stats = *msg;
    if (s_stats_lock != NULL) {
        rtos_unlock_mutex(&s_stats_lock);
    }

    if (!s_ui_started && msg->msg_type == BK7258_SYSMON_MSG_START_LCD) {
        s_ui_started = true;
        beken_thread_t tid = NULL;
        /* Use PSRAM-backed thread stack so CPU1 SRAM stays free for DMA/LCD. */
        bk_err_t ret = rtos_create_psram_thread(&tid, 4, "pocketjs",
                                                pocketjs_ui_thread,
                                                POCKETJS_TASK_STACK_BYTES, NULL);
        if (ret != BK_OK) {
            BK_LOGE(TAG, "rtos_create_psram_thread(pocketjs) failed: %d\n", (int)ret);
            s_ui_started = false;
        }
    }
    return 0;
}

#endif /* CONFIG_SYS_CPU1 */
