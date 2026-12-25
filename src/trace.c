/*
 * Micro-RTOS execution trace recorder — the kernel's flight recorder.
 *
 * The scheduler's hot paths report their events here through the
 * MRTOS__TRACE() macro (src/trace.h): task create, dispatch, block,
 * wake, timeout and exit. Each record carries a tick stamp and the
 * task pointer, so mrtos_trace_dump() can print a causal history of
 * exactly what the kernel did leading up to any moment — typically
 * the moments right before a fault.
 *
 * Design:
 *   - static ring of MRTOS_TRACE_DEPTH records (caller does not own
 *     anything; the ring is kernel-owned, allocated at compile time);
 *   - a full ring overwrites the oldest records and counts the drops
 *     (mrtos_trace_dropped()), so the dump always shows the most
 *     recent history — same philosophy as the deferred ring logger;
 *   - every write runs inside a kernel critical section, so records
 *     are consistent even though they are produced from task and
 *     scheduler contexts;
 *   - compiled out entirely unless -DMRTOS_ENABLE_TRACE=1: the kernel's
 *     trace points become no-ops, this file only keeps stub API so
 *     applications still link (and report an empty trace).
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include <stdio.h>
#include "micro_rtos.h"
#include "trace.h"

typedef struct {
    uint32_t          tick;         /* tick at the event                 */
    const mrtos_tcb_t *task;        /* subject task (name read at dump)  */
    uint8_t           ev;           /* mrtos_trace_event_t               */
} trace_rec_t;

#if MRTOS_ENABLE_TRACE

static trace_rec_t      g_ring[MRTOS_TRACE_DEPTH];
static volatile uint32_t g_wr;      /* total records ever written        */
static volatile uint32_t g_dropped; /* records lost to ring overrun      */

/* Record one scheduler event. Safe from task, scheduler and (on ports
 * where ISRs take the kernel critical section) interrupt context. */
void mrtos__trace(uint8_t ev, const mrtos_tcb_t *t)
{
    uint32_t cs = mrtos_enter_critical();
    trace_rec_t *r = &g_ring[g_wr % MRTOS_TRACE_DEPTH];
    r->tick = mrtos_tick_count();
    r->task = t;
    r->ev   = ev;
    g_wr++;
    if (g_wr > MRTOS_TRACE_DEPTH)
        g_dropped = g_wr - MRTOS_TRACE_DEPTH;
    mrtos_exit_critical(cs);
}

uint32_t mrtos_trace_count(void)
{
    uint32_t n = g_wr;
    return (n > MRTOS_TRACE_DEPTH) ? MRTOS_TRACE_DEPTH : n;
}

uint32_t mrtos_trace_dropped(void) { return g_dropped; }
uint32_t mrtos_trace_total(void)   { return g_wr; }

void mrtos_trace_reset(void)
{
    uint32_t cs = mrtos_enter_critical();
    g_wr = 0;
    g_dropped = 0;
    mrtos_exit_critical(cs);
}

void mrtos_trace_dump(void)
{
    static const char *const ev_name[] = {
        "CREATE", "DISPATCH", "BLOCK", "WAKE", "TIMEOUT", "EXIT"
    };

    uint32_t cs = mrtos_enter_critical();
    uint32_t wr = g_wr;
    uint32_t dropped = g_dropped;
    mrtos_exit_critical(cs);

    mrtos_dbg_print("trace: %lu record(s) (ring %d, dropped %lu)\n",
                    (unsigned long)((wr > MRTOS_TRACE_DEPTH)
                                        ? MRTOS_TRACE_DEPTH : wr),
                    (int)MRTOS_TRACE_DEPTH, (unsigned long)dropped);
    mrtos_dbg_print("%-6s %-7s %-6s %-9s %s\n",
                    "seq", "tick", "delta", "event", "task");

    /* Walk the ring under the critical section and print directly —
     * no stack copy, so the dump is safe even on small TINY stacks.
     * A diagnostic dump is expected to hold the lock briefly; records
     * arriving meanwhile are simply counted for the next dump. */
    cs = mrtos_enter_critical();
    uint32_t n = (wr > MRTOS_TRACE_DEPTH) ? MRTOS_TRACE_DEPTH : wr;
    uint32_t prev_tick = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t seq = wr - n + i;              /* absolute sequence no.   */
        const trace_rec_t *r = &g_ring[seq % MRTOS_TRACE_DEPTH];
        if (i == 0)
            mrtos_dbg_print("%-6lu %-7lu %-6s %-9s %s\n",
                            (unsigned long)seq,
                            (unsigned long)r->tick, "-",
                            (r->ev <= MRTOS_TRACE_EXIT)
                                ? ev_name[r->ev] : "?",
                            r->task ? r->task->name : "-");
        else
            mrtos_dbg_print("%-6lu %-7lu %-6lu %-9s %s\n",
                            (unsigned long)seq,
                            (unsigned long)r->tick,
                            (unsigned long)(r->tick - prev_tick),
                            (r->ev <= MRTOS_TRACE_EXIT)
                                ? ev_name[r->ev] : "?",
                            r->task ? r->task->name : "-");
        prev_tick = r->tick;
    }
    mrtos_exit_critical(cs);
}

#else  /* disabled: stubs keep applications linking, zero RAM used */

uint32_t mrtos_trace_count(void)   { return 0; }
uint32_t mrtos_trace_dropped(void) { return 0; }
uint32_t mrtos_trace_total(void)   { return 0; }

void mrtos_trace_reset(void) {}

void mrtos_trace_dump(void)
{
    mrtos_dbg_print("trace: disabled (build with -DMRTOS_ENABLE_TRACE=1)\n");
}

#endif /* MRTOS_ENABLE_TRACE */
