/*
 * pocket_bk7258.h — BK7258 platform adapters for PocketJS (package, display,
 * QuickJS-NG guest with live __bk7258Sysmon bridge, and dual-core entrypoints).
 */
#ifndef POCKET_BK7258_H
#define POCKET_BK7258_H

#include "pocket_runtime.h"
#include "sysmon_ipc.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Embedded .pkb package source ---- */
typedef struct {
    const uint8_t *data;
    size_t size;
} pocket_bk7258_package_t;

const pocket_package_source_v1 *pocket_bk7258_package_vtable(void);

/* ---- BK7258 RGB565 double-buffered display adapter (CPU1 only) ---- */
typedef struct pocket_bk7258_display pocket_bk7258_display_t;

pocket_bk7258_display_t *pocket_bk7258_display_create(uint32_t width, uint32_t height);
size_t pocket_bk7258_display_budget_bytes(const pocket_bk7258_display_t *display);
const pocket_display_output_v1 *pocket_bk7258_display_vtable(void);
void pocket_bk7258_display_destroy(pocket_bk7258_display_t *display);
void pocket_bk7258_display_refresh_cam_front(pocket_bk7258_display_t *display);

/* ---- QuickJS-NG guest + __bk7258Sysmon native telemetry bridge ---- */
typedef struct pocket_bk7258_guest pocket_bk7258_guest_t;

typedef struct {
    size_t heap_limit;
    size_t stack_limit;
    bk7258_sysmon_read_fn read_telemetry;
    void *telemetry_user;
} pocket_bk7258_guest_config_t;

pocket_bk7258_guest_t *pocket_bk7258_guest_create(const pocket_bk7258_guest_config_t *config);
const pocket_guest_v1 *pocket_bk7258_guest_vtable(void);
const char *pocket_bk7258_guest_error(const pocket_bk7258_guest_t *guest);
size_t pocket_bk7258_guest_heap_used(const pocket_bk7258_guest_t *guest);
void pocket_bk7258_guest_interrupt(pocket_bk7258_guest_t *guest);
void pocket_bk7258_guest_destroy(pocket_bk7258_guest_t *guest);

/* ---- Dual-core application hooks ---- */
void sysmon_cpu0_start(void *ipc_handle);
int sysmon_cpu1_on_ipc(uint8_t *data, uint32_t size, void *param);

#ifdef __cplusplus
}
#endif

#endif /* POCKET_BK7258_H */
