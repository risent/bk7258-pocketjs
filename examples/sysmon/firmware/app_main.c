/*
 * app_main.c — Standalone BK7258 AVDK test firmware entry for the PocketJS
 * System Monitor (ST7701SN 480x854 RGB565).
 *
 * Non-release diagnostic project: NOT linked into release firmware.
 */
#include "bk_private/bk_init.h"
#include <components/log.h>
#include <components/shell_task.h>
#include <components/system.h>
#include <os/os.h>

#include "media_ipc.h"
#include "media_service.h"
#include "sysmon_ipc.h"

#define TAG "sysmon_main"

extern void user_app_main(void);
extern void rtos_set_user_app_entry(beken_thread_function_t entry);

static meida_ipc_t s_sysmon_ipc = NULL;

static int sysmon_ipc_cb(uint8_t *data, uint32_t size, void *param)
{
#if CONFIG_SYS_CPU1
    return sysmon_cpu1_on_ipc(data, size, param);
#else
    (void)data;
    (void)size;
    (void)param;
    return 0;
#endif
}

void user_app_main(void)
{
}

int main(void)
{
#if CONFIG_SYS_CPU0
    rtos_set_user_app_entry((beken_thread_function_t)user_app_main);
#endif
    bk_init();
    media_service_init();

#if (CONFIG_SYS_CPU0 || CONFIG_SYS_CPU1)
    media_ipc_chan_cfg_t cfg = {0};
    cfg.cb = sysmon_ipc_cb;
    cfg.name = "sysmon";
    cfg.param = NULL;
    if (media_ipc_channel_open(&s_sysmon_ipc, &cfg) != BK_OK) {
        BK_LOGE(TAG, "media_ipc_channel_open(sysmon) failed\n");
    }
#endif

#if CONFIG_SYS_CPU0
    sysmon_cpu0_start(s_sysmon_ipc);
#endif

    return 0;
}
