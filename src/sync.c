/*
 * Micro-RTOS synchronization: mutex with priority inheritance,
 * counting semaphore, event groups, condition variables.
 *
 * SPDX-License-Identifier: MIT
 */
#include "micro_rtos.h"
#include "port/port.h"

/* Implemented in kernel.c */
mrtos_err_t mrtos__block_current(mrtos_tcb_t **wait_list, uint32_t timeout);
void        mrtos__wake(mrtos_tcb_t *t);
void        mrtos__set_priority(mrtos_tcb_t *t, mrtos_prio_t p);
void        mrtos__unblock_ready(mrtos_tcb_t *t);
#define g_current (mrtos_task_current())

/* ------------------------------------------------------------------ */
/* Mutex (non-recursive, priority inheritance)                         */
/* ------------------------------------------------------------------ */
void mrtos_mutex_init(mrtos_mutex_t *m)
{
    if (!m) return;
    m->locked    = false;
    m->owner     = NULL;
    m->wait_list = NULL;
}

mrtos_err_t mrtos_mutex_lock(mrtos_mutex_t *m, uint32_t timeout)
{
    if (!m) return MRTOS_ERR_INVALID_PARAM;
    for (;;) {
        uint32_t cs = mrtos_enter_critical();
        if (!m->locked) {
            m->locked = true;
            m->owner  = g_current;
            mrtos_exit_critical(cs);
            return MRTOS_OK;
        }
        if (m->owner == g_current) {         /* non-recursive */
            mrtos_exit_critical(cs);
            return MRTOS_ERR_BUSY;
        }
        /* priority inheritance: boost the owner if it is lower */
        if (m->owner->priority > g_current->priority)
            mrtos__set_priority(m->owner, g_current->priority);
        mrtos_exit_critical(cs);
        return mrtos__block_current(&m->wait_list, timeout);
    }
}

mrtos_err_t mrtos_mutex_unlock(mrtos_mutex_t *m)
{
    if (!m) return MRTOS_ERR_INVALID_PARAM;
    uint32_t cs = mrtos_enter_critical();
    if (!m->locked || m->owner != g_current) {
        mrtos_exit_critical(cs);
        return MRTOS_ERR_INVALID_PARAM;
    }
    mrtos_tcb_t *next = m->wait_list;       /* head = highest priority waiter */
    m->owner  = next;
    m->locked = (next != NULL);
    if (next) {
        mrtos_tcb_t **pp = &m->wait_list;
        while (*pp) { if (*pp == next) { *pp = next->next; break; } pp = &(*pp)->next; }
        next->next = NULL;
        next->wait_list = NULL;
    }
    /* restore our base priority (drop PI boost) */
    if (g_current->priority != g_current->base_priority)
        mrtos__set_priority(g_current, g_current->base_priority);
    mrtos_exit_critical(cs);
    if (next) mrtos__wake(next);
    return MRTOS_OK;
}

/* ------------------------------------------------------------------ */
/* Counting semaphore                                                  */
/* ------------------------------------------------------------------ */
void mrtos_sem_init(mrtos_sem_t *s, int32_t initial)
{
    if (!s) return;
    s->count = initial;
    s->wait_list = NULL;
}

mrtos_err_t mrtos_sem_wait(mrtos_sem_t *s, uint32_t timeout)
{
    if (!s) return MRTOS_ERR_INVALID_PARAM;
    uint32_t cs = mrtos_enter_critical();
    if (s->count > 0) {
        s->count--;
        mrtos_exit_critical(cs);
        return MRTOS_OK;
    }
    mrtos_exit_critical(cs);
    /* woken by post: the token was handed to us directly — consume it */
    return mrtos__block_current(&s->wait_list, timeout);
}

mrtos_err_t mrtos_sem_post(mrtos_sem_t *s)
{
    if (!s) return MRTOS_ERR_INVALID_PARAM;
    uint32_t cs = mrtos_enter_critical();
    mrtos_tcb_t *w = s->wait_list;
    if (w) {
        /* hand the token directly to the highest-priority waiter */
        mrtos_tcb_t **pp = &s->wait_list;
        while (*pp) { if (*pp == w) { *pp = w->next; break; } pp = &(*pp)->next; }
        w->next = NULL;
        w->wait_list = NULL;
        mrtos_exit_critical(cs);
        mrtos__wake(w);
    } else {
        if (s->count < INT32_MAX) s->count++;
        mrtos_exit_critical(cs);
    }
    return MRTOS_OK;
}

/* ------------------------------------------------------------------ */
/* Event groups                                                        */
/* ------------------------------------------------------------------ */
void mrtos_event_init(mrtos_event_t *e)
{
    if (!e) return;
    e->bits = 0;
    e->wait_list = NULL;
}

static bool event_satisfied(uint32_t mask, uint8_t opts, uint32_t bits)
{
    if (opts & MRTOS_EVENT_ALL)
        return (bits & mask) == mask;
    return (bits & mask) != 0;
}

mrtos_err_t mrtos_event_set(mrtos_event_t *e, uint32_t bits)
{
    if (!e) return MRTOS_ERR_INVALID_PARAM;
    uint32_t cs = mrtos_enter_critical();
    e->bits |= bits;
    /* detach every satisfied waiter (re-scan from head each time) */
    mrtos_tcb_t *woken = NULL;
    while (e->wait_list) {
        mrtos_tcb_t *t = e->wait_list;
        if (!event_satisfied(t->event_mask, t->event_opts, e->bits)) break;
        if (t->event_opts & MRTOS_EVENT_CLEAR_ON_EXIT)
            e->bits &= ~t->event_mask;
        e->wait_list = t->next;
        t->next = NULL;
        t->wait_list = NULL;
        t->timed_out = false;
        t->event_result = e->bits;
        mrtos__unblock_ready(t);
        woken = t;
    }
    mrtos_exit_critical(cs);
    (void)woken;
    return MRTOS_OK;
}

mrtos_err_t mrtos_event_clear(mrtos_event_t *e, uint32_t bits)
{
    if (!e) return MRTOS_ERR_INVALID_PARAM;
    uint32_t cs = mrtos_enter_critical();
    e->bits &= ~bits;
    mrtos_exit_critical(cs);
    return MRTOS_OK;
}

mrtos_err_t mrtos_event_wait(mrtos_event_t *e, uint32_t bits, uint8_t opts,
                             uint32_t *received, uint32_t timeout)
{
    if (!e) return MRTOS_ERR_INVALID_PARAM;
    uint32_t cs = mrtos_enter_critical();
    mrtos_tcb_t *t = g_current;
    if (event_satisfied(bits, opts, e->bits)) {
        uint32_t got = e->bits;
        if (opts & MRTOS_EVENT_CLEAR_ON_EXIT) e->bits &= ~bits;
        mrtos_exit_critical(cs);
        if (received) *received = got;
        return MRTOS_OK;
    }
    t->event_mask = bits;
    t->event_opts = opts;
    mrtos_exit_critical(cs);
    mrtos_err_t err = mrtos__block_current(&e->wait_list, timeout);
    cs = mrtos_enter_critical();
    uint32_t got = t->event_result;
    mrtos_exit_critical(cs);
    if (err == MRTOS_OK && received) *received = got;
    return err;
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                 */
/* ------------------------------------------------------------------ */
void mrtos_cond_init(mrtos_cond_t *c)
{
    if (c) c->wait_list = NULL;
}

mrtos_err_t mrtos_cond_wait(mrtos_cond_t *c, mrtos_mutex_t *m, uint32_t timeout)
{
    if (!c || !m || m->owner != g_current) return MRTOS_ERR_INVALID_PARAM;
    mrtos_mutex_unlock(m);
    mrtos_err_t err = mrtos__block_current(&c->wait_list, timeout);
    mrtos_mutex_lock(m, MRTOS_WAIT_FOREVER);
    return err;
}

mrtos_err_t mrtos_cond_signal(mrtos_cond_t *c)
{
    if (!c) return MRTOS_ERR_INVALID_PARAM;
    uint32_t cs = mrtos_enter_critical();
    mrtos_tcb_t *w = c->wait_list;
    if (w) {
        mrtos_tcb_t **pp = &c->wait_list;
        while (*pp) { if (*pp == w) { *pp = w->next; break; } pp = &(*pp)->next; }
        w->next = NULL;
        w->wait_list = NULL;
        mrtos_exit_critical(cs);
        mrtos__wake(w);
    } else {
        mrtos_exit_critical(cs);
    }
    return MRTOS_OK;
}

mrtos_err_t mrtos_cond_broadcast(mrtos_cond_t *c)
{
    if (!c) return MRTOS_ERR_INVALID_PARAM;
    for (;;) {
        uint32_t cs = mrtos_enter_critical();
        mrtos_tcb_t *w = c->wait_list;
        if (w) {
            mrtos_tcb_t **pp = &c->wait_list;
            while (*pp) { if (*pp == w) { *pp = w->next; break; } pp = &(*pp)->next; }
            w->next = NULL;
            w->wait_list = NULL;
            mrtos_exit_critical(cs);
            mrtos__wake(w);
        } else {
            mrtos_exit_critical(cs);
            return MRTOS_OK;
        }
    }
}
