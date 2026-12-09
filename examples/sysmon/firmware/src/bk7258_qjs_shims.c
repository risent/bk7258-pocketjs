/*
 * bk7258_qjs_shims.c — Minimal runtime shims for QuickJS-NG on BK7258 CPU1.
 *
 * Provides clock_gettime() backed by bk_calendar_get_time_us() and single-thread
 * no-op pthread_once/mutex/cond/thread stubs (QuickJS runs exclusively on the
 * dedicated `pocketjs` FreeRTOS task).
 */
#include <common/bk_include.h>
#if (CONFIG_SYS_CPU1 || CONFIG_SYS_CPU2)

#include <os/os.h>
#include <pthread.h>
#include <time.h>

int clock_gettime(clockid_t clk_id, struct timespec *tp)
{
    (void)clk_id;
    if (tp == NULL) {
        return -1;
    }
    uint64_t ms = (uint64_t)rtos_get_time();
    tp->tv_sec = (time_t)(ms / 1000ULL);
    tp->tv_nsec = (long)((ms % 1000ULL) * 1000000ULL);
    return 0;
}

int pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *attr) { (void)m; (void)attr; return 0; }
int pthread_mutex_destroy(pthread_mutex_t *m) { (void)m; return 0; }
int pthread_mutex_lock(pthread_mutex_t *m) { (void)m; return 0; }
int pthread_mutex_unlock(pthread_mutex_t *m) { (void)m; return 0; }
int pthread_condattr_init(pthread_condattr_t *a) { (void)a; return 0; }
int pthread_condattr_destroy(pthread_condattr_t *a) { (void)a; return 0; }
int pthread_condattr_setclock(pthread_condattr_t *a, clockid_t c) { (void)a; (void)c; return 0; }
int pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a) { (void)c; (void)a; return 0; }
int pthread_cond_destroy(pthread_cond_t *c) { (void)c; return 0; }
int pthread_cond_signal(pthread_cond_t *c) { (void)c; return 0; }
int pthread_cond_broadcast(pthread_cond_t *c) { (void)c; return 0; }
int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) { (void)c; (void)m; return 0; }
int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *t) { (void)c; (void)m; (void)t; return 0; }
int pthread_attr_init(pthread_attr_t *a) { (void)a; return 0; }
int pthread_attr_destroy(pthread_attr_t *a) { (void)a; return 0; }
int pthread_attr_setdetachstate(pthread_attr_t *a, int s) { (void)a; (void)s; return 0; }
int pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg) { (void)t; (void)a; (void)fn; (void)arg; return -1; }
int pthread_join(pthread_t t, void **r) { (void)t; (void)r; return -1; }
int pthread_once(pthread_once_t *once, void (*init_routine)(void))
{
    if (once != NULL && init_routine != NULL && !once->init_executed) {
        once->init_executed = 1;
        init_routine();
    }
    return 0;
}

/* 64-bit atomic helpers for QuickJS-NG on Cortex-M33 (which lacks LDREXD/STREXD
 * libatomic in arm-none-eabi newlib). Safe on single-core CPU1 with IRQs masked. */
uint64_t __atomic_load_8(const volatile void *ptr, int model)
{
    (void)model;
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    uint64_t v = *(const volatile uint64_t *)ptr;
    GLOBAL_INT_RESTORE();
    return v;
}

void __atomic_store_8(volatile void *ptr, uint64_t val, int model)
{
    (void)model;
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    *(volatile uint64_t *)ptr = val;
    GLOBAL_INT_RESTORE();
}

uint64_t __atomic_exchange_8(volatile void *ptr, uint64_t val, int model)
{
    (void)model;
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    uint64_t old = *(volatile uint64_t *)ptr;
    *(volatile uint64_t *)ptr = val;
    GLOBAL_INT_RESTORE();
    return old;
}

bool __atomic_compare_exchange_8(volatile void *ptr, void *expected, uint64_t desired,
                                 bool weak, int success_mo, int failure_mo)
{
    (void)weak;
    (void)success_mo;
    (void)failure_mo;
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    uint64_t cur = *(volatile uint64_t *)ptr;
    uint64_t exp = *(uint64_t *)expected;
    bool ok = (cur == exp);
    if (ok) {
        *(volatile uint64_t *)ptr = desired;
    } else {
        *(uint64_t *)expected = cur;
    }
    GLOBAL_INT_RESTORE();
    return ok;
}

#define DEFINE_ATOMIC_FETCH_8(name, op)                                      \
    uint64_t __atomic_fetch_##name##_8(volatile void *ptr, uint64_t val, int model) \
    {                                                                        \
        (void)model;                                                         \
        GLOBAL_INT_DECLARATION();                                            \
        GLOBAL_INT_DISABLE();                                                \
        uint64_t old = *(volatile uint64_t *)ptr;                            \
        *(volatile uint64_t *)ptr = old op val;                              \
        GLOBAL_INT_RESTORE();                                                \
        return old;                                                          \
    }

DEFINE_ATOMIC_FETCH_8(add, +)
DEFINE_ATOMIC_FETCH_8(sub, -)
DEFINE_ATOMIC_FETCH_8(and, &)
DEFINE_ATOMIC_FETCH_8(or, |)
DEFINE_ATOMIC_FETCH_8(xor, ^)

#endif /* CONFIG_SYS_CPU1 || CONFIG_SYS_CPU2 */
