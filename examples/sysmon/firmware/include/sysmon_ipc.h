/*
 * sysmon_ipc.h — Shared telemetry structures between BK7258 CPU0 (AP/Net) and
 * CPU1 (Media/LCD/PocketJS) as well as the macOS host simulator.
 *
 * Standalone example: lives in examples/sysmon/.
 */
#ifndef BK7258_SYSMON_IPC_H
#define BK7258_SYSMON_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BK7258_SYSMON_IPC_MAGIC 0x5359534Du /* "SYSM" */
#define BK7258_SYSMON_MSG_STATS 1u
#define BK7258_SYSMON_MSG_START_LCD 2u

/* Fixed shared PSRAM regions for tri-core lock-free handover:
 *   0x60200000..0x606DFFFF (4.875 MB): CPU2 PSRAM heap (PocketJS + 2x FB)
 *   0x606E0000..0x606FEFFF (  124 KB): CPU1 -> CPU2 live camera preview (160x120 RGB565)
 *   0x606FF000..0x606FFFFF (    4 KB): CPU0 <-> CPU2 telemetry & status SHM */
#define BK7258_SYSMON_CAM_ADDR         0x606E0000UL
#define BK7258_SYSMON_CAM_MAGIC        0x43414D46u /* "CAMF" */
#define BK7258_SYSMON_CAM_W            160u
#define BK7258_SYSMON_CAM_H            120u

#define BK7258_SYSMON_SHM_ADDR         0x606FF000UL
#define BK7258_SYSMON_CPU2_STATUS_ADDR 0x606FF200UL
#define BK7258_SYSMON_CPU2_MAGIC       0x43505532u /* "CPU2" */

typedef struct {
    uint32_t magic;
    uint32_t seq;         /* seqlock: odd = CPU1 writing, even = frame ready */
    uint16_t width;
    uint16_t height;
    uint32_t frame_count;
    uint32_t cam_fps;
    uint32_t timestamp_ms;
    uint32_t reserved[2];
    uint16_t pixels[BK7258_SYSMON_CAM_W * BK7258_SYSMON_CAM_H];
} bk7258_sysmon_cam_frame_t;

typedef struct {
    uint32_t magic;
    uint32_t stage;       /* 1=start, 2=thread, 3=display_ok, 4=booted, 5=running */
    uint32_t heartbeat;
    uint32_t frame_count;
    uint32_t fps;
    uint32_t render_us;
    uint32_t sram_free_bytes;
    uint32_t psram_free_bytes;
    int32_t last_err;
    char err_msg[80];
} bk7258_sysmon_cpu2_status_t;

/* Payload sent periodically from CPU0 -> CPU1/CPU2. */
typedef struct {
    uint32_t magic;
    uint32_t msg_type;
    uint32_t seq;
    uint32_t uptime_ms;
    uint32_t cpu0_sram_total;
    uint32_t cpu0_sram_free;
    uint32_t cpu0_sram_min_free;
    uint32_t psram_total_bytes;
    uint32_t psram_free_bytes;
    uint32_t psram_min_free_bytes;
    uint32_t cpu0_tasks;
    uint8_t wifi_connected;
    int8_t wifi_rssi;
    uint8_t wifi_channel;
    uint8_t reserved;
    char wifi_ssid[36];
    char ip_addr[20];
    /* Extended V2 firmware telemetry */
    uint8_t mqtt_connected;
    uint8_t mqtt_tls;
    uint8_t mqtt_inflight;
    uint8_t ble_adv;
    uint8_t ble_locked;
    uint8_t rec_active;
    uint8_t cam_up;
    int8_t cam_state;
    uint32_t mqtt_pub_sent;
    uint32_t mqtt_fail;
    uint8_t rtmp_connected;
    uint8_t motion_active;
    uint16_t cam_fps;
    uint32_t cam_frames;
    uint32_t rtmp_sent_frames;
    uint32_t rtmp_sent_bytes;
    uint32_t rtmp_kbps;
    uint32_t rtmp_lost_bytes;
    uint32_t rtmp_ring_used;
    uint32_t motion_episodes;
    uint32_t motion_frames;
} bk7258_sysmon_cpu0_stats_t;

/* Combined telemetry snapshot exposed to JS via globalThis.__bk7258Sysmon.read(). */
typedef struct {
    uint32_t uptime_ms;
    uint32_t cpu0_sram_total;
    uint32_t cpu0_sram_free;
    uint32_t cpu0_sram_min_free;
    uint32_t cpu1_sram_total;
    uint32_t cpu1_sram_free;
    uint32_t cpu1_sram_min_free;
    uint32_t psram_total_bytes;
    uint32_t psram_free_bytes;
    uint32_t psram_min_free_bytes;
    uint32_t cpu0_psram_total;
    uint32_t cpu0_psram_free;
    uint32_t cpu0_tasks;
    uint32_t cpu1_tasks;
    uint8_t wifi_connected;
    int8_t wifi_rssi;
    uint8_t wifi_channel;
    char wifi_ssid[36];
    char ip_addr[20];
    uint32_t fps;
    uint32_t render_us;
    uint32_t frame_count;
    uint32_t qjs_heap_used;
    uint32_t ipc_seq;
    char board_name[32];
    /* Extended V2 + camera telemetry */
    uint8_t mqtt_connected;
    uint8_t mqtt_tls;
    uint8_t mqtt_inflight;
    uint8_t ble_adv;
    uint8_t ble_locked;
    uint8_t rec_active;
    uint8_t cam_up;
    int8_t cam_state;
    uint32_t mqtt_pub_sent;
    uint32_t mqtt_fail;
    uint8_t rtmp_connected;
    uint8_t motion_active;
    uint16_t cam_fps;
    uint32_t cam_frames;
    uint32_t rtmp_sent_frames;
    uint32_t rtmp_sent_bytes;
    uint32_t rtmp_kbps;
    uint32_t rtmp_lost_bytes;
    uint32_t rtmp_ring_used;
    uint32_t motion_episodes;
    uint32_t motion_frames;
} bk7258_sysmon_snapshot_t;

/* Callback supplied by the host (CPU1 or macOS sim) to fill the current snapshot. */
typedef void (*bk7258_sysmon_read_fn)(void *user, bk7258_sysmon_snapshot_t *out);

/* Dual-core entrypoints (CPU0 / CPU1) and tri-core CPU2 entrypoints. */
void sysmon_cpu0_start(void *ipc_handle);
int sysmon_cpu1_on_ipc(uint8_t *data, uint32_t size, void *param);
void sysmon_cpu0_tricore_start(void);
void sysmon_cpu2_start(void);

#ifdef __cplusplus
}
#endif

#endif /* BK7258_SYSMON_IPC_H */
