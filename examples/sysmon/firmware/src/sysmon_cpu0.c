/*
 * sysmon_cpu0.c — BK7258 CPU0 (AP/Net) telemetry publisher & LCD trigger.
 *
 * Opens the ST7701SN 480x854 display pipeline on CPU1 via media_app, tells CPU1
 * to launch the PocketJS UI runtime over media_ipc, and streams live CPU0
 * memory/Wi-Fi/FreeRTOS telemetry every 500 ms.
 */
#include <common/bk_include.h>
#if CONFIG_SYS_CPU0

#include "sysmon_ipc.h"

#include <components/log.h>
#include <components/netif.h>
#include <modules/wifi.h>
#include <os/os.h>
#include <os/str.h>
#include <string.h>

#include "cli.h"
#include "lcd_act.h"
#include "media_app.h"
#include "media_ipc.h"

extern unsigned long uxTaskGetNumberOfTasks(void);

#define TAG "sysmon_c0"

static meida_ipc_t s_ipc = NULL;
static bk7258_sysmon_cpu0_stats_t s_last_stats;
static uint32_t s_seq = 0;

static const lcd_open_t s_lcd_open = {
    .device_ppi = PPI_480X854,
    .device_name = "st7701sn",
};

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
}

static void cli_sysmon_cmd(char *pcWriteBuffer, int xWriteBufferLen,
                           int argc, char **argv)
{
    (void)pcWriteBuffer;
    (void)xWriteBufferLen;
    (void)argc;
    (void)argv;
    os_printf("[sysmon] seq=%u up=%ums c0_sram=%u/%u(min=%u) psram=%u/%u(min=%u) tasks=%u wifi=%u(%s %ddBm %s)\r\n",
              (unsigned)s_last_stats.seq,
              (unsigned)s_last_stats.uptime_ms,
              (unsigned)s_last_stats.cpu0_sram_free,
              (unsigned)s_last_stats.cpu0_sram_total,
              (unsigned)s_last_stats.cpu0_sram_min_free,
              (unsigned)s_last_stats.psram_free_bytes,
              (unsigned)s_last_stats.psram_total_bytes,
              (unsigned)s_last_stats.psram_min_free_bytes,
              (unsigned)s_last_stats.cpu0_tasks,
              (unsigned)s_last_stats.wifi_connected,
              s_last_stats.wifi_ssid,
              (int)s_last_stats.wifi_rssi,
              s_last_stats.ip_addr);
}

static const struct cli_command s_sysmon_cmds[] = {
    {"sysmon", "print BK7258 PocketJS system monitor telemetry", cli_sysmon_cmd},
};

static void sysmon_pub_thread(beken_thread_arg_t arg)
{
    (void)arg;
    BK_LOGI(TAG, "opening ST7701SN 480x854 LCD pipeline\n");
    bk_err_t ret = media_app_lcd_pipeline_disp_open((lcd_open_t *)&s_lcd_open);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "media_app_lcd_pipeline_disp_open failed: %d\n", (int)ret);
    }

    /* Kick CPU1 to launch the PocketJS renderer task. */
    bk7258_sysmon_cpu0_stats_t start_msg;
    sample_cpu0_stats(&start_msg);
    start_msg.msg_type = BK7258_SYSMON_MSG_START_LCD;
    s_last_stats = start_msg;
    if (s_ipc != NULL) {
        ret = media_ipc_send(&s_ipc, &start_msg, sizeof(start_msg), MIPC_CHAN_SEND_FLAG_SYNC);
        if (ret != BK_OK) {
            BK_LOGE(TAG, "media_ipc_send(START_LCD) failed: %d\n", (int)ret);
        }
    }

    for (;;) {
        bk7258_sysmon_cpu0_stats_t stats;
        sample_cpu0_stats(&stats);
        s_last_stats = stats;
        if (s_ipc != NULL) {
            (void)media_ipc_send(&s_ipc, &stats, sizeof(stats), MIPC_CHAN_SEND_FLAG_SYNC);
        }
        rtos_delay_milliseconds(500);
    }
}

void sysmon_cpu0_start(void *ipc_handle)
{
    s_ipc = (meida_ipc_t)ipc_handle;
    cli_register_commands(s_sysmon_cmds, sizeof(s_sysmon_cmds) / sizeof(s_sysmon_cmds[0]));

    beken_thread_t tid = NULL;
    bk_err_t ret = rtos_create_thread(&tid, 6, "sysmon_c0",
                                      sysmon_pub_thread, 4096, NULL);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "failed to create sysmon_c0 thread: %d\n", (int)ret);
    }
}

#endif /* CONFIG_SYS_CPU0 */
