/*
 * Micro-RTOS scheduler trace — opt-in event ring for post-mortem
 * scheduling analysis.
 *
 * The kernel records a tick-stamped record for every task lifecycle
 * event (create, dispatch, block, wake, timeout, suspend, resume,
 * exit) into a static ring buffer. The ring is printable on demand —
 * typically after a fault or from the diagnostics shell — so the last
 * scheduler activity before a problem can be inspected without a
 * debugger or an external trace tool.
 *
 * The feature is compiled out entirely unless -DMRTOS_ENABLE_TRACE=1;
 * disabled builds expose only stubs (counters return 0, init returns
 * MRTOS_ERR_NOT_INITIALIZED), so nothing lands on the device unless
 * you ask for it. RAM cost when enabled: MRTOS_TRACE_DEPTH * ~20 B
 * (e.g. 64 records x 20 B = 1280 B on 32-bit CPUs; shrink DEPTH for
 * tiny targets).
 *
 * Recording is ISR-safe: pushes happen with the kernel critical
 * section already held (the kernel instruments only paths it already
 * protects), so the ring needs no locking of its own.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include <stdio.h>
#include "micro_rtos.h"

#if MRTOS_ENABLE_TRACE

static mrtos_trace_rec_t g_trace[MRTOS_TRACE_DEPTH];
static uint32_t g_trace_head;               /* next write slot            */
static uint32_t g_trace_count;              /* valid records (<= DEPTH)   */
static uint32_t g_trace_seq;                /* records ever recorded      */
static uint32_t g_trace_dropped;            /* records overwritten        */
static bool     g_trace_ready;

static const char *const ev_name[] = {
    "CREATE", "DISPATCH", "BLOCK", "WAKE",
    "TIMEOUT", "SUSPEND", "RESUME", "EXIT"
};

static const char *const st_name[] = {
    "READY", "RUN", "BLOCKED", "SUSPEND", "DEAD"
};

/* Called by the kernel with the critical section already held. */
void mrtos__trace_push(uint8_t ev, const mrtos_tcb_t *t)
{
    if (!g_trace_ready) return;
    mrtos_trace_rec_t *r = &g_trace[g_trace_head];
    r->tick  = mrtos_tick_count();          /* plain read; cs is held     */
    r->ev    = ev;
    if (t) {
        size_t nl = strlen(t->name);
        if (nl > MRTOS_NAME_LEN - 1) nl = MRTOS_NAME_LEN - 1;
        memcpy(r->name, t->name, nl);
        r->name[nl] = '\0';
        r->prio  = t->priority;
        r->state = (uint8_t)t->state;
    } else {
        r->name[0] = '\0';
        r->prio  = 0xFF;
        r->state = 0xFF;
    }
    g_trace_head = (g_trace_head + 1) % MRTOS_TRACE_DEPTH;
    if (g_trace_count < MRTOS_TRACE_DEPTH) g_trace_count++;
    else g_trace_dropped++;                 /* oldest record overwritten  */
    g_trace_seq++;
}

mrtos_err_t mrtos_trace_init(void)
{
    uint32_t cs = mrtos_enter_critical();
    memset(g_trace, 0, sizeof(g_trace));
    g_trace_head = 0;
    g_trace_count = 0;
    g_trace_seq = 0;
    g_trace_dropped = 0;
    g_trace_ready = true;
    mrtos_exit_critical(cs);
    return MRTOS_OK;
}

void mrtos_trace_clear(void)
{
    uint32_t cs = mrtos_enter_critical();
    g_trace_head = 0;
    g_trace_count = 0;
    g_trace_dropped = 0;
    mrtos_exit_critical(cs);
}

uint32_t mrtos_trace_count(void)   { return g_trace_ready ? g_trace_count   : 0; }
uint32_t mrtos_trace_dropped(void) { return g_trace_ready ? g_trace_dropped : 0; }
uint32_t mrtos_trace_total(void)   { return g_trace_ready ? g_trace_seq     : 0; }

/* Copy out record `index` (0 = oldest stored record). */
bool mrtos_trace_get(uint32_t index, mrtos_trace_rec_t *out)
{
    if (!out) return false;
    uint32_t cs = mrtos_enter_critical();
    bool ok = g_trace_ready && index < g_trace_count;
    if (ok) {
        uint32_t start = (g_trace_head + MRTOS_TRACE_DEPTH - g_trace_count) %
                         MRTOS_TRACE_DEPTH;
        *out = g_trace[(start + index) % MRTOS_TRACE_DEPTH];
    }
    mrtos_exit_critical(cs);
    return ok;
}

void mrtos_trace_dump(void)
{
    mrtos_trace_rec_t rec;
    uint32_t n = mrtos_trace_count();
    mrtos_dbg_print("--- trace: %u record(s), %u dropped, %u total ---\n",
                    (unsigned)n, (unsigned)mrtos_trace_dropped(),
                    (unsigned)mrtos_trace_total());
    mrtos_dbg_print("%-9s %-9s %-13s %3s %s\n",
                    "tick", "event", "task", "p", "state");
    for (uint32_t i = 0; i < n; i++) {
        if (!mrtos_trace_get(i, &rec)) break;
        const char *en = (rec.ev < sizeof(ev_name) / sizeof(ev_name[0]))
                         ? ev_name[rec.ev] : "?";
        const char *sn = (rec.state < 5) ? st_name[rec.state]
                         : (rec.state == 0xFF ? "-" : "?");
        mrtos_dbg_print("%-9lu %-9s %-13s %3u %s\n",
                        (unsigned long)rec.tick, en, rec.name,
                        rec.prio == 0xFF ? 0u : (unsigned)rec.prio, sn);
    }
}

#else /* !MRTOS_ENABLE_TRACE: compiled out, API stays linkable */

void mrtos__trace_push(uint8_t ev, const mrtos_tcb_t *t)
{
    (void)ev; (void)t;
}

mrtos_err_t mrtos_trace_init(void)  { return MRTOS_ERR_NOT_INITIALIZED; }
void        mrtos_trace_dump(void)  {}
void        mrtos_trace_clear(void) {}
uint32_t    mrtos_trace_count(void)   { return 0; }
uint32_t    mrtos_trace_dropped(void) { return 0; }
uint32_t    mrtos_trace_total(void)   { return 0; }
bool        mrtos_trace_get(uint32_t index, mrtos_trace_rec_t *out)
{
    (void)index; (void)out;
    return false;
}

#endif /* MRTOS_ENABLE_TRACE */
