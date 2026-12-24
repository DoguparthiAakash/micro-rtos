/*
 * POSIX simulator port (Linux / macOS).
 *
 * Implementation: pthread handoff model. Every task runs on its own
 * pthread (128 KB stack, created once at task creation); the scheduler
 * runs on the caller's thread. Only one task ever holds the CPU:
 *  - port_dispatch(t) wakes t's thread and blocks until t parks;
 *  - port_park()  (task side) signals the scheduler and sleeps until
 *    it is dispatched again.
 *
 * The tick source is a dedicated timer thread that only increments the
 * pending-tick counter under the critical mutex; the scheduler processes
 * pending ticks at its safe points. Note: the simulator preempts only at
 * kernel call boundaries (delay/block/yield), matching the kernel's
 * deterministic behavior on real ports.
 *
 * SPDX-License-Identifier: MIT
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "port.h"

/* ---- scheduling handoff ---- */
static pthread_mutex_t g_sw_lk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_sched_cv = PTHREAD_COND_INITIALIZER;

typedef struct {
    mrtos_tcb_t  *t;
    pthread_t     th;
    pthread_cond_t cv;
    volatile bool dispatched;
    volatile bool parked;
    volatile bool alive;        /* thread exited; stack no longer valid  */
} slot_info_t;

static slot_info_t g_slots[MRTOS_MAX_TASKS + 1];
static __thread int g_self_slot = -1;

/* ---- critical sections: recursive mutex shared with the tick thread ---- */
static pthread_mutex_t g_crit_lk;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

static void once_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_crit_lk, &a);
    pthread_mutexattr_destroy(&a);
    for (int i = 0; i <= MRTOS_MAX_TASKS; i++)
        pthread_cond_init(&g_slots[i].cv, NULL);
}

/* ---- task thread ---- */
static void *task_thread(void *arg)
{
    int slot = (int)(intptr_t)arg;
    slot_info_t *si = &g_slots[slot];
    g_self_slot = slot;

    pthread_mutex_lock(&g_sw_lk);
    for (;;) {
        while (!si->dispatched)
            pthread_cond_wait(&si->cv, &g_sw_lk);
        si->dispatched = false;
        pthread_mutex_unlock(&g_sw_lk);

        mrtos_tcb_t *t = si->t;
        t->entry(t->param);
        mrtos_task_exit();                  /* parks; never returns here */
        return NULL;
    }
}

void port_init(void)
{
    pthread_once(&g_once, once_init);
    memset(g_slots, 0, sizeof(g_slots));
    for (int i = 0; i <= MRTOS_MAX_TASKS; i++)
        pthread_cond_init(&g_slots[i].cv, NULL);
}

void port_task_setup(mrtos_tcb_t *t, int slot, void (*entry)(void *), void *param)
{
    (void)entry;
    (void)param;
    pthread_once(&g_once, once_init);
    slot_info_t *si = &g_slots[slot];
    si->t = t;
    si->dispatched = false;
    si->parked = false;
    si->alive = true;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    if (pthread_create(&si->th, &attr, task_thread, (void *)(intptr_t)slot) != 0) {
        /* fatal on host */
        abort();
    }
    pthread_attr_destroy(&attr);
}

void port_dispatch(mrtos_tcb_t *t)
{
    /* find the slot this TCB lives in */
    int slot = -1;
    for (int i = 0; i <= MRTOS_MAX_TASKS; i++)
        if (g_slots[i].t == t) { slot = i; break; }
    if (slot < 0) return;
    slot_info_t *si = &g_slots[slot];

    pthread_mutex_lock(&g_sw_lk);
    si->dispatched = true;
    pthread_cond_signal(&si->cv);
    /* wait until the task parks */
    while (!si->parked)
        pthread_cond_wait(&g_sched_cv, &g_sw_lk);
    si->parked = false;
    pthread_mutex_unlock(&g_sw_lk);
}

void port_park(void)
{
    int slot = g_self_slot;
    if (slot < 0) return;                   /* not a task thread */
    slot_info_t *si = &g_slots[slot];

    pthread_mutex_lock(&g_sw_lk);
    si->parked = true;
    pthread_cond_signal(&g_sched_cv);
    if (si->t && si->t->state == MRTOS_TASK_TERMINATED) {
        /* exited task: release the CPU and retire this thread */
        si->alive = false;
        pthread_mutex_unlock(&g_sw_lk);
        pthread_detach(pthread_self());
        pthread_exit(NULL);
    }
    while (!si->dispatched)
        pthread_cond_wait(&si->cv, &g_sw_lk);
    si->dispatched = false;
    pthread_mutex_unlock(&g_sw_lk);
}

void port_start(void)
{
    port_tick_start(MRTOS_TICK_RATE_HZ);    /* timer thread */
    mrtos__scheduler_loop();                /* runs on the caller thread */
}

/* ---- tick thread: only increments the pending counter ----
 * During tickless windows (port_sleep_ticks) the counter is suppressed:
 * the power manager credits the slept ticks in one step on wake, so the
 * thread must not double-count that window. */
static volatile bool g_tick_run;
static volatile bool g_tick_suppressed;
static void *tick_thread(void *arg)
{
    uint32_t rate = (uint32_t)(intptr_t)arg;
    long us = 1000000L / (rate ? rate : 1);
    while (g_tick_run) {
        usleep(us);
        if (!g_tick_suppressed) mrtos__tick_pending_inc();
    }
    return NULL;
}

void port_tick_start(uint32_t rate_hz)
{
    g_tick_run = true;
    pthread_t th;
    pthread_create(&th, NULL, tick_thread, (void *)(intptr_t)rate_hz);
    pthread_detach(th);
}

void port_tick_stop(void)
{
    g_tick_run = false;
}

void port_idle(void)
{
    usleep(1000);
}

/* ---- tickless sleep: suppress the tick thread, sleep, report ----
 * Simulates a low-power timer: the periodic tick is stopped for the
 * sleep window, the wall-time is slept in one usleep, and the whole
 * ticks slept are returned so the kernel credits them in one step
 * (mrtos__tick_advance). Wake-up events (interrupts on real hardware)
 * would end the sleep early and return a smaller tick count. */
uint32_t port_sleep_ticks(uint32_t ticks)
{
    long us = 1000000L / (MRTOS_TICK_RATE_HZ ? MRTOS_TICK_RATE_HZ : 1);
    if (ticks == 0) return 0;
    g_tick_suppressed = true;
    usleep((useconds_t)(us * (long)ticks));
    g_tick_suppressed = false;
    return ticks;
}

/* ---- stack guard override: report the real host pthread stack ----
 * Tasks here run on 256 KB host stacks, not the TCB stack array, so the
 * kernel's pattern-scan default would report a pristine stack. Instead
 * scan the pthread stack from its low end: fresh mmap pages are zero, so
 * the first non-zero byte marks the deepest write ever made — exactly a
 * high-water mark (written bytes stay written after frames unwind).
 * Overflow detection is left to the host guard pages, which trap a
 * runaway stack the hard way. glibc-only: pthread_getattr_np. */
#if defined(__GLIBC__)
#include <limits.h>

bool port_stack_query(mrtos_tcb_t *t, mrtos_stack_info_t *out)
{
    if (!t || !out) return false;

    pthread_t th = 0;
    bool found = false;
    for (int i = 0; i <= MRTOS_MAX_TASKS; i++) {
        if (g_slots[i].t == t && g_slots[i].alive) {
            th = g_slots[i].th;
            found = true;
            break;
        }
    }
    if (!found) return false;

    pthread_attr_t attr;
    if (pthread_getattr_np(th, &attr) != 0) return false;
    void   *base = NULL;
    size_t  size = 0;
    size_t  guard = 4096;
    pthread_attr_getstack(&attr, &base, &size);
    pthread_attr_getguardsize(&attr, &guard);
    pthread_attr_destroy(&attr);
    if (!base || size == 0 || guard >= size / 2) return false;

    /* guard pages sit at the low end of the mapping — skip them, then
     * walk up through never-written (zero) bytes */
    const uint8_t *lo = (const uint8_t *)base + guard;
    const uint8_t *hi = (const uint8_t *)base + size;
    const uint8_t *p  = lo;
    while (p < hi && *p == 0) p++;

    out->size       = size;
    out->free       = (size_t)(p - lo);
    out->overflowed = false;
    return true;
}
#else
bool port_stack_query(mrtos_tcb_t *t, mrtos_stack_info_t *out)
{
    (void)t; (void)out;
    return false;               /* kernel falls back to the TCB scan    */
}
#endif

/* ---- critical sections ---- */
uint32_t mrtos_enter_critical(void)
{
    pthread_once(&g_once, once_init);
    pthread_mutex_lock(&g_crit_lk);
    return 0;
}

void mrtos_exit_critical(uint32_t state)
{
    (void)state;
    pthread_mutex_unlock(&g_crit_lk);
}
