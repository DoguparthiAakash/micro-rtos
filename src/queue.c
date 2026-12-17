/*
 * Micro-RTOS IPC: fixed-item message queue, byte stream buffer (SPSC),
 * deferred-execution work queue. All static, caller-owned buffers.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "micro_rtos.h"
#include "port/port.h"

/* Implemented in kernel.c */
mrtos_err_t mrtos__block_current(mrtos_tcb_t **wait_list, uint32_t timeout);
void        mrtos__wake(mrtos_tcb_t *t);

/* Generic "wake one waiter" helper for IPC objects. */
static mrtos_tcb_t *pop_waiter(mrtos_tcb_t **list)
{
    mrtos_tcb_t *w = *list;
    if (w) {
        *list = w->next;
        w->next = NULL;
        w->wait_list = NULL;
    }
    return w;
}

/* ------------------------------------------------------------------ */
/* Message queue                                                       */
/* ------------------------------------------------------------------ */
mrtos_err_t mrtos_queue_init(mrtos_queue_t *q, void *buf,
                             size_t item_size, size_t max_items)
{
    if (!q || !buf || item_size == 0 || max_items == 0) return MRTOS_ERR_INVALID_PARAM;
    q->buf = buf;
    q->item_size = item_size;
    q->max_items = max_items;
    q->head = q->tail = q->count = 0;
    q->send_wait = q->recv_wait = NULL;
    return MRTOS_OK;
}

size_t mrtos_queue_count(const mrtos_queue_t *q) { return q ? q->count : 0; }

static void queue_put(mrtos_queue_t *q, const void *item)
{
    memcpy((char *)q->buf + q->tail * q->item_size, item, q->item_size);
    q->tail = (q->tail + 1) % q->max_items;
    q->count++;
}

static void queue_get(mrtos_queue_t *q, void *item)
{
    memcpy(item, (char *)q->buf + q->head * q->item_size, q->item_size);
    q->head = (q->head + 1) % q->max_items;
    q->count--;
}

mrtos_err_t mrtos_queue_send(mrtos_queue_t *q, const void *item, uint32_t timeout)
{
    if (!q || !item) return MRTOS_ERR_INVALID_PARAM;
    for (;;) {
        uint32_t cs = mrtos_enter_critical();
        if (q->count < q->max_items) {
            queue_put(q, item);
            /* wake one blocked receiver */
            mrtos_tcb_t *w = q->recv_wait;
            if (w) {
                pop_waiter(&q->recv_wait);
                mrtos_exit_critical(cs);
                mrtos__wake(w);
            } else {
                mrtos_exit_critical(cs);
            }
            return MRTOS_OK;
        }
        mrtos_exit_critical(cs);
        mrtos_err_t err = mrtos__block_current(&q->send_wait, timeout);
        if (err != MRTOS_OK) return err;
    }
}

mrtos_err_t mrtos_queue_recv(mrtos_queue_t *q, void *item, uint32_t timeout)
{
    if (!q || !item) return MRTOS_ERR_INVALID_PARAM;
    for (;;) {
        uint32_t cs = mrtos_enter_critical();
        if (q->count > 0) {
            queue_get(q, item);
            mrtos_tcb_t *w = q->send_wait;
            if (w) {
                pop_waiter(&q->send_wait);
                mrtos_exit_critical(cs);
                mrtos__wake(w);
            } else {
                mrtos_exit_critical(cs);
            }
            return MRTOS_OK;
        }
        mrtos_exit_critical(cs);
        mrtos_err_t err = mrtos__block_current(&q->recv_wait, timeout);
        if (err != MRTOS_OK) return err;
    }
}

/* ------------------------------------------------------------------ */
/* Stream buffer (byte ring, SPSC)                                     */
/* ------------------------------------------------------------------ */
mrtos_err_t mrtos_stream_init(mrtos_stream_t *s, void *buf, size_t size)
{
    if (!s || !buf || size == 0) return MRTOS_ERR_INVALID_PARAM;
    s->buf = (uint8_t *)buf;
    s->size = size;
    s->head = s->tail = s->count = 0;
    s->send_wait = s->recv_wait = NULL;
    return MRTOS_OK;
}

size_t mrtos_stream_count(const mrtos_stream_t *s) { return s ? s->count : 0; }

mrtos_err_t mrtos_stream_write(mrtos_stream_t *s, const void *data,
                               size_t len, uint32_t timeout)
{
    if (!s || !data) return MRTOS_ERR_INVALID_PARAM;
    size_t done = 0;
    const uint8_t *p = (const uint8_t *)data;
    while (done < len) {
        uint32_t cs = mrtos_enter_critical();
        size_t wrote = 0;
        if (s->count < s->size) {
            while (done + wrote < len && s->count + wrote < s->size) {
                s->buf[s->tail] = p[done + wrote];
                s->tail = (s->tail + 1) % s->size;
                wrote++;
            }
            s->count += wrote;
            done += wrote;
            mrtos_tcb_t *w = s->recv_wait;
            if (w) {
                pop_waiter(&s->recv_wait);
                mrtos_exit_critical(cs);
                mrtos__wake(w);
            } else {
                mrtos_exit_critical(cs);
            }
            if (done == len) return MRTOS_OK;
            continue;
        }
        mrtos_exit_critical(cs);
        mrtos_err_t err = mrtos__block_current(&s->send_wait, timeout);
        if (err != MRTOS_OK) return err;
    }
    return MRTOS_OK;
}

mrtos_err_t mrtos_stream_read(mrtos_stream_t *s, void *data,
                              size_t len, uint32_t timeout)
{
    if (!s || !data) return MRTOS_ERR_INVALID_PARAM;
    size_t done = 0;
    uint8_t *p = (uint8_t *)data;
    while (done < len) {
        uint32_t cs = mrtos_enter_critical();
        if (s->count > 0) {
            size_t got = 0;
            while (done + got < len && s->count - got > 0) {
                p[done + got] = s->buf[s->head];
                s->head = (s->head + 1) % s->size;
                got++;
            }
            s->count -= got;
            done += got;
            mrtos_tcb_t *w = s->send_wait;
            if (w) {
                pop_waiter(&s->send_wait);
                mrtos_exit_critical(cs);
                mrtos__wake(w);
            } else {
                mrtos_exit_critical(cs);
            }
            if (done == len) return MRTOS_OK;
            continue;
        }
        mrtos_exit_critical(cs);
        mrtos_err_t err = mrtos__block_current(&s->recv_wait, timeout);
        if (err != MRTOS_OK) return err;
    }
    return MRTOS_OK;
}

/* ------------------------------------------------------------------ */
/* Work queue                                                          */
/* ------------------------------------------------------------------ */
mrtos_err_t mrtos_workq_init(mrtos_workq_t *w)
{
    if (!w) return MRTOS_ERR_INVALID_PARAM;
    memset(w->buf, 0, sizeof(w->buf));
    w->head = w->tail = w->count = 0;
    w->send_wait = w->work_wait = NULL;
    return MRTOS_OK;
}

mrtos_err_t mrtos_workq_submit(mrtos_workq_t *w, mrtos_work_fn_t fn,
                               void *arg, uint32_t timeout)
{
    if (!w || !fn) return MRTOS_ERR_INVALID_PARAM;
    for (;;) {
        uint32_t cs = mrtos_enter_critical();
        if (w->count < MRTOS_WORK_QUEUE_DEPTH) {
            w->buf[w->tail].fn  = fn;
            w->buf[w->tail].arg = arg;
            w->tail = (w->tail + 1) % MRTOS_WORK_QUEUE_DEPTH;
            w->count++;
            mrtos_tcb_t *wk = w->work_wait;
            if (wk) {
                pop_waiter(&w->work_wait);
                mrtos_exit_critical(cs);
                mrtos__wake(wk);
            } else {
                mrtos_exit_critical(cs);
            }
            return MRTOS_OK;
        }
        mrtos_exit_critical(cs);
        mrtos_err_t err = mrtos__block_current(&w->send_wait, timeout);
        if (err != MRTOS_OK) return err;
    }
}

mrtos_err_t mrtos_workq_process(mrtos_workq_t *w, uint32_t timeout)
{
    if (!w) return MRTOS_ERR_INVALID_PARAM;
    for (;;) {
        uint32_t cs = mrtos_enter_critical();
        if (w->count > 0) {
            mrtos_work_item_t item = w->buf[w->head];
            w->head = (w->head + 1) % MRTOS_WORK_QUEUE_DEPTH;
            w->count--;
            mrtos_tcb_t *sw = w->send_wait;
            if (sw) {
                pop_waiter(&w->send_wait);
                mrtos_exit_critical(cs);
                mrtos__wake(sw);
            } else {
                mrtos_exit_critical(cs);
            }
            item.fn(item.arg);
            return MRTOS_OK;
        }
        mrtos_exit_critical(cs);
        mrtos_err_t err = mrtos__block_current(&w->work_wait, timeout);
        if (err != MRTOS_OK) return err;
    }
}
