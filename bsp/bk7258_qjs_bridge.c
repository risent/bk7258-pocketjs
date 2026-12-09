/*
 * bk7258_qjs_bridge.c — Platform-independent QuickJS-NG + pocket-guest-quickjs
 * bridge compiled by bk7258-pocketjs's build.rs.
 *
 * Isolates QuickJS's 32-bit vs 64-bit JSValue ABI from Rust so the Rust crate
 * stays 100% portable between thumbv8m.main-none-eabihf (BK7258 CPU2) and
 * 64-bit macOS/Linux host simulators.
 */
#include "pocket_guest_quickjs.h"
#include "quickjs.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern void *pocket_host_alloc(size_t size, size_t align);
extern void pocket_host_free(void *ptr, size_t size, size_t align);

typedef struct {
    size_t size;
    size_t pad;
} bk_qjs_hdr_t;

static void *bk_qjs_alloc(size_t size)
{
    if (size == 0) size = 1;
    bk_qjs_hdr_t *h = (bk_qjs_hdr_t *)pocket_host_alloc(sizeof(*h) + size, _Alignof(bk_qjs_hdr_t));
    if (!h) return NULL;
    h->size = size;
    return h + 1;
}

static size_t bk_qjs_usable_size(const void *ptr)
{
    return ptr ? (((const bk_qjs_hdr_t *)ptr) - 1)->size : 0u;
}

static void bk_qjs_free(void *ptr)
{
    if (!ptr) return;
    bk_qjs_hdr_t *h = ((bk_qjs_hdr_t *)ptr) - 1;
    pocket_host_free(h, sizeof(*h) + h->size, _Alignof(bk_qjs_hdr_t));
}

static void *bk_qjs_realloc(void *ptr, size_t size)
{
    if (!ptr) return bk_qjs_alloc(size);
    if (size == 0) {
        bk_qjs_free(ptr);
        return NULL;
    }
    size_t prev = bk_qjs_usable_size(ptr);
    void *next = bk_qjs_alloc(size);
    if (!next) return NULL;
    memcpy(next, ptr, prev < size ? prev : size);
    bk_qjs_free(ptr);
    return next;
}

typedef struct bk_qjs_obj {
    JSContext *ctx;
    JSValue val;
} bk_qjs_obj_t;

void bk_qjs_obj_set_u32(bk_qjs_obj_t *o, const char *key, uint32_t v)
{
    if (o && key) JS_SetPropertyStr(o->ctx, o->val, key, JS_NewUint32(o->ctx, v));
}

void bk_qjs_obj_set_i32(bk_qjs_obj_t *o, const char *key, int32_t v)
{
    if (o && key) JS_SetPropertyStr(o->ctx, o->val, key, JS_NewInt32(o->ctx, v));
}

void bk_qjs_obj_set_f64(bk_qjs_obj_t *o, const char *key, double v)
{
    if (o && key) JS_SetPropertyStr(o->ctx, o->val, key, JS_NewFloat64(o->ctx, v));
}

void bk_qjs_obj_set_bool(bk_qjs_obj_t *o, const char *key, int v)
{
    if (o && key) JS_SetPropertyStr(o->ctx, o->val, key, JS_NewBool(o->ctx, v != 0));
}

void bk_qjs_obj_set_str(bk_qjs_obj_t *o, const char *key, const char *s)
{
    if (o && key) JS_SetPropertyStr(o->ctx, o->val, key, JS_NewString(o->ctx, s ? s : ""));
}

typedef void (*bk_qjs_read_cb_t)(void *user, bk_qjs_obj_t *out);

typedef struct bk_qjs_guest {
    size_t heap_limit;
    size_t stack_limit;
    size_t heap_used;
    atomic_int interrupted;
    JSRuntime *runtime;
    JSContext *context;
    pocket_guest_quickjs *inner;
    char ns_name[48];
    char fn_name[48];
    bk_qjs_read_cb_t read_cb;
    void *read_user;
    char last_error[192];
} bk_qjs_guest_t;

static void *qjs_calloc_cb(void *opaque, size_t count, size_t size)
{
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)opaque;
    if (count != 0 && size > SIZE_MAX / count) return NULL;
    size_t total = count * size;
    void *p = bk_qjs_alloc(total);
    if (p) {
        memset(p, 0, total);
        if (g) g->heap_used += total;
    }
    return p;
}

static void *qjs_malloc_cb(void *opaque, size_t size)
{
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)opaque;
    void *p = bk_qjs_alloc(size);
    if (p && g) g->heap_used += size;
    return p;
}

static void qjs_free_cb(void *opaque, void *ptr)
{
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)opaque;
    if (ptr && g) {
        size_t sz = bk_qjs_usable_size(ptr);
        g->heap_used = g->heap_used >= sz ? (g->heap_used - sz) : 0u;
    }
    bk_qjs_free(ptr);
}

static void *qjs_realloc_cb(void *opaque, void *ptr, size_t size)
{
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)opaque;
    size_t prev = bk_qjs_usable_size(ptr);
    void *next = bk_qjs_realloc(ptr, size);
    if (g && (next || size == 0)) {
        g->heap_used = g->heap_used >= prev ? (g->heap_used - prev) : 0u;
        if (next) g->heap_used += size;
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
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)opaque;
    return atomic_load_explicit(&g->interrupted, memory_order_relaxed) ? 1 : 0;
}

static JSValue js_bridge_call(JSContext *ctx, JSValueConst this_val,
                              int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)JS_GetContextOpaque(ctx);
    bk_qjs_obj_t obj = { .ctx = ctx, .val = JS_NewObject(ctx) };
    if (JS_IsException(obj.val)) return obj.val;
    if (g && g->read_cb) {
        g->read_cb(g->read_user, &obj);
    }
    return obj.val;
}

static void install_bridge(bk_qjs_guest_t *g)
{
    if (!g || g->ns_name[0] == '\0' || g->fn_name[0] == '\0') return;
    JS_SetContextOpaque(g->context, g);
    JSValue global = JS_GetGlobalObject(g->context);
    JSValue ns = JS_NewObject(g->context);
    JS_SetPropertyStr(g->context, ns, g->fn_name,
                      JS_NewCFunction(g->context, js_bridge_call, g->fn_name, 0));
    JS_SetPropertyStr(g->context, global, g->ns_name, ns);
    JS_FreeValue(g->context, global);
}

static void record_err(bk_qjs_guest_t *g, const char *msg)
{
    if (!g) return;
    if (!msg) {
        g->last_error[0] = '\0';
        return;
    }
    strncpy(g->last_error, msg, sizeof(g->last_error) - 1);
    g->last_error[sizeof(g->last_error) - 1] = '\0';
}

static int32_t gw_initialize(void *ctx, pocket_runtime *rt, const pocket_guest_environment *env)
{
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)ctx;
    if (!g) return POCKET_STATUS_INVALID;
    record_err(g, NULL);
    atomic_store_explicit(&g->interrupted, 0, memory_order_relaxed);
    g->runtime = JS_NewRuntime2(&s_qjs_alloc, g);
    if (!g->runtime) {
        record_err(g, "JS_NewRuntime2 failed");
        return POCKET_STATUS_FAILED;
    }
    JS_SetMemoryLimit(g->runtime, g->heap_limit);
    JS_SetGCThreshold(g->runtime, g->heap_limit / 4);
    JS_SetMaxStackSize(g->runtime, g->stack_limit);
    JS_SetInterruptHandler(g->runtime, qjs_interrupt_cb, g);
    g->context = JS_NewContext(g->runtime);
    if (!g->context) {
        JS_FreeRuntime(g->runtime);
        g->runtime = NULL;
        record_err(g, "JS_NewContext failed");
        return POCKET_STATUS_FAILED;
    }
    install_bridge(g);
    g->inner = pocket_guest_quickjs_attach(g->context, POCKET_QJS_CANONICAL);
    if (!g->inner) {
        JS_FreeContext(g->context);
        JS_FreeRuntime(g->runtime);
        g->context = NULL;
        g->runtime = NULL;
        record_err(g, "pocket_guest_quickjs_attach failed");
        return POCKET_STATUS_FAILED;
    }
    int32_t st = pocket_guest_quickjs_vtable()->initialize(g->inner, rt, env);
    if (st != POCKET_STATUS_OK) {
        record_err(g, pocket_guest_quickjs_error(g->inner));
    }
    return st;
}

static int32_t gw_evaluate(void *ctx, pocket_runtime *rt, const uint8_t *code, size_t len)
{
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)ctx;
    if (!g || !g->inner) return POCKET_STATUS_INVALID;
    JS_UpdateStackTop(g->runtime);
    int32_t st = pocket_guest_quickjs_vtable()->evaluate(g->inner, rt, code, len);
    if (st != POCKET_STATUS_OK) record_err(g, pocket_guest_quickjs_error(g->inner));
    return st;
}

static int32_t gw_evaluate_bc(void *ctx, pocket_runtime *rt, const uint8_t *code, size_t len)
{
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)ctx;
    if (!g || !g->inner) return POCKET_STATUS_INVALID;
    return pocket_guest_quickjs_vtable()->evaluate_bytecode(g->inner, rt, code, len);
}

static int32_t gw_frame(void *ctx, const pocket_guest_frame *frame)
{
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)ctx;
    if (!g || !g->inner) return POCKET_STATUS_INVALID;
    int32_t st = pocket_guest_quickjs_vtable()->frame(g->inner, frame);
    if (st != POCKET_STATUS_OK) record_err(g, pocket_guest_quickjs_error(g->inner));
    return st;
}

static int32_t gw_collect(void *ctx)
{
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)ctx;
    if (!g || !g->inner) return POCKET_STATUS_INVALID;
    return pocket_guest_quickjs_vtable()->collect(g->inner);
}

static void gw_shutdown(void *ctx)
{
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)ctx;
    if (!g) return;
    if (g->inner) {
        pocket_guest_quickjs_vtable()->shutdown(g->inner);
        pocket_guest_quickjs_destroy(g->inner);
        g->inner = NULL;
    }
    if (g->context) {
        JS_FreeContext(g->context);
        g->context = NULL;
    }
    if (g->runtime) {
        JS_FreeRuntime(g->runtime);
        g->runtime = NULL;
    }
}

static const pocket_guest_v1 s_gw_vtable = {
    .struct_size = sizeof(s_gw_vtable),
    .evaluate = gw_evaluate,
    .frame = gw_frame,
    .collect = gw_collect,
    .shutdown = gw_shutdown,
    .initialize = gw_initialize,
    .evaluate_bytecode = gw_evaluate_bc,
};

bk_qjs_guest_t *bk_qjs_guest_create(size_t heap_limit, size_t stack_limit,
                                    const char *ns_name, const char *fn_name,
                                    bk_qjs_read_cb_t cb, void *user)
{
    if (heap_limit == 0 || stack_limit == 0) return NULL;
    bk_qjs_guest_t *g = (bk_qjs_guest_t *)bk_qjs_alloc(sizeof(*g));
    if (!g) return NULL;
    memset(g, 0, sizeof(*g));
    g->heap_limit = heap_limit;
    g->stack_limit = stack_limit;
    g->read_cb = cb;
    g->read_user = user;
    if (ns_name) strncpy(g->ns_name, ns_name, sizeof(g->ns_name) - 1);
    if (fn_name) strncpy(g->fn_name, fn_name, sizeof(g->fn_name) - 1);
    return g;
}

const pocket_guest_v1 *bk_qjs_guest_vtable(void) { return &s_gw_vtable; }
const char *bk_qjs_guest_error(const bk_qjs_guest_t *g) { return g ? g->last_error : ""; }
size_t bk_qjs_guest_heap_used(const bk_qjs_guest_t *g) { return g ? g->heap_used : 0u; }
void bk_qjs_guest_interrupt(bk_qjs_guest_t *g)
{
    if (g) atomic_store_explicit(&g->interrupted, 1, memory_order_relaxed);
}
void bk_qjs_guest_destroy(bk_qjs_guest_t *g)
{
    if (!g) return;
    gw_shutdown(g);
    bk_qjs_free(g);
}
