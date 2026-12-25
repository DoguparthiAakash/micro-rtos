/*
 * Micro-RTOS watchdog channels — deadline monitor for tasks, drivers
 * and ISRs.
 *
 * A channel is a named deadline contract: the owner kicks it
 * periodically with mrtos_wdt_kick() and a health scan
 * (mrtos_wdt_check()) detects any channel that has not been kicked
 * within its window. Expiry handling is deliberate:
 *
 *   - expired channels are re-armed inside the scan (under the kernel
 *     critical section) so a stalled channel does not re-fire on every
 *     scan;
 *   - the expiry callback (MRTOS_WDT_F_RESET) runs *after* the scan
 *     released the lock, in the context of the mrtos_wdt_check()
 *     caller — a monitor task or the tick hook — so it may call back
 *     into the kernel (log, suspend, restart) or feed a hardware
 *     watchdog;
 *   - MRTOS_WDT_F_ONESHOT disables the channel after its first expiry
 *     (a "latched" fault: someone must re-register to re-enable).
 *
 * Complementary to the service manager (which manages tasks): channels
 * can guard ISRs, driver queues, sensor polls and code paths that have
 * no TCB. Everything is critical-section guarded, so kicks are safe
 * from interrupt context on ports that enter the kernel critical
 * section from ISRs. Tick arithmetic is wrap-safe (signed delta).
 *
 * Zero heap: the caller owns the static mrtos_wdt_t; the registry is
 * an intrusive list capped by MRTOS_WDT_CHANNELS.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "micro_rtos.h"

static mrtos_wdt_t *g_wdt_head;
static uint32_t     g_wdt_registered;

mrtos_err_t mrtos_wdt_register(mrtos_wdt_t *w, const char *name,
                               uint32_t window, uint8_t flags,
                               mrtos_wdt_fn_t cb, void *arg)
{
    if (w == NULL || name == NULL || window == 0) return MRTOS_ERR_INVALID_PARAM;

    uint32_t cs = mrtos_enter_critical();
    /* live check by identity (never read caller memory before it is
     * initialized — a non-zeroed struct is still safe to register) */
    for (mrtos_wdt_t *p = g_wdt_head; p; p = p->next) {
        if (p == w) {
            mrtos_exit_critical(cs);
            return MRTOS_ERR_INVALID_PARAM;    /* already live           */
        }
    }
    if (g_wdt_registered >= MRTOS_WDT_CHANNELS) {
        mrtos_exit_critical(cs);
        return MRTOS_ERR_NO_RESOURCE;
    }
    memset(w, 0, sizeof(*w));
    w->name      = name;
    w->window    = window;
    w->flags     = flags;
    w->cb        = cb;
    w->arg       = arg;
    w->last_kick = mrtos_tick_count();          /* armed from now          */
    w->registered = true;
    w->next      = g_wdt_head;
    g_wdt_head   = w;
    g_wdt_registered++;
    mrtos_exit_critical(cs);
    return MRTOS_OK;
}

mrtos_err_t mrtos_wdt_unregister(mrtos_wdt_t *w)
{
    if (w == NULL || !w->registered) return MRTOS_ERR_INVALID_PARAM;

    uint32_t cs = mrtos_enter_critical();
    mrtos_wdt_t **pp = &g_wdt_head;
    while (*pp && *pp != w) pp = &(*pp)->next;
    if (*pp == NULL) {                          /* not on the registry     */
        mrtos_exit_critical(cs);
        return MRTOS_ERR_INVALID_PARAM;
    }
    *pp = w->next;
    w->next = NULL;
    w->registered = false;
    if (g_wdt_registered) g_wdt_registered--;
    mrtos_exit_critical(cs);
    return MRTOS_OK;
}

/* Feed the channel: re-arm the deadline from the current tick.
 * Critical-section guarded, so safe from ISR context on ports that
 * enter the kernel critical section from interrupt handlers. */
mrtos_err_t mrtos_wdt_kick(mrtos_wdt_t *w)
{
    if (w == NULL || !w->registered) return MRTOS_ERR_INVALID_PARAM;
    uint32_t cs = mrtos_enter_critical();
    w->last_kick = mrtos_tick_count();
    mrtos_exit_critical(cs);
    return MRTOS_OK;
}

uint32_t mrtos_wdt_remaining(const mrtos_wdt_t *w)
{
    if (w == NULL || !w->registered) return 0;
    uint32_t cs = mrtos_enter_critical();
    uint32_t now = mrtos_tick_count();
    int32_t left = (int32_t)w->window - (int32_t)(now - w->last_kick);
    mrtos_exit_critical(cs);
    return (left > 0) ? (uint32_t)left : 0u;
}

uint32_t mrtos_wdt_count(void)
{
    uint32_t cs = mrtos_enter_critical();
    uint32_t n = g_wdt_registered;
    mrtos_exit_critical(cs);
    return n;
}

/* Health scan: detect, re-arm and (optionally) report expired channels.
 * Returns the number of channels that expired in this scan. Callbacks
 * run after the lock is released, so they may call back into the
 * kernel — including unregistering themselves or other channels. */
uint32_t mrtos_wdt_check(void)
{
    mrtos_wdt_t *expired[MRTOS_WDT_CHANNELS];
    uint32_t n_expired = 0;

    uint32_t cs = mrtos_enter_critical();
    uint32_t now = mrtos_tick_count();
    for (mrtos_wdt_t *w = g_wdt_head; w; ) {
        mrtos_wdt_t *nx = w->next;      /* capture BEFORE any unlink      */
        if ((int32_t)(now - w->last_kick) >= (int32_t)w->window) {
            if (n_expired < MRTOS_WDT_CHANNELS) expired[n_expired++] = w;
            w->expiries++;
            w->last_kick = now;                 /* re-arm: no repeat fire  */
            if (w->flags & MRTOS_WDT_F_ONESHOT) {
                /* latch the fault: leave the registry, keep counters   */
                mrtos_wdt_t **pp = &g_wdt_head;
                while (*pp && *pp != w) pp = &(*pp)->next;
                if (*pp) *pp = w->next;
                w->next = NULL;
                w->registered = false;
                if (g_wdt_registered) g_wdt_registered--;
            }
        }
        w = nx;                                 /* nx survives the unlink  */
    }
    mrtos_exit_critical(cs);

    for (uint32_t i = 0; i < n_expired; i++) {
        mrtos_wdt_t *w = expired[i];
        if ((w->flags & MRTOS_WDT_F_RESET) && w->cb) w->cb(w, w->arg);
    }
    return n_expired;
}

/* Full registry report: name, window, last kick, time left, expiries,
 * flags. Printed under the critical section (diagnostics dump). */
void mrtos_wdt_dump(void)
{
    mrtos_dbg_print("watchdog: %lu channel(s) registered\n",
                    (unsigned long)g_wdt_registered);
    mrtos_dbg_print("%-11s %-7s %-8s %-7s %-8s %s\n",
                    "name", "window", "kick@tick", "left", "expiries", "flags");

    uint32_t cs = mrtos_enter_critical();
    uint32_t now = mrtos_tick_count();
    for (mrtos_wdt_t *w = g_wdt_head; w; w = w->next) {
        int32_t left = (int32_t)w->window - (int32_t)(now - w->last_kick);
        if (left < 0) left = 0;
        char fl[4];
        fl[0] = (w->flags & MRTOS_WDT_F_RESET)   ? 'R' : '-';
        fl[1] = (w->flags & MRTOS_WDT_F_ONESHOT) ? '1' : '-';
        fl[2] = '\0';
        mrtos_dbg_print("%-11s %-7lu %-8lu %-7ld %-8lu %s\n",
                        w->name, (unsigned long)w->window,
                        (unsigned long)w->last_kick, (long)left,
                        (unsigned long)w->expiries, fl);
    }
    mrtos_exit_critical(cs);
}
