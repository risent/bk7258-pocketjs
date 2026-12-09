/*
 * pocket_bk7258_guest.c — QuickJS-NG guest wrapper for BK7258 (and macOS host sim).
 *
 * Creates a QuickJS-NG JSRuntime/JSContext backed by pocket_host_alloc (PSRAM on
 * BK7258, calloc/free on host), attaches PocketJS's pocket_guest_quickjs binding,
 * and exposes `globalThis.__bk7258Sysmon.read()` so the SolidJS UI reads live
 * hardware telemetry without polling any external bus.
 */
#include "pocket_bk7258.h"
#include "pocket_guest_quickjs.h"
#include "pocket_quickjs_abi.h"
#include "quickjs.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef union {
    size_t size;
    max_align_t alignment;
} qjs_alloc_hdr_t;

struct pocket_bk7258_guest {
    JSRuntime *runtime;
    JSContext *context;
    pocket_guest_quickjs *binding;
    atomic_bool interrupted;
    size_t heap_limit;
    size_t heap_used;
    bk7258_sysmon_read_fn read_telemetry;
    void *telemetry_user;
};

static void *bk_qjs_alloc(size_t size)
{
    if (size == 0 || size > SIZE_MAX - sizeof(qjs_alloc_hdr_t)) {
        return NULL;
    }
#ifdef BK7258_HOST_SIM
    qjs_alloc_hdr_t *hdr = (qjs_alloc_hdr_t *)malloc(sizeof(qjs_alloc_hdr_t) + size);
#else
    qjs_alloc_hdr_t *hdr = (qjs_alloc_hdr_t *)pocket_host_alloc(
        sizeof(qjs_alloc_hdr_t) + size, _Alignof(qjs_alloc_hdr_t));
#endif
    if (hdr == NULL) {
        return NULL;
    }
    hdr->size = size;
    return hdr + 1;
}

static size_t bk_qjs_usable_size(const void *ptr)
{
    return ptr == NULL ? 0u : (((const qjs_alloc_hdr_t *)ptr) - 1)->size;
}

static void bk_qjs_free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }
    qjs_alloc_hdr_t *hdr = ((qjs_alloc_hdr_t *)ptr) - 1;
#ifdef BK7258_HOST_SIM
    free(hdr);
#else
    pocket_host_free(hdr, sizeof(*hdr) + hdr->size, _Alignof(qjs_alloc_hdr_t));
#endif
}

static void *bk_qjs_realloc(void *ptr, size_t size)
{
    if (ptr == NULL) {
        return bk_qjs_alloc(size);
    }
    if (size == 0) {
        bk_qjs_free(ptr);
        return NULL;
    }
    size_t prev = bk_qjs_usable_size(ptr);
    void *next = bk_qjs_alloc(size);
    if (next == NULL) {
        return NULL;
    }
    memcpy(next, ptr, prev < size ? prev : size);
    bk_qjs_free(ptr);
    return next;
}

static void *qjs_calloc_cb(void *opaque, size_t count, size_t size)
{
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)opaque;
    if (count != 0 && size > SIZE_MAX / count) {
        return NULL;
    }
    size_t total = count * size;
    void *p = bk_qjs_alloc(total);
    if (p != NULL) {
        memset(p, 0, total);
        if (g != NULL) {
            g->heap_used += total;
        }
    }
    return p;
}

static void *qjs_malloc_cb(void *opaque, size_t size)
{
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)opaque;
    void *p = bk_qjs_alloc(size);
    if (p != NULL && g != NULL) {
        g->heap_used += size;
    }
    return p;
}

static void qjs_free_cb(void *opaque, void *ptr)
{
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)opaque;
    if (ptr != NULL && g != NULL) {
        size_t sz = bk_qjs_usable_size(ptr);
        g->heap_used = g->heap_used >= sz ? (g->heap_used - sz) : 0u;
    }
    bk_qjs_free(ptr);
}

static void *qjs_realloc_cb(void *opaque, void *ptr, size_t size)
{
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)opaque;
    size_t prev = bk_qjs_usable_size(ptr);
    void *next = bk_qjs_realloc(ptr, size);
    if (g != NULL && (next != NULL || size == 0)) {
        g->heap_used = g->heap_used >= prev ? (g->heap_used - prev) : 0u;
        if (next != NULL) {
            g->heap_used += size;
        }
    }
    return next;
}

static const JSMallocFunctions s_qjs_alloc = {
    .js_calloc = qjs_calloc_cb,
    .js_malloc = qjs_malloc_cb,
    .js_free = qjs_free_cb,
    .js_realloc = qjs_realloc_cb,
    .js_malloc_usable_size = bk_qjs_usable_size,
};

static int qjs_interrupt_cb(JSRuntime *rt, void *opaque)
{
    (void)rt;
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)opaque;
    return atomic_load_explicit(&g->interrupted, memory_order_relaxed) ? 1 : 0;
}

/* Native JS function: globalThis.__bk7258Sysmon.read() -> SysmonTelemetry */
static JSValue js_sysmon_read(JSContext *ctx, JSValueConst this_val,
                              int argc, JSValueConst *argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)JS_GetContextOpaque(ctx);

    bk7258_sysmon_snapshot_t s;
    memset(&s, 0, sizeof(s));
    if (g != NULL && g->read_telemetry != NULL) {
        g->read_telemetry(g->telemetry_user, &s);
    }
    if (g != NULL && s.qjs_heap_used == 0) {
        s.qjs_heap_used = (uint32_t)g->heap_used;
    }

    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) {
        return obj;
    }
    JS_SetPropertyStr(ctx, obj, "uptimeMs", JS_NewUint32(ctx, s.uptime_ms));
    JS_SetPropertyStr(ctx, obj, "cpu0SramTotal", JS_NewUint32(ctx, s.cpu0_sram_total));
    JS_SetPropertyStr(ctx, obj, "cpu0SramFree", JS_NewUint32(ctx, s.cpu0_sram_free));
    JS_SetPropertyStr(ctx, obj, "cpu0SramMinFree", JS_NewUint32(ctx, s.cpu0_sram_min_free));
    JS_SetPropertyStr(ctx, obj, "cpu1SramTotal", JS_NewUint32(ctx, s.cpu1_sram_total));
    JS_SetPropertyStr(ctx, obj, "cpu1SramFree", JS_NewUint32(ctx, s.cpu1_sram_free));
    JS_SetPropertyStr(ctx, obj, "cpu1SramMinFree", JS_NewUint32(ctx, s.cpu1_sram_min_free));
    JS_SetPropertyStr(ctx, obj, "psramTotal", JS_NewUint32(ctx, s.psram_total_bytes));
    JS_SetPropertyStr(ctx, obj, "psramFree", JS_NewUint32(ctx, s.psram_free_bytes));
    JS_SetPropertyStr(ctx, obj, "psramMinFree", JS_NewUint32(ctx, s.psram_min_free_bytes));
    JS_SetPropertyStr(ctx, obj, "cpu0PsramTotal", JS_NewUint32(ctx, s.cpu0_psram_total));
    JS_SetPropertyStr(ctx, obj, "cpu0PsramFree", JS_NewUint32(ctx, s.cpu0_psram_free));
    JS_SetPropertyStr(ctx, obj, "cpu0Tasks", JS_NewUint32(ctx, s.cpu0_tasks));
    JS_SetPropertyStr(ctx, obj, "cpu1Tasks", JS_NewUint32(ctx, s.cpu1_tasks));
    JS_SetPropertyStr(ctx, obj, "wifiConnected", JS_NewBool(ctx, s.wifi_connected != 0));
    JS_SetPropertyStr(ctx, obj, "wifiRssi", JS_NewInt32(ctx, (int32_t)s.wifi_rssi));
    JS_SetPropertyStr(ctx, obj, "wifiChannel", JS_NewUint32(ctx, s.wifi_channel));
    JS_SetPropertyStr(ctx, obj, "wifiSsid", JS_NewString(ctx, s.wifi_ssid));
    JS_SetPropertyStr(ctx, obj, "ipAddr", JS_NewString(ctx, s.ip_addr));
    JS_SetPropertyStr(ctx, obj, "fps", JS_NewUint32(ctx, s.fps));
    JS_SetPropertyStr(ctx, obj, "renderUs", JS_NewUint32(ctx, s.render_us));
    JS_SetPropertyStr(ctx, obj, "frameCount", JS_NewUint32(ctx, s.frame_count));
    JS_SetPropertyStr(ctx, obj, "qjsHeapUsed", JS_NewUint32(ctx, s.qjs_heap_used));
    JS_SetPropertyStr(ctx, obj, "ipcSeq", JS_NewUint32(ctx, s.ipc_seq));
    JS_SetPropertyStr(ctx, obj, "boardName", JS_NewString(ctx, s.board_name));
    JS_SetPropertyStr(ctx, obj, "mqttConnected", JS_NewBool(ctx, s.mqtt_connected != 0));
    JS_SetPropertyStr(ctx, obj, "mqttTls", JS_NewBool(ctx, s.mqtt_tls != 0));
    JS_SetPropertyStr(ctx, obj, "mqttInflight", JS_NewUint32(ctx, s.mqtt_inflight));
    JS_SetPropertyStr(ctx, obj, "mqttPubSent", JS_NewUint32(ctx, s.mqtt_pub_sent));
    JS_SetPropertyStr(ctx, obj, "mqttFail", JS_NewUint32(ctx, s.mqtt_fail));
    JS_SetPropertyStr(ctx, obj, "bleAdv", JS_NewBool(ctx, s.ble_adv != 0));
    JS_SetPropertyStr(ctx, obj, "bleLocked", JS_NewBool(ctx, s.ble_locked != 0));
    JS_SetPropertyStr(ctx, obj, "recActive", JS_NewBool(ctx, s.rec_active != 0));
    JS_SetPropertyStr(ctx, obj, "camUp", JS_NewBool(ctx, s.cam_up != 0));
    JS_SetPropertyStr(ctx, obj, "camState", JS_NewInt32(ctx, (int32_t)s.cam_state));
    JS_SetPropertyStr(ctx, obj, "camFps", JS_NewUint32(ctx, s.cam_fps));
    JS_SetPropertyStr(ctx, obj, "camFrames", JS_NewUint32(ctx, s.cam_frames));
    JS_SetPropertyStr(ctx, obj, "rtmpConnected", JS_NewBool(ctx, s.rtmp_connected != 0));
    JS_SetPropertyStr(ctx, obj, "rtmpSentFrames", JS_NewUint32(ctx, s.rtmp_sent_frames));
    JS_SetPropertyStr(ctx, obj, "rtmpSentBytes", JS_NewUint32(ctx, s.rtmp_sent_bytes));
    JS_SetPropertyStr(ctx, obj, "rtmpKbps", JS_NewUint32(ctx, s.rtmp_kbps));
    JS_SetPropertyStr(ctx, obj, "rtmpLostBytes", JS_NewUint32(ctx, s.rtmp_lost_bytes));
    JS_SetPropertyStr(ctx, obj, "rtmpRingUsed", JS_NewUint32(ctx, s.rtmp_ring_used));
    JS_SetPropertyStr(ctx, obj, "motionActive", JS_NewBool(ctx, s.motion_active != 0));
    JS_SetPropertyStr(ctx, obj, "motionEpisodes", JS_NewUint32(ctx, s.motion_episodes));
    JS_SetPropertyStr(ctx, obj, "motionFrames", JS_NewUint32(ctx, s.motion_frames));
    return obj;
}

static void install_sysmon_bridge(pocket_bk7258_guest_t *g)
{
    JS_SetContextOpaque(g->context, g);
    JSValue global = JS_GetGlobalObject(g->context);
    JSValue bridge = JS_NewObject(g->context);
    JS_SetPropertyStr(g->context, bridge, "read",
                      JS_NewCFunction(g->context, js_sysmon_read, "read", 0));
    JS_SetPropertyStr(g->context, global, "__bk7258Sysmon", bridge);
    JS_FreeValue(g->context, global);
}

pocket_bk7258_guest_t *pocket_bk7258_guest_create(const pocket_bk7258_guest_config_t *config)
{
    if (config == NULL || config->heap_limit == 0 || config->stack_limit == 0) {
        return NULL;
    }
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)bk_qjs_alloc(sizeof(*g));
    if (g == NULL) {
        return NULL;
    }
    memset(g, 0, sizeof(*g));
    atomic_init(&g->interrupted, false);
    g->heap_limit = config->heap_limit;
    g->read_telemetry = config->read_telemetry;
    g->telemetry_user = config->telemetry_user;

    g->runtime = JS_NewRuntime2(&s_qjs_alloc, g);
    if (g->runtime == NULL) {
        goto fail;
    }
    JS_SetMemoryLimit(g->runtime, config->heap_limit);
    JS_SetMaxStackSize(g->runtime, config->stack_limit);
    JS_SetInterruptHandler(g->runtime, qjs_interrupt_cb, g);

    g->context = JS_NewContext(g->runtime);
    if (g->context == NULL) {
        goto fail;
    }
    install_sysmon_bridge(g);

    g->binding = pocket_guest_quickjs_attach(g->context, POCKET_QJS_CANONICAL);
    if (g->binding == NULL) {
        goto fail;
    }
    return g;

fail:
    pocket_bk7258_guest_destroy(g);
    return NULL;
}

static void bound_gc_threshold(pocket_bk7258_guest_t *g)
{
    size_t ceiling = g->heap_limit - g->heap_limit / 8u;
    if (JS_GetGCThreshold(g->runtime) > ceiling) {
        JS_SetGCThreshold(g->runtime, ceiling);
    }
}

static int32_t guest_initialize(void *opaque, pocket_runtime *runtime,
                                const pocket_guest_environment *env)
{
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)opaque;
    return pocket_guest_quickjs_vtable()->initialize(g->binding, runtime, env);
}

static int32_t guest_evaluate(void *opaque, pocket_runtime *runtime,
                              const uint8_t *code, size_t size)
{
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)opaque;
    JS_UpdateStackTop(g->runtime);
    return pocket_guest_quickjs_vtable()->evaluate(g->binding, runtime, code, size);
}

static int32_t guest_evaluate_bytecode(void *opaque, pocket_runtime *runtime,
                                       const uint8_t *code, size_t size)
{
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)opaque;
    JS_UpdateStackTop(g->runtime);
    return pocket_guest_quickjs_vtable()->evaluate_bytecode(g->binding, runtime, code, size);
}

static int32_t guest_frame(void *opaque, const pocket_guest_frame *input)
{
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)opaque;
    JS_UpdateStackTop(g->runtime);
    bound_gc_threshold(g);
    return pocket_guest_quickjs_vtable()->frame(g->binding, input);
}

static int32_t guest_collect(void *opaque)
{
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)opaque;
    return pocket_guest_quickjs_vtable()->collect(g->binding);
}

static void guest_shutdown(void *opaque)
{
    pocket_bk7258_guest_t *g = (pocket_bk7258_guest_t *)opaque;
    pocket_guest_quickjs_vtable()->shutdown(g->binding);
}

static const pocket_guest_v1 s_guest_vtable = {
    .struct_size = sizeof(s_guest_vtable),
    .evaluate = guest_evaluate,
    .frame = guest_frame,
    .collect = guest_collect,
    .shutdown = guest_shutdown,
    .initialize = guest_initialize,
    .evaluate_bytecode = guest_evaluate_bytecode,
};

const pocket_guest_v1 *pocket_bk7258_guest_vtable(void)
{
    return &s_guest_vtable;
}

const char *pocket_bk7258_guest_error(const pocket_bk7258_guest_t *guest)
{
    return guest != NULL && guest->binding != NULL
               ? pocket_guest_quickjs_error(guest->binding)
               : "invalid guest";
}

size_t pocket_bk7258_guest_heap_used(const pocket_bk7258_guest_t *guest)
{
    return guest != NULL ? guest->heap_used : 0u;
}

void pocket_bk7258_guest_interrupt(pocket_bk7258_guest_t *guest)
{
    if (guest != NULL) {
        atomic_store_explicit(&guest->interrupted, true, memory_order_relaxed);
    }
}

void pocket_bk7258_guest_destroy(pocket_bk7258_guest_t *guest)
{
    if (guest == NULL) {
        return;
    }
    if (guest->binding != NULL) {
        pocket_guest_quickjs_destroy(guest->binding);
    }
    if (guest->context != NULL) {
        JS_FreeContext(guest->context);
    }
    if (guest->runtime != NULL) {
        JS_FreeRuntime(guest->runtime);
    }
    bk_qjs_free(guest);
}
