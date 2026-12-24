/*
 * Micro-RTOS software timers: one-shot and auto-reload, callbacks run
 * in scheduler context right after tick processing — keep them short.
 *
 * SPDX-License-Identifier: MIT
 */
#include "micro_rtos.h"
#include "port/port.h"

static mrtos_timer_t *g_timers;
static uint32_t g_timer_count;

void mrtos__timer_init(void)
{
    g_timers = NULL;
    g_timer_count = 0;
}

/* Called from the scheduler after tick processing, inside critical. */
void mrtos__timer_process(void)
{
    uint32_t now = mrtos_tick_count();
    for (mrtos_timer_t *t = g_timers; t; t = t->next) {
        if (!t->active) continue;
        while ((int32_t)(now - t->expiry) >= 0) {
            if (t->type == MRTOS_TIMER_AUTO_RELOAD) {
                t->expiry += t->period;
            } else {
                t->active = false;
            }
            if (t->cb) t->cb(t->arg);
            if (t->type == MRTOS_TIMER_ONE_SHOT) break;
        }
    }
}

/* Earliest active-timer expiry, in ticks from now, +1 (used by the
 * tickless power manager): 0 = no active timers, 1 = one is due right
 * now (never sleep past it). */
uint32_t mrtos__timer_next_deadline(void)
{
    uint32_t now = mrtos_tick_count();
    uint32_t out = 0;
    for (mrtos_timer_t *t = g_timers; t; t = t->next) {
        if (!t->active) continue;
        int32_t rel = (int32_t)(t->expiry - now);
        if (rel <= 0) return 1;
        uint32_t cand = (uint32_t)rel + 1u;
        if (out == 0 || cand < out) out = cand;
    }
    return out;
}

mrtos_err_t mrtos_timer_create(mrtos_timer_t *t, const char *name,
                               mrtos_timer_type_t type, uint32_t period_ms,
                               mrtos_timer_cb_t cb, void *arg)
{
    if (!t || !name || !cb || period_ms == 0) return MRTOS_ERR_INVALID_PARAM;
    t->name   = name;
    t->type   = type;
    t->period = (uint32_t)(((uint64_t)period_ms * MRTOS_TICK_RATE_HZ + 999) / 1000);
    t->cb     = cb;
    t->arg    = arg;
    t->active = false;
    t->next   = NULL;

    uint32_t cs = mrtos_enter_critical();
    if (g_timers == NULL) {
        g_timers = t;
    } else {
        mrtos_timer_t *c = g_timers;
        while (c->next) c = c->next;
        c->next = t;
    }
    g_timer_count++;
    mrtos_exit_critical(cs);
    return MRTOS_OK;
}

mrtos_err_t mrtos_timer_start(mrtos_timer_t *t)
{
    if (!t || !t->cb) return MRTOS_ERR_INVALID_PARAM;
    uint32_t cs = mrtos_enter_critical();
    t->expiry = mrtos_tick_count() + t->period;
    t->active = true;
    mrtos_exit_critical(cs);
    return MRTOS_OK;
}

mrtos_err_t mrtos_timer_stop(mrtos_timer_t *t)
{
    if (!t) return MRTOS_ERR_INVALID_PARAM;
    t->active = false;
    return MRTOS_OK;
}
