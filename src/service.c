/*
 * Micro-RTOS service manager — efficient lifecycle management for
 * task-based services.
 *
 * A service wraps a long-running task with:
 *   - a name and a lifecycle state (STOPPED / RUNNING / FAULTED)
 *   - a heartbeat contract: the task calls mrtos_svc_heartbeat() and a
 *     health check flags services that stopped beating
 *   - automatic restart policy (opt-in flag) with a restart counter
 *   - a registry report (mrtos_svc_dump) for diagnostics
 *
 * Zero heap usage: the caller supplies the static TCB, and the registry
 * is a static slot list. All operations are critical-section safe.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "micro_rtos.h"

static mrtos_svc_t *g_svc_reg[MRTOS_MAX_SERVICES];
static uint32_t     g_svc_reg_count;

static int32_t svc_find(const mrtos_svc_t *s)
{
    for (uint32_t i = 0; i < MRTOS_MAX_SERVICES; i++)
        if (g_svc_reg[i] == s) return (int32_t)i;
    return -1;
}

mrtos_err_t mrtos_svc_register(mrtos_svc_t *s, const char *name,
                               mrtos_tcb_t *tcb, void (*entry)(void *),
                               void *arg, mrtos_prio_t prio,
                               uint32_t beat_timeout, uint8_t flags)
{
    MRTOS_CHECK_PARAM(s);
    if (MRTOS_UNLIKELY(name == NULL || tcb == NULL || entry == NULL))
        return MRTOS_ERR_INVALID_PARAM;
    if (MRTOS_UNLIKELY(prio >= MRTOS_MAX_PRIORITIES))
        return MRTOS_ERR_INVALID_PARAM;

    uint32_t cs = mrtos_enter_critical();
    int slot = -1;
    for (uint32_t i = 0; i < MRTOS_MAX_SERVICES; i++) {
        if (g_svc_reg[i] == s) { mrtos_exit_critical(cs); return MRTOS_ERR_INVALID_PARAM; }
        if (g_svc_reg[i] == NULL && slot < 0) slot = (int)i;
    }
    if (slot < 0) { mrtos_exit_critical(cs); return MRTOS_ERR_NO_RESOURCE; }
    g_svc_reg[slot] = s;
    g_svc_reg_count++;
    mrtos_exit_critical(cs);

    memset(s, 0, sizeof(*s));
    s->name         = name;
    s->task         = tcb;
    s->entry        = entry;
    s->arg          = arg;
    s->prio         = prio;
    s->state        = MRTOS_SVC_STOPPED;
    s->beat_timeout = beat_timeout;
    s->flags        = flags;
    return MRTOS_OK;
}

/* Start: first call creates the task (consumes a static pool slot);
 * later calls resume the suspended task — cheap, no pool churn. */
mrtos_err_t mrtos_svc_start(mrtos_svc_t *s)
{
    MRTOS_CHECK_PARAM(s);
    if (MRTOS_UNLIKELY(svc_find(s) < 0)) return MRTOS_ERR_INVALID_PARAM;
    if (s->state == MRTOS_SVC_RUNNING) return MRTOS_ERR_BUSY;

    if (!s->has_task) {
        mrtos_err_t err = mrtos_task_create(s->task, s->name, s->entry,
                                            s->arg, s->prio);
        if (err != MRTOS_OK) return err;    /* pool full, bad prio, ...  */
        s->has_task = true;
    } else {
        mrtos_task_resume(s->task);         /* wakes a suspended task    */
    }
    s->state     = MRTOS_SVC_RUNNING;
    s->last_beat = mrtos_tick_count();
    return MRTOS_OK;
}

/* Stop: suspend the task wherever it is (kernel suspend detaches it
 * from wait/delay lists), so it holds its slot but no CPU. */
mrtos_err_t mrtos_svc_stop(mrtos_svc_t *s)
{
    MRTOS_CHECK_PARAM(s);
    if (MRTOS_UNLIKELY(svc_find(s) < 0)) return MRTOS_ERR_INVALID_PARAM;
    if (s->state != MRTOS_SVC_RUNNING && s->state != MRTOS_SVC_FAULTED)
        return MRTOS_ERR_GENERIC;

    mrtos_task_suspend(s->task);
    s->state = MRTOS_SVC_STOPPED;
    return MRTOS_OK;
}

mrtos_err_t mrtos_svc_restart(mrtos_svc_t *s)
{
    mrtos_err_t err = mrtos_svc_stop(s);
    if (err != MRTOS_OK && err != MRTOS_ERR_GENERIC) return err;
    return mrtos_svc_start(s);
}

void mrtos_svc_heartbeat(mrtos_svc_t *s)
{
    if (MRTOS_UNLIKELY(s == NULL)) return;
    s->last_beat = mrtos_tick_count();
}

mrtos_svc_state_t mrtos_svc_state(const mrtos_svc_t *s)
{
    return s ? s->state : MRTOS_SVC_STOPPED;
}

/* Health scan: a RUNNING service that has not beaten within its window
 * (and required one) is marked FAULTED and, if the auto-restart flag is
 * set, restarted with a fresh task. Returns the number of services that
 * faulted or were restarted by this call. */
uint32_t mrtos_svc_check_health(void)
{
    uint32_t events = 0;
    uint32_t now = mrtos_tick_count();
    uint32_t cs = mrtos_enter_critical();
    for (uint32_t i = 0; i < MRTOS_MAX_SERVICES; i++) {
        mrtos_svc_t *s = g_svc_reg[i];
        if (!s || s->state != MRTOS_SVC_RUNNING || s->beat_timeout == 0)
            continue;
        uint32_t elapsed = now - s->last_beat;
        if ((int32_t)(elapsed - s->beat_timeout) < 0)
            continue;
        mrtos_exit_critical(cs);
        s->state = MRTOS_SVC_FAULTED;
        events++;
        if (s->flags & MRTOS_SVC_F_AUTO_RESTART) {
            if (mrtos_svc_restart(s) == MRTOS_OK) {
                s->restarts++;
                s->state = MRTOS_SVC_RUNNING;
            }
        }
        cs = mrtos_enter_critical();
    }
    mrtos_exit_critical(cs);
    return events;
}

uint32_t mrtos_svc_count_running(void)
{
    uint32_t n = 0;
    uint32_t cs = mrtos_enter_critical();
    for (uint32_t i = 0; i < MRTOS_MAX_SERVICES; i++)
        if (g_svc_reg[i] && g_svc_reg[i]->state == MRTOS_SVC_RUNNING) n++;
    mrtos_exit_critical(cs);
    return n;
}

void mrtos_svc_dump(void)
{
    uint32_t cs = mrtos_enter_critical();
    mrtos_dbg_print("== mrtos service registry (%u/%u slots) ==\n",
                    (unsigned)g_svc_reg_count, (unsigned)MRTOS_MAX_SERVICES);
    for (uint32_t i = 0; i < MRTOS_MAX_SERVICES; i++) {
        mrtos_svc_t *s = g_svc_reg[i];
        if (!s) continue;
        static const char *st[] = { "STOPPED", "RUNNING", "FAULTED" };
        mrtos_dbg_print("  [%u] %-12s %-8s beat@%u window=%u restarts=%u%s\n",
                        (unsigned)i, s->name, st[s->state],
                        (unsigned)s->last_beat, (unsigned)s->beat_timeout,
                        (unsigned)s->restarts,
                        (s->flags & MRTOS_SVC_F_AUTO_RESTART) ? " auto" : "");
    }
    mrtos_exit_critical(cs);
}
