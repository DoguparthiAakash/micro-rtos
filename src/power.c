/*
 * Micro-RTOS power manager: tickless idle with RUN / LIGHT / DEEP modes.
 *
 * The idle task calls mrtos__power_idle(), which this module overrides
 * (the kernel provides a weak no-op). RUN (default) does nothing and
 * the periodic tick keeps running exactly as before. LIGHT and DEEP
 * stop the tick source for the idle window via port_sleep_ticks():
 *
 *   1. ask the kernel for the next timed deadline (delayed task head,
 *      blocking timeout) and the timer module for the earliest timer
 *      expiry;
 *   2. sleep up to that deadline (or the mode cap when nothing is
 *      pending) — an event already due is never slept past;
 *   3. credit the ticks the port reports as slept, so the scheduler
 *      wakes expired delays and fires due timers exactly on time.
 *
 * Deterministic: deadlines are never cut short by the mechanism itself,
 * and the jitter accounting keeps working across tickless windows.
 * Static state only — no heap, works on every profile.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "micro_rtos.h"
#include "port/port.h"

/* Kernel-internal APIs used by the tickless idle (implemented in
 * kernel.c and timer.c). */
extern uint32_t mrtos__next_deadline(void);
extern uint32_t mrtos__timer_next_deadline(void);
extern void     mrtos__tick_advance(uint32_t n);

#if MRTOS_ENABLE_TICKLESS

static volatile mrtos_power_mode_t g_mode = MRTOS_POWER_RUN;
static volatile uint32_t g_sleep_events;
static volatile uint32_t g_sleep_ticks;
static volatile uint32_t g_sleep_max;

mrtos_err_t mrtos_power_set_mode(mrtos_power_mode_t mode)
{
    if (mode != MRTOS_POWER_RUN && mode != MRTOS_POWER_LIGHT &&
        mode != MRTOS_POWER_DEEP)
        return MRTOS_ERR_INVALID_PARAM;
    g_mode = mode;
    return MRTOS_OK;
}

mrtos_power_mode_t mrtos_power_get_mode(void)
{
    return g_mode;
}

void mrtos_power_stats(mrtos_power_stats_t *out)
{
    if (!out) return;
    uint32_t cs = mrtos_enter_critical();
    out->sleep_events = g_sleep_events;
    out->sleep_ticks  = g_sleep_ticks;
    out->sleep_max    = g_sleep_max;
    mrtos_exit_critical(cs);
}

/* Called by the idle task (kernel) between the user idle hook and
 * port_idle(). Takes at most one tickless window per pass. */
void mrtos__power_idle(void)
{
    if (g_mode == MRTOS_POWER_RUN) return;

    uint32_t cap = (g_mode == MRTOS_POWER_LIGHT) ? MRTOS_TICKLESS_LIGHT_MAX
                                                 : MRTOS_TICKLESS_MAX_SLEEP;

    /* next timed deadline: delayed tasks / blocking timeouts, timers */
    uint32_t d = mrtos__next_deadline();            /* 0 none, 1 due-now */
    uint32_t dt = mrtos__timer_next_deadline();
    if (dt && (d == 0 || dt < d)) d = dt;

    uint32_t want;
    if (d == 0) {
        want = cap;                                 /* nothing pending   */
    } else if (d == 1) {
        return;                                     /* event due now:    */
    } else {                                        /* never sleep past  */
        want = d - 1u;                              /* up to the deadline*/
        if (want > cap) want = cap;
    }
    if (want < MRTOS_TICKLESS_MIN_SLEEP) return;    /* not worth it      */

    /* Port stops the tick source, sleeps, restarts it and reports the
     * whole ticks actually slept. A 0 return means the port kept the
     * tick running (no suppression) — nothing to credit. */
    uint32_t slept = port_sleep_ticks(want);
    if (slept == 0) return;

    mrtos__tick_advance(slept);
    g_sleep_events++;
    g_sleep_ticks += slept;
    if (slept > g_sleep_max) g_sleep_max = slept;
}

#else  /* MRTOS_ENABLE_TICKLESS == 0: API stubs, kernel weak no-op used */

mrtos_err_t mrtos_power_set_mode(mrtos_power_mode_t mode)
{
    (void)mode;
    return MRTOS_ERR_NOT_INITIALIZED;
}

mrtos_power_mode_t mrtos_power_get_mode(void)
{
    return MRTOS_POWER_RUN;
}

void mrtos_power_stats(mrtos_power_stats_t *out)
{
    if (out) memset(out, 0, sizeof(*out));
}

#endif /* MRTOS_ENABLE_TICKLESS */
