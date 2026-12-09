/*
 * sysmon_cpu0_hook.c — Lightweight CPU0 telemetry publisher & CPU2 launcher for
 * the tri-core test build (original media_transfer on CPU0+CPU1, PocketJS on CPU2).
 *
 * Non-release diagnostic feature: staged ONLY into projects/media_transfer_sysmon_cpu2.
 * Writes CPU0 metrics into fixed shared PSRAM (BK7258_SYSMON_SHM_ADDR) every 500 ms
 * so CPU1 and media_ipc are completely untouched.
 */
#include <common/bk_include.h>
#if CONFIG_SYS_CPU0

#include "sysmon_ipc.h"

#include <components/log.h>
#include <components/netif.h>
#include <driver/gpio.h>
#include <driver/pwr_clk.h>
#include <modules/pm.h>
#include <modules/wifi.h>
#include <os/os.h>
#include <os/str.h>
#include <soc/gpio_map.h>
#include <string.h>

#include "cli.h"

#if CONFIG_CACHE_ENABLE
#include "cache.h"
#endif

extern unsigned long uxTaskGetNumberOfTasks(void);

/* Read-only V2 telemetry getters injected into staged media_transfer_sysmon_cpu2. */
__attribute__((weak)) void sysmon_v2_mqtt_stats(uint8_t *connected, uint8_t *tls,
                                                uint8_t *inflight, uint32_t *pub_sent,
                                                uint32_t *fail)
{
    if (connected) *connected = 0;
    if (tls) *tls = 0;
    if (inflight) *inflight = 0;
    if (pub_sent) *pub_sent = 0;
    if (fail) *fail = 0;
}

__attribute__((weak)) void sysmon_v2_rtmp_stats(uint8_t *cam_up, int8_t *cam_state,
                                                uint8_t *connected, uint32_t *sent_frames,
                                                uint32_t *sent_bytes, uint32_t *lost_bytes,
                                                uint32_t *ring_used, uint8_t *rec_active)
{
    if (cam_up) *cam_up = 0;
    if (cam_state) *cam_state = 0;
    if (connected) *connected = 0;
    if (sent_frames) *sent_frames = 0;
    if (sent_bytes) *sent_bytes = 0;
    if (lost_bytes) *lost_bytes = 0;
    if (ring_used) *ring_used = 0;
    if (rec_active) *rec_active = 0;
}

__attribute__((weak)) void sysmon_v2_motion_stats(uint8_t *active, uint32_t *episodes,
                                                  uint32_t *frames)
{
    if (active) *active = 0;
    if (episodes) *episodes = 0;
    if (frames) *frames = 0;
}

__attribute__((weak)) void sysmon_v2_ble_stats(uint8_t *adv, uint8_t *locked)
{
    if (adv) *adv = 0;
    if (locked) *locked = 0;
}

static volatile int s_cam_preview_on = 1;

int sysmon_cam_preview_enabled(void)
{
    return s_cam_preview_on;
}

#define TAG "sysmon_c0"

static bk7258_sysmon_cpu0_stats_t s_last_stats;
static uint32_t s_seq = 0;
static uint32_t s_prev_rtmp_bytes = 0;
static uint32_t s_prev_rtmp_ms = 0;
static uint32_t s_last_rtmp_kbps = 0;

static void sample_cpu0_stats(bk7258_sysmon_cpu0_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    out->magic = BK7258_SYSMON_IPC_MAGIC;
    out->msg_type = BK7258_SYSMON_MSG_STATS;
    out->seq = ++s_seq;
    out->uptime_ms = rtos_get_time();

    out->cpu0_sram_total = (uint32_t)rtos_get_total_heap_size();
    out->cpu0_sram_free = (uint32_t)rtos_get_free_heap_size();
    out->cpu0_sram_min_free = (uint32_t)rtos_get_minimum_free_heap_size();

    out->psram_total_bytes = (uint32_t)rtos_get_psram_total_heap_size();
    out->psram_free_bytes = (uint32_t)rtos_get_psram_free_heap_size();
    out->psram_min_free_bytes = (uint32_t)rtos_get_psram_minimum_free_heap_size();

    out->cpu0_tasks = (uint32_t)uxTaskGetNumberOfTasks();

    wifi_link_status_t link;
    memset(&link, 0, sizeof(link));
    if (bk_wifi_sta_get_link_status(&link) == BK_OK &&
        link.state == WIFI_LINKSTATE_STA_GOT_IP) {
        out->wifi_connected = 1;
        out->wifi_rssi = (int8_t)link.rssi;
        out->wifi_channel = (uint8_t)link.channel;
        strncpy(out->wifi_ssid, (const char *)link.ssid, sizeof(out->wifi_ssid) - 1);
    } else {
        out->wifi_connected = 0;
        out->wifi_rssi = -127;
        out->wifi_channel = 0;
        strncpy(out->wifi_ssid, "DISCONNECTED", sizeof(out->wifi_ssid) - 1);
    }

    netif_ip4_config_t ip4;
    memset(&ip4, 0, sizeof(ip4));
    if (bk_netif_get_ip4_config(NETIF_IF_STA, &ip4) == BK_OK && ip4.ip[0] != '\0') {
        strncpy(out->ip_addr, ip4.ip, sizeof(out->ip_addr) - 1);
    } else {
        strncpy(out->ip_addr, "0.0.0.0", sizeof(out->ip_addr) - 1);
    }

    /* Extended V2 firmware telemetry */
    sysmon_v2_mqtt_stats(&out->mqtt_connected, &out->mqtt_tls, &out->mqtt_inflight,
                         &out->mqtt_pub_sent, &out->mqtt_fail);
    sysmon_v2_rtmp_stats(&out->cam_up, &out->cam_state, &out->rtmp_connected,
                         &out->rtmp_sent_frames, &out->rtmp_sent_bytes,
                         &out->rtmp_lost_bytes, &out->rtmp_ring_used, &out->rec_active);
    sysmon_v2_motion_stats(&out->motion_active, &out->motion_episodes, &out->motion_frames);
    sysmon_v2_ble_stats(&out->ble_adv, &out->ble_locked);

    if (s_prev_rtmp_ms != 0 && out->uptime_ms > s_prev_rtmp_ms) {
        uint32_t dt = out->uptime_ms - s_prev_rtmp_ms;
        if (dt >= 500u) {
            uint32_t db = out->rtmp_sent_bytes >= s_prev_rtmp_bytes
                              ? (out->rtmp_sent_bytes - s_prev_rtmp_bytes)
                              : 0u;
            s_last_rtmp_kbps = (db * 8u) / dt; /* bytes * 8 / ms == kbps */
            s_prev_rtmp_bytes = out->rtmp_sent_bytes;
            s_prev_rtmp_ms = out->uptime_ms;
        }
    } else {
        s_prev_rtmp_bytes = out->rtmp_sent_bytes;
        s_prev_rtmp_ms = out->uptime_ms;
    }
    out->rtmp_kbps = s_last_rtmp_kbps;

    /* Read camera tap FPS / frame counter from shared PSRAM header. */
    bk7258_sysmon_cam_frame_t *cam =
        (bk7258_sysmon_cam_frame_t *)(uintptr_t)BK7258_SYSMON_CAM_ADDR;
#if CONFIG_CACHE_ENABLE
    flush_dcache((void *)cam, 32);
#endif
    if (cam->magic == BK7258_SYSMON_CAM_MAGIC) {
        out->cam_fps = (uint16_t)cam->cam_fps;
        out->cam_frames = cam->frame_count;
    }
}

static void publish_shm(const bk7258_sysmon_cpu0_stats_t *stats)
{
    bk7258_sysmon_cpu0_stats_t *shm =
        (bk7258_sysmon_cpu0_stats_t *)(uintptr_t)BK7258_SYSMON_SHM_ADDR;
    memcpy(shm, stats, sizeof(*stats));
#if CONFIG_CACHE_ENABLE
    flush_dcache((void *)shm, sizeof(*stats));
#endif
}

static void cli_sysmon_cmd(char *pcWriteBuffer, int xWriteBufferLen,
                           int argc, char **argv)
{
    (void)pcWriteBuffer;
    (void)xWriteBufferLen;
    if (argc >= 3 && os_strcmp(argv[1], "cam") == 0) {
        s_cam_preview_on = (os_strcmp(argv[2], "on") == 0 || os_strcmp(argv[2], "1") == 0) ? 1 : 0;
        os_printf("[sysmon/cpu2] cam_preview=%d\r\n", s_cam_preview_on);
        return;
    }
    bk7258_sysmon_cpu2_status_t *c2_shm =
        (bk7258_sysmon_cpu2_status_t *)(uintptr_t)BK7258_SYSMON_CPU2_STATUS_ADDR;
#if CONFIG_CACHE_ENABLE
    flush_dcache((void *)c2_shm, sizeof(*c2_shm));
#endif
    bk7258_sysmon_cpu2_status_t c2 = *c2_shm;
    os_printf("[sysmon/cpu2] seq=%u up=%ums c0_sram=%u/%u tasks=%u wifi=%u(%s %ddBm %s)\r\n",
              (unsigned)s_last_stats.seq,
              (unsigned)s_last_stats.uptime_ms,
              (unsigned)s_last_stats.cpu0_sram_free,
              (unsigned)s_last_stats.cpu0_sram_total,
              (unsigned)s_last_stats.cpu0_tasks,
              (unsigned)s_last_stats.wifi_connected,
              s_last_stats.wifi_ssid,
              (int)s_last_stats.wifi_rssi,
              s_last_stats.ip_addr);
    os_printf("[sysmon/cpu2] mqtt=%u(pub=%u fail=%u) cam=%u(st=%d fps=%u f=%u) rtmp=%u(%ukbps sent=%u) mot=%u(ep=%u)\r\n",
              (unsigned)s_last_stats.mqtt_connected,
              (unsigned)s_last_stats.mqtt_pub_sent,
              (unsigned)s_last_stats.mqtt_fail,
              (unsigned)s_last_stats.cam_up,
              (int)s_last_stats.cam_state,
              (unsigned)s_last_stats.cam_fps,
              (unsigned)s_last_stats.cam_frames,
              (unsigned)s_last_stats.rtmp_connected,
              (unsigned)s_last_stats.rtmp_kbps,
              (unsigned)s_last_stats.rtmp_sent_frames,
              (unsigned)s_last_stats.motion_active,
              (unsigned)s_last_stats.motion_episodes);
    os_printf("[sysmon/cpu2] c2_magic=0x%08x stage=%u hb=%u frames=%u fps=%u render=%uus c2_sram=%u c2_psram=%u err=%d (%s)\r\n",
              (unsigned)c2.magic,
              (unsigned)c2.stage,
              (unsigned)c2.heartbeat,
              (unsigned)c2.frame_count,
              (unsigned)c2.fps,
              (unsigned)c2.render_us,
              (unsigned)c2.sram_free_bytes,
              (unsigned)c2.psram_free_bytes,
              (int)c2.last_err,
              c2.err_msg[0] ? c2.err_msg : "ok");
}

static const struct cli_command s_sysmon_cmds[] = {
    {"sysmon", "print BK7258 CPU2 PocketJS system monitor telemetry", cli_sysmon_cmd},
};

static void sysmon_c0_tricore_thread(beken_thread_arg_t arg)
{
    (void)arg;
    /* Let CPU0's media_transfer / V2 tasks finish initial boot before starting CPU2. */
    rtos_delay_milliseconds(500);

    /* Ensure PSRAM, VIDP/LCD power domain, LCD clock, and LCD external LDO are
     * voted ON from CPU0: on BK7258, bk_pm_module_vote_power_ctrl() and
     * bk_pm_module_vote_ctrl_external_ldo() are no-ops on CONFIG_SYS_CPU2.
     * Keep CPU0 frequency untouched so Wi-Fi/BLE/audio stability is unaffected. */
    bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_APP, PM_POWER_MODULE_STATE_ON);
    bk_pm_module_vote_power_ctrl(PM_POWER_SUB_MODULE_NAME_VIDP_LCD, PM_POWER_MODULE_STATE_ON);
    bk_pm_clock_ctrl(PM_CLK_ID_DISP, CLK_PWR_CTRL_PWR_UP);
    bk_pm_module_vote_ctrl_external_ldo(GPIO_CTRL_LDO_MODULE_LCD, LCD_LDO_CTRL_GPIO,
                                        GPIO_OUTPUT_STATE_HIGH);

    /* Clear CPU2 status & camera preview headers in shared PSRAM before boot. */
    bk7258_sysmon_cpu2_status_t *c2_shm =
        (bk7258_sysmon_cpu2_status_t *)(uintptr_t)BK7258_SYSMON_CPU2_STATUS_ADDR;
    memset(c2_shm, 0, sizeof(*c2_shm));
    bk7258_sysmon_cam_frame_t *cam_shm =
        (bk7258_sysmon_cam_frame_t *)(uintptr_t)BK7258_SYSMON_CAM_ADDR;
    memset(cam_shm, 0, 32);
#if CONFIG_CACHE_ENABLE
    flush_dcache((void *)c2_shm, sizeof(*c2_shm));
    flush_dcache((void *)cam_shm, 32);
#endif

    sample_cpu0_stats(&s_last_stats);
    publish_shm(&s_last_stats);

    BK_LOGI(TAG, "booting CPU2 for PocketJS system monitor (SHM=0x%08x)\n",
            (unsigned)BK7258_SYSMON_SHM_ADDR);
    bk_pm_module_vote_boot_cp2_ctrl(PM_BOOT_CP2_MODULE_NAME_APP, PM_POWER_MODULE_STATE_ON);

    for (;;) {
        sample_cpu0_stats(&s_last_stats);
        publish_shm(&s_last_stats);
        rtos_delay_milliseconds(500);
    }
}

void sysmon_cpu0_tricore_start(void)
{
    cli_register_commands(s_sysmon_cmds, sizeof(s_sysmon_cmds) / sizeof(s_sysmon_cmds[0]));

    beken_thread_t tid = NULL;
    bk_err_t ret = rtos_create_thread(&tid, 7, "sysmon_c0",
                                      sysmon_c0_tricore_thread, 3072, NULL);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "failed to create sysmon_c0 thread: %d\n", (int)ret);
    }
}

#endif /* CONFIG_SYS_CPU0 */
