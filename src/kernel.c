/*
 * Micro-RTOS kernel core: static task pool, preemptive fixed-priority
 * scheduler with round-robin time slicing, delay list, direct-to-task
 * notifications, runtime hooks and diagnostics.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include <stdio.h>
#include "micro_rtos.h"
#include "port/port.h"
#include "trace.h"

/* ------------------------------------------------------------------ */
/* Internal state (all static — no heap)                               */
/* ------------------------------------------------------------------ */
static mrtos_tcb_t  *g_pool[MRTOS_MAX_TASKS];
static mrtos_tcb_t  *g_ready[MRTOS_MAX_PRIORITIES];   /* FIFO per prio */
static mrtos_tcb_t  *g_ready_tail[MRTOS_MAX_PRIORITIES];
static uint8_t       g_ready_mask;
static mrtos_tcb_t  *g_delayed;                       /* sorted by wake_tick */
static mrtos_tcb_t  *g_notif_wait;                    /* notify-waiters list */
static mrtos_tcb_t  *g_current;
static mrtos_tcb_t   g_idle_task;
static volatile uint32_t g_ticks;
static volatile uint32_t g_pending_ticks;
static volatile uint32_t g_switches;
static volatile uint32_t g_idle_ticks;
static bool g_started;
#if MRTOS_TIMING_JITTER_STATS
static volatile uint32_t g_jitter_max;      /* worst wake-up lateness (ticks) */
static volatile uint32_t g_jitter_events;
#endif

void mrtos__scheduler_loop(void);
void mrtos__fault_task_exit(void);
uint32_t mrtos__next_deadline(void);        /* tickless idle: kernel side  */
void     mrtos__tick_advance(uint32_t n);   /* tickless idle: credit ticks */
void     mrtos__power_idle(void);           /* weak; strong in power.c     */

/* ------------------------------------------------------------------ */
/* Ready / wait / delay list helpers                                   */
/* ------------------------------------------------------------------ */
static void ready_push(mrtos_tcb_t *t)
{
    uint32_t p = t->priority;
    t->next = NULL;
    t->state = MRTOS_TASK_READY;
    if (g_ready[p]) {
        g_ready_tail[p]->next = t;
        g_ready_tail[p] = t;
    } else {
        g_ready[p] = g_ready_tail[p] = t;
        g_ready_mask |= (uint8_t)(1u << p);
    }
}

static mrtos_tcb_t *ready_pop(void)
{
    if (!g_ready_mask) return NULL;
    uint32_t p = (uint32_t)__builtin_ctz(g_ready_mask);
    mrtos_tcb_t *t = g_ready[p];
    g_ready[p] = t->next;
    if (!g_ready[p]) {
        g_ready_tail[p] = NULL;
        g_ready_mask &= (uint8_t)~(1u << p);
    }
    t->next = NULL;
    return t;
}

static void ready_remove(mrtos_tcb_t *t)
{
    uint32_t p = t->priority;
    mrtos_tcb_t **pp = &g_ready[p];
    while (*pp) {
        if (*pp == t) { *pp = t->next; break; }
        pp = &(*pp)->next;
    }
    if (g_ready[p] == NULL) {
        g_ready_tail[p] = NULL;
        g_ready_mask &= (uint8_t)~(1u << p);
    }
    t->next = NULL;
}

/* Priority-sorted insert (head = highest priority). */
static void wait_push(mrtos_tcb_t **head, mrtos_tcb_t *t)
{
    t->wait_list = head;
    if (*head == NULL || (*head)->priority >= t->priority) {
        t->next = *head;
        *head = t;
        return;
    }
    mrtos_tcb_t *c = *head;
    while (c->next && c->next->priority < t->priority) c = c->next;
    t->next = c->next;
    c->next = t;
}

static bool wait_remove(mrtos_tcb_t **head, mrtos_tcb_t *t)
{
    mrtos_tcb_t **pp = head;
    while (*pp) {
        if (*pp == t) { *pp = t->next; t->next = NULL; return true; }
        pp = &(*pp)->next;
    }
    return false;
}

static void delay_insert(mrtos_tcb_t *t, uint32_t ticks)
{
    t->wake_tick = g_ticks + ticks;
    t->timed_out = false;
    if (g_delayed == NULL || (int32_t)(t->wake_tick - g_delayed->wake_tick) < 0) {
        t->delay_next = g_delayed;
        g_delayed = t;
        return;
    }
    mrtos_tcb_t *c = g_delayed;
    while (c->delay_next && (int32_t)(t->wake_tick - c->delay_next->wake_tick) >= 0)
        c = c->delay_next;
    t->delay_next = c->delay_next;
    c->delay_next = t;
}

static void delay_remove(mrtos_tcb_t *t)
{
    mrtos_tcb_t **pp = &g_delayed;
    while (*pp) {
        if (*pp == t) { *pp = t->delay_next; t->delay_next = NULL; return; }
        pp = &(*pp)->delay_next;
    }
}

/* Detach from wait list + delay list, make ready. Caller holds critical. */
static void unblock(mrtos_tcb_t *t)
{
    if (t->wait_list) wait_remove(t->wait_list, t);
    t->wait_list = NULL;
    if (t->state == MRTOS_TASK_BLOCKED) delay_remove(t);
    t->delay_next = NULL;
    ready_push(t);
}

/* ------------------------------------------------------------------ */
/* Blocking primitive used by all sync primitives                      */
/* ------------------------------------------------------------------ */
mrtos_err_t mrtos__block_current(mrtos_tcb_t **wait_list, uint32_t timeout)
{
    uint32_t cs = mrtos_enter_critical();
    mrtos_tcb_t *t = g_current;
    if (wait_list) wait_push(wait_list, t);
    t->state = MRTOS_TASK_BLOCKED;
    t->timed_out = false;
    if (timeout != MRTOS_WAIT_FOREVER) delay_insert(t, timeout);
    MRTOS__TRACE(MRTOS_TRACE_BLOCK, t);
    g_current = NULL;
    mrtos_exit_critical(cs);
    port_park();
    return t->timed_out ? MRTOS_ERR_TIMEOUT : MRTOS_OK;
}

/* Ready a BLOCKED task that is already detached from its wait list.
 * Caller must hold the critical section. */
void mrtos__unblock_ready(mrtos_tcb_t *t)
{
    if (t->state == MRTOS_TASK_BLOCKED) {
        delay_remove(t);
        t->delay_next = NULL;
        ready_push(t);
    }
}

void mrtos__wake(mrtos_tcb_t *t)
{
    uint32_t cs = mrtos_enter_critical();
    if (t->state == MRTOS_TASK_BLOCKED) {
        unblock(t);
        MRTOS__TRACE(MRTOS_TRACE_WAKE, t);
    }
    mrtos_exit_critical(cs);
}

/* ------------------------------------------------------------------ */
/* Tick processing (runs in scheduler context inside critical section) */
/* ------------------------------------------------------------------ */
void mrtos__tick_pending_inc(void) { g_pending_ticks++; }
void mrtos__timer_init(void);
void mrtos__timer_process(void);

/* Measured wake-up lateness for timed wake-ups: how many ticks after
 * the scheduled point the task actually became ready. On a properly
 * configured hardware port this stays at 0-1 ticks. */
static void record_jitter(mrtos_tcb_t *t)
{
#if MRTOS_TIMING_JITTER_STATS
    uint32_t j = g_ticks - t->wake_tick;
    if (j > g_jitter_max) g_jitter_max = j;
    g_jitter_events++;
#else
    (void)t;
#endif
}

MRTOS_HOT
static void process_ticks(void)
{
    uint32_t n = g_pending_ticks;
    g_pending_ticks = 0;
    g_ticks += n;

    /* wake expired waits/delays */
    while (g_delayed && (int32_t)(g_ticks - g_delayed->wake_tick) >= 0) {
        mrtos_tcb_t *t = g_delayed;
        delay_remove(t);
        if (t->state == MRTOS_TASK_BLOCKED) {
            if (t->wait_list) wait_remove(t->wait_list, t);
            t->wait_list = NULL;
            t->timed_out = true;
            record_jitter(t);
            ready_push(t);
            MRTOS__TRACE(MRTOS_TRACE_TIMEOUT, t);
        }
    }
    mrtos__timer_process();
    mrtos_hook_tick();
}

/* ------------------------------------------------------------------ */
/* Scheduler (runs in port scheduler context)                          */
/* ------------------------------------------------------------------ */
MRTOS_HOT
void mrtos__scheduler_loop(void)
{
    for (;;) {
        uint32_t cs = mrtos_enter_critical();
        if (g_pending_ticks) process_ticks();
        mrtos_exit_critical(cs);

        cs = mrtos_enter_critical();
        mrtos_tcb_t *t = ready_pop();
        mrtos_exit_critical(cs);

        if (t == NULL) {
            port_idle();    /* cannot happen: idle is lowest prio */
            continue;
        }
        t->state = MRTOS_TASK_RUNNING;
        g_current = t;
        t->switches++;
        g_switches++;
        MRTOS__TRACE(MRTOS_TRACE_DISPATCH, t);
        mrtos_hook_dispatch(t);
        port_dispatch(t);
        /* Per-task CPU accounting: the ticks that fired while this task
         * held the CPU are still pending (the loop processes them at its
         * top), so charge them to the task as it parks. */
        cs = mrtos_enter_critical();
        t->runtime_ticks += g_pending_ticks;
        if (t->state == MRTOS_TASK_RUNNING) {
            ready_push(t);                  /* round-robin requeue        */
        }
        mrtos_exit_critical(cs);
        g_current = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Idle task                                                           */
/* ------------------------------------------------------------------ */
static void idle_task(void *arg)
{
    (void)arg;
    for (;;) {
        g_idle_ticks++;
        mrtos_hook_idle();
        mrtos__power_idle();            /* tickless windows (power.c)   */
        port_idle();
        mrtos_task_yield();
    }
}

/* ------------------------------------------------------------------ */
/* Core API                                                            */
/* ------------------------------------------------------------------ */
void mrtos_init(void)
{
    memset(g_pool, 0, sizeof(g_pool));
    memset(g_ready, 0, sizeof(g_ready));
    memset(g_ready_tail, 0, sizeof(g_ready_tail));
    memset(&g_idle_task, 0, sizeof(g_idle_task));
    g_ready_mask = 0;
    g_delayed = NULL;
    g_notif_wait = NULL;
    g_current = NULL;
    g_ticks = 0;
    g_pending_ticks = 0;
    g_switches = 0;
    g_idle_ticks = 0;
#if MRTOS_TIMING_JITTER_STATS
    g_jitter_max = 0;
    g_jitter_events = 0;
#endif
    g_started = false;
    mrtos__timer_init();
    port_init();
}

mrtos_err_t mrtos_task_create(mrtos_tcb_t *task, const char *name,
                              void (*entry)(void *), void *param,
                              mrtos_prio_t priority)
{
    if (task == NULL || entry == NULL || name == NULL) return MRTOS_ERR_INVALID_PARAM;
    if (priority >= MRTOS_MAX_PRIORITIES)  return MRTOS_ERR_INVALID_PARAM;

    int slot = -1;
    uint32_t cs = mrtos_enter_critical();
    for (int i = 0; i < MRTOS_MAX_TASKS; i++) {
        if (g_pool[i] == NULL) { slot = i; g_pool[i] = task; break; }
    }
    mrtos_exit_critical(cs);
    if (slot < 0) return MRTOS_ERR_NO_MEMORY;

    memset(task, 0, sizeof(*task));
    strncpy(task->name, name, MRTOS_NAME_LEN - 1);
    task->entry = entry;
    task->param = param;
    task->priority = priority;
    task->base_priority = priority;
    task->state = MRTOS_TASK_READY;

    /* stack guard: fill with pattern + bottom canary BEFORE the port
     * writes its initial context, so reference ports (Cortex-M etc.
     * place the startup frame at the top of the stack) keep their frame
     * and every untouched word below stays patterned for the watermark. */
    for (size_t i = 0; i < MRTOS_STACK_WORDS; i++)
        task->stack[i] = MRTOS_STACK_FILL_WORD;
    task->stack[0] = MRTOS_STACK_CANARY_WORD;

    port_task_setup(task, slot, entry, param);

    cs = mrtos_enter_critical();
    ready_push(task);
    MRTOS__TRACE(MRTOS_TRACE_CREATE, task);
    mrtos_exit_critical(cs);
    return MRTOS_OK;
}

void mrtos_start(void)
{
    memset(&g_idle_task, 0, sizeof(g_idle_task));
    strncpy(g_idle_task.name, "idle", MRTOS_NAME_LEN - 1);
    g_idle_task.entry = idle_task;
    g_idle_task.priority = MRTOS_PRIO_IDLE;
    g_idle_task.state = MRTOS_TASK_READY;
    g_idle_task.ctx = NULL;
    for (size_t i = 0; i < MRTOS_STACK_WORDS; i++)       /* stack guard    */
        g_idle_task.stack[i] = MRTOS_STACK_FILL_WORD;
    g_idle_task.stack[0] = MRTOS_STACK_CANARY_WORD;
    port_task_setup(&g_idle_task, MRTOS_SLOT_IDLE, idle_task, NULL);

    uint32_t cs = mrtos_enter_critical();
    ready_push(&g_idle_task);
    mrtos_exit_critical(cs);

    g_started = true;
    port_start();                           /* never returns */
}

void mrtos_task_exit(void)
{
    uint32_t cs = mrtos_enter_critical();
    mrtos_tcb_t *t = g_current;
    if (t) {
        t->state = MRTOS_TASK_TERMINATED;
        MRTOS__TRACE(MRTOS_TRACE_EXIT, t);
        for (int i = 0; i < MRTOS_MAX_TASKS; i++)
            if (g_pool[i] == t) { g_pool[i] = NULL; break; }
        /* detach from any wait/delay list it may still be on */
        if (t->wait_list) wait_remove(t->wait_list, t);
        t->wait_list = NULL;
        delay_remove(t);
        mrtos__fault_task_exit();           /* release its try/catch frames */
    }
    g_current = NULL;
    mrtos_exit_critical(cs);
    port_park();
    for (;;) {}                             /* unreachable */
}

void mrtos_task_delay(uint32_t ticks)
{
    if (!g_started || ticks == 0) { mrtos_task_yield(); return; }
    uint32_t cs = mrtos_enter_critical();
    mrtos_tcb_t *t = g_current;
    t->state = MRTOS_TASK_BLOCKED;
    t->timed_out = false;
    delay_insert(t, ticks);
    g_current = NULL;
    mrtos_exit_critical(cs);
    port_park();
}

void mrtos_task_delay_ms(uint32_t ms)
{
    mrtos_task_delay((uint32_t)(((uint64_t)ms * MRTOS_TICK_RATE_HZ + 999) / 1000));
}

void mrtos_task_yield(void)
{
    uint32_t cs = mrtos_enter_critical();
    mrtos_tcb_t *t = g_current;
    if (t) {
        g_current = NULL;
        ready_push(t);
        mrtos_exit_critical(cs);
        port_park();
        return;
    }
    mrtos_exit_critical(cs);
}

void mrtos_task_suspend(mrtos_tcb_t *task)
{
    uint32_t cs = mrtos_enter_critical();
    mrtos_tcb_t *t = (task == NULL) ? g_current : task;
    if (t == NULL || t->state == MRTOS_TASK_TERMINATED) { mrtos_exit_critical(cs); return; }

    if (t->state == MRTOS_TASK_BLOCKED) {
        if (t->wait_list) wait_remove(t->wait_list, t);
        t->wait_list = NULL;
        delay_remove(t);
    } else if (t->state == MRTOS_TASK_READY) {
        ready_remove(t);
    }
    t->state = MRTOS_TASK_SUSPENDED;
    t->next = NULL;
    if (t == g_current) {
        g_current = NULL;
        mrtos_exit_critical(cs);
        port_park();
        return;
    }
    mrtos_exit_critical(cs);
}

void mrtos_task_resume(mrtos_tcb_t *task)
{
    uint32_t cs = mrtos_enter_critical();
    if (task && task->state == MRTOS_TASK_SUSPENDED) ready_push(task);
    mrtos_exit_critical(cs);
}

mrtos_tcb_t *mrtos_task_current(void) { return g_current; }

mrtos_prio_t mrtos_task_priority(mrtos_tcb_t *task)
{
    return task ? task->priority : (mrtos_prio_t)0;
}

/* Re-queue a READY task at a new priority (mutex priority inheritance). */
void mrtos__set_priority(mrtos_tcb_t *t, mrtos_prio_t p)
{
    uint32_t cs = mrtos_enter_critical();
    if (t->state == MRTOS_TASK_READY) {
        ready_remove(t);
        t->priority = p;
        ready_push(t);
    } else {
        t->priority = p;
    }
    mrtos_exit_critical(cs);
}

uint32_t mrtos_tick_count(void) { return g_ticks; }
uint32_t mrtos_uptime_ms(void)  { return (uint32_t)(((uint64_t)g_ticks * 1000u) / MRTOS_TICK_RATE_HZ); }

/* ------------------------------------------------------------------ */
/* Direct-to-task notifications                                        */
/* ------------------------------------------------------------------ */
mrtos_err_t mrtos_notify(mrtos_tcb_t *task, uint32_t value)
{
    if (task == NULL || task->state == MRTOS_TASK_TERMINATED) return MRTOS_ERR_INVALID_PARAM;
    uint32_t cs = mrtos_enter_critical();
    task->notif_value = value;
    task->notif_pending = true;
    bool waiting = (task->wait_list == &g_notif_wait);
    mrtos_exit_critical(cs);
    if (waiting) mrtos__wake(task);
    return MRTOS_OK;
}

/* Sticky notifications: a notify that lands before the task calls
 * mrtos_notify_wait() (or between its wake and the next wait) is held
 * in the TCB and consumed by the next wait instead of being lost.
 * The pending check and arming the wait happen under ONE critical
 * section, so a notify from another task (or an ISR on ports that
 * enter the kernel critical section) can never slip between them. */
mrtos_err_t mrtos_notify_wait(uint32_t timeout, uint32_t *value_out)
{
    uint32_t cs = mrtos_enter_critical();
    mrtos_tcb_t *t = g_current;
    if (t == NULL) {                        /* not started yet            */
        mrtos_exit_critical(cs);
        return MRTOS_ERR_GENERIC;
    }
    if (t->notif_pending) {                 /* sticky: consume right away */
        t->notif_pending = false;
        if (value_out) *value_out = t->notif_value;
        mrtos_exit_critical(cs);
        return MRTOS_OK;
    }
    /* not pending: arm the wait under the same lock, then park        */
    wait_push(&g_notif_wait, t);
    t->state = MRTOS_TASK_BLOCKED;
    t->timed_out = false;
    if (timeout != MRTOS_WAIT_FOREVER) delay_insert(t, timeout);
    MRTOS__TRACE(MRTOS_TRACE_BLOCK, t);
    g_current = NULL;
    mrtos_exit_critical(cs);
    port_park();

    if (t->timed_out) {
        t->notif_pending = false;           /* timed out                  */
        return MRTOS_ERR_TIMEOUT;
    }
    t->notif_pending = false;               /* woken by mrtos_notify      */
    if (value_out) *value_out = t->notif_value;
    return MRTOS_OK;
}

mrtos_err_t mrtos_notify_clear(void)
{
    uint32_t cs = mrtos_enter_critical();
    g_current->notif_pending = false;
    mrtos_exit_critical(cs);
    return MRTOS_OK;
}

void mrtos_get_stats(mrtos_stats_t *out)
{
    if (!out) return;
    uint32_t cs = mrtos_enter_critical();
    out->ticks      = g_ticks;
    out->switches   = g_switches;
    out->idle_ticks = g_idle_ticks;
    out->tasks = 0;
    for (int i = 0; i < MRTOS_MAX_TASKS; i++)
        if (g_pool[i]) out->tasks++;
#if MRTOS_TIMING_JITTER_STATS
    out->jitter_max = g_jitter_max;
    out->jitter_events = g_jitter_events;
#endif
    mrtos_exit_critical(cs);
}

/* ------------------------------------------------------------------ */
/* Stack guard: pattern-filled stacks + bottom canary                  */
/* ------------------------------------------------------------------ */
/* Weak default: measure the TCB stack (used by the Cortex-M/ESP32/
 * RISC-V/AVR reference ports where the task runs on its own stack
 * array). Ports with other stack storage override port_stack_query()
 * (see port.h) — the POSIX simulator reports its host pthread stacks. */
__attribute__((weak))
bool port_stack_query(mrtos_tcb_t *t, mrtos_stack_info_t *out)
{
    if (!t || !out) return false;
    out->size = MRTOS_STACK_WORDS * sizeof(uint32_t);
    size_t free_words = 0;
    for (size_t i = 1; i < MRTOS_STACK_WORDS; i++) {
        if (t->stack[i] != MRTOS_STACK_FILL_WORD) break;
        free_words++;
    }
    out->free       = free_words * sizeof(uint32_t);
    out->overflowed = (t->stack[0] != MRTOS_STACK_CANARY_WORD);
    return true;
}

size_t mrtos_task_stack_size(mrtos_tcb_t *task)
{
    mrtos_stack_info_t si;
    if (!port_stack_query(task, &si))
        return task ? MRTOS_STACK_WORDS * sizeof(uint32_t) : 0;
    return si.size;
}

size_t mrtos_task_stack_free(mrtos_tcb_t *task)
{
    mrtos_stack_info_t si;
    if (!port_stack_query(task, &si))
        return task ? MRTOS_STACK_WORDS * sizeof(uint32_t) : 0;
    return si.free;
}

bool mrtos_task_stack_overflowed(mrtos_tcb_t *task)
{
    mrtos_stack_info_t si;
    if (!port_stack_query(task, &si)) return false;
    return si.overflowed;
}

uint32_t mrtos_task_runtime_ticks(mrtos_tcb_t *task)
{
    return task ? task->runtime_ticks : 0;
}

/* ps-style report over every live task (plus the idle task): name,
 * state, priority, switches, share of CPU time held, stack watermark. */
void mrtos_task_dump(void)
{
    static const char *const st_name[] = {
        "READY", "RUN", "BLOCKED", "SUSPEND", "DEAD"
    };
    mrtos_dbg_print("task dump @ tick %lu\n", (unsigned long)mrtos_tick_count());
    mrtos_dbg_print("%-11s %-8s %2s %8s %5s %-13s %s\n",
                    "name", "state", "p", "switch", "cpu%", "stack used/total",
                    "note");

    mrtos_tcb_t *list[MRTOS_MAX_TASKS + 1];
    uint32_t n = 0;
    uint32_t cs = mrtos_enter_critical();       /* snapshot under lock      */
    for (int i = 0; i < MRTOS_MAX_TASKS; i++)
        if (g_pool[i]) list[n++] = g_pool[i];
    mrtos_exit_critical(cs);
    list[n++] = &g_idle_task;

    uint32_t now = mrtos_tick_count();
    for (uint32_t i = 0; i < n; i++) {
        mrtos_tcb_t *t = list[i];
        mrtos_stack_info_t si;
        char stack_str[28];
        const char *note = "";
        if (port_stack_query(t, &si)) {
            snprintf(stack_str, sizeof(stack_str), "%zu/%zu B",
                     si.size - si.free, si.size);
            note = si.overflowed ? "OVERFLOW?" : "";
        } else {
            snprintf(stack_str, sizeof(stack_str), "n/a");
            note = "no stack query";
        }
        uint32_t pct = now ? (uint32_t)(((uint64_t)t->runtime_ticks * 100u +
                                         now / 2u) / now) : 0u;
        int st = (int)t->state;
        if (st < 0 || st > 4) st = 4;
        mrtos_dbg_print("%-11s %-8s %2u %8lu %4u%% %-13s %s\n",
                        t->name, st_name[st], (unsigned)t->priority,
                        (unsigned long)t->switches, (unsigned)pct,
                        stack_str, note);
    }
}

/* Compile-time build/hardware configuration report. */
const char *mrtos_build_info(void)
{
#ifdef MRTOS_PROFILE_TINY
    return "mrtos " MRTOS_HW_NAME " profile=tiny"
           " tick="      MRTOS_STRINGIFY(MRTOS_TICK_RATE_HZ) "Hz"
           " tasks="     MRTOS_STRINGIFY(MRTOS_MAX_TASKS)
           " heap="      MRTOS_STRINGIFY(MRTOS_HEAP_SIZE)
           " try_depth=" MRTOS_STRINGIFY(MRTOS_TRY_DEPTH)
           " opt="       MRTOS_STRINGIFY(MRTOS_OPT_LEVEL);
#else
    return "mrtos " MRTOS_HW_NAME " profile=std"
           " tick="      MRTOS_STRINGIFY(MRTOS_TICK_RATE_HZ) "Hz"
           " tasks="     MRTOS_STRINGIFY(MRTOS_MAX_TASKS)
           " heap="      MRTOS_STRINGIFY(MRTOS_HEAP_SIZE)
           " try_depth=" MRTOS_STRINGIFY(MRTOS_TRY_DEPTH)
           " opt="       MRTOS_STRINGIFY(MRTOS_OPT_LEVEL);
#endif
}

/* ------------------------------------------------------------------ */
/* Weak hooks                                                          */
/* ------------------------------------------------------------------ */
__attribute__((weak)) void mrtos_hook_idle(void) {}
__attribute__((weak)) void mrtos_hook_tick(void) {}
__attribute__((weak)) void mrtos_hook_dispatch(mrtos_tcb_t *t) { (void)t; }

/* ------------------------------------------------------------------ */
/* Tickless idle support (used by src/power.c)                         */
/* ------------------------------------------------------------------ */
/* The idle task calls mrtos__power_idle() between the user idle hook
 * and port_idle(). The kernel's default is a no-op; power.c overrides
 * it when MRTOS_ENABLE_TICKLESS is set. The port-side counterpart,
 * port_sleep_ticks(), has a weak default here too: ports that cannot
 * stop their tick source return 0 (nothing to credit) and the power
 * manager simply never takes a window. */
__attribute__((weak)) void mrtos__power_idle(void) {}
__attribute__((weak)) uint32_t port_sleep_ticks(uint32_t ticks)
{
    (void)ticks;
    return 0;
}

/* Next timed deadline in ticks for the tickless idle: 0 = nothing
 * pending, 1 = an event is already due, otherwise the ticks until the
 * earliest delayed wake-up (delays and blocking timeouts share the
 * same sorted delay list). Caller: idle task context. */
uint32_t mrtos__next_deadline(void)
{
    uint32_t cs = mrtos_enter_critical();
    uint32_t d = 0;
    if (g_delayed) {
        int32_t delta = (int32_t)(g_delayed->wake_tick - g_ticks);
        d = (delta <= 0) ? 1u : (uint32_t)delta;
    }
    mrtos_exit_critical(cs);
    return d;
}

/* Credit ticks slept by a tickless window: queue them as pending so
 * the scheduler loop processes expired delays, due timers and jitter
 * accounting at its regular safe points — the same path a hardware
 * tick interrupt takes. Caller: idle task context. */
void mrtos__tick_advance(uint32_t n)
{
    if (n == 0) return;
    uint32_t cs = mrtos_enter_critical();
    g_pending_ticks += n;
    mrtos_exit_critical(cs);
}
