/*
 * Micro-RTOS — ultra-lightweight deterministic real-time kernel
 *
 * Derived from TinyOS (https://github.com/cmc-labo/tinyos-rtos, MIT).
 * Shrunk to the core kernel and extended with task notifications,
 * a work queue, a stream buffer, runtime hooks, scalable kernel
 * profiles and fully static memory.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef MICRO_RTOS_H
#define MICRO_RTOS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define MRTOS_VERSION_MAJOR 1
#define MRTOS_VERSION_MINOR 0
#define MRTOS_VERSION_PATCH 0

/* ------------------------------------------------------------------ */
/* Kernel profiles: scale the kernel to tiny MCUs or 32-bit parts      */
/* ------------------------------------------------------------------ */
#if !defined(MRTOS_PROFILE_TINY) && !defined(MRTOS_PROFILE_STD)
#define MRTOS_PROFILE_STD 1
#endif

#ifdef MRTOS_PROFILE_TINY
#define MRTOS_MAX_TASKS         4
#define MRTOS_MAX_PRIORITIES    4
#define MRTOS_STACK_WORDS       96      /* 384 B on 32-bit CPUs          */
#define MRTOS_TICK_RATE_HZ      100
#define MRTOS_WORK_QUEUE_DEPTH  4
#define MRTOS_STREAM_SIZE       64
#else /* MRTOS_PROFILE_STD */
#define MRTOS_MAX_TASKS         8
#define MRTOS_MAX_PRIORITIES    8
#define MRTOS_STACK_WORDS       192     /* 768 B on 32-bit CPUs          */
#define MRTOS_TICK_RATE_HZ      1000
#define MRTOS_WORK_QUEUE_DEPTH  8
#define MRTOS_STREAM_SIZE       128
#endif

#define MRTOS_NAME_LEN          12
#define MRTOS_WAIT_FOREVER      0u      /* block indefinitely            */

/* Task priorities: 0 = highest */
typedef uint8_t mrtos_prio_t;
#define MRTOS_PRIO_HIGH         0
#define MRTOS_PRIO_NORMAL       ((MRTOS_MAX_PRIORITIES) / 2)
#define MRTOS_PRIO_IDLE         ((MRTOS_MAX_PRIORITIES) - 1)

/* Task states */
typedef enum {
    MRTOS_TASK_READY = 0,
    MRTOS_TASK_RUNNING,
    MRTOS_TASK_BLOCKED,
    MRTOS_TASK_SUSPENDED,
    MRTOS_TASK_TERMINATED
} mrtos_task_state_t;

/* Return codes */
typedef enum {
    MRTOS_OK                    = 0,
    MRTOS_ERR_GENERIC           = -1,
    MRTOS_ERR_NO_MEMORY         = -2,
    MRTOS_ERR_INVALID_PARAM     = -3,
    MRTOS_ERR_TIMEOUT           = -4,
    MRTOS_ERR_NO_RESOURCE       = -5,
    MRTOS_ERR_NOT_INITIALIZED   = -6,
    MRTOS_ERR_BUSY              = -7
} mrtos_err_t;

/* ------------------------------------------------------------------ */
/* Task control block (all statically allocated)                       */
/* ------------------------------------------------------------------ */
typedef struct mrtos_tcb {
    void        *ctx;                       /* port-specific saved context   */
    uint32_t     stack[MRTOS_STACK_WORDS] __attribute__((aligned(16))); /* private stack */
    volatile mrtos_task_state_t state;
    mrtos_prio_t priority;
    mrtos_prio_t base_priority;             /* restored after PI boost       */
    char         name[MRTOS_NAME_LEN];
    void       (*entry)(void *);
    void        *param;

    /* deferred wake-up: single global delay list                     */
    uint32_t          wake_tick;            /* absolute tick at expiry       */
    bool              timed_out;            /* set when the wait timed out   */
    struct mrtos_tcb **wait_list;           /* list this task is parked on   */
    struct mrtos_tcb *delay_next;           /* delay-list link               */

    /* wait-state payloads used by sync primitives                    */
    uint32_t event_mask;                    /* event group: bits awaited     */
    uint8_t  event_opts;                    /* event group: options          */
    uint32_t event_result;                  /* event group: bits received    */

    /* direct-to-task notifications (single pending slot)             */
    volatile uint32_t notif_value;
    volatile bool     notif_pending;

    /* statistics                                                     */
    uint32_t switches;                      /* times this task was dispatched*/
    struct mrtos_tcb *next;                 /* wait-list / ready-list link   */
} mrtos_tcb_t;

/* ------------------------------------------------------------------ */
/* Synchronization primitives                                          */
/* ------------------------------------------------------------------ */
typedef struct {
    volatile bool   locked;
    mrtos_tcb_t    *owner;
    mrtos_tcb_t    *wait_list;              /* priority-sorted               */
} mrtos_mutex_t;

typedef struct {
    volatile int32_t count;
    mrtos_tcb_t     *wait_list;
} mrtos_sem_t;

typedef struct {
    volatile uint32_t bits;
    mrtos_tcb_t      *wait_list;
} mrtos_event_t;

#define MRTOS_EVENT_ALL          0x01
#define MRTOS_EVENT_ANY          0x02
#define MRTOS_EVENT_CLEAR_ON_EXIT 0x04

typedef struct {
    mrtos_tcb_t *wait_list;
} mrtos_cond_t;

/* ------------------------------------------------------------------ */
/* Message queue (fixed-size items, static buffer supplied by caller)  */
/* ------------------------------------------------------------------ */
typedef struct {
    void   *buf;
    size_t  item_size, max_items;
    size_t  head, tail, count;
    mrtos_tcb_t *send_wait, *recv_wait;
} mrtos_queue_t;

/* ------------------------------------------------------------------ */
/* Stream buffer (byte-oriented, single-producer single-consumer)      */
/* ------------------------------------------------------------------ */
typedef struct {
    uint8_t *buf;
    size_t   size, head, tail, count;
    mrtos_tcb_t *send_wait, *recv_wait;
} mrtos_stream_t;

/* ------------------------------------------------------------------ */
/* Work queue (deferred execution: ISR/producer submits, worker runs)  */
/* ------------------------------------------------------------------ */
typedef void (*mrtos_work_fn_t)(void *arg);
typedef struct {
    mrtos_work_fn_t fn;
    void *arg;
} mrtos_work_item_t;

typedef struct {
    mrtos_work_item_t buf[MRTOS_WORK_QUEUE_DEPTH];
    volatile size_t   head, tail, count;
    mrtos_tcb_t      *send_wait, *work_wait;
} mrtos_workq_t;

/* ------------------------------------------------------------------ */
/* Software timer                                                      */
/* ------------------------------------------------------------------ */
typedef enum { MRTOS_TIMER_ONE_SHOT = 0, MRTOS_TIMER_AUTO_RELOAD = 1 } mrtos_timer_type_t;
typedef void (*mrtos_timer_cb_t)(void *arg);

typedef struct mrtos_timer {
    const char       *name;
    mrtos_timer_type_t type;
    uint32_t          period;               /* ticks                         */
    uint32_t          expiry;               /* absolute tick                 */
    bool              active;
    mrtos_timer_cb_t  cb;
    void             *arg;
    struct mrtos_timer *next;
} mrtos_timer_t;

/* ------------------------------------------------------------------ */
/* Runtime hooks (weak: override in application code)                  */
/* ------------------------------------------------------------------ */
void mrtos_hook_idle(void);                 /* called by the idle task       */
void mrtos_hook_tick(void);                 /* called on every tick          */
void mrtos_hook_dispatch(mrtos_tcb_t *t);   /* called before each dispatch   */

/* ------------------------------------------------------------------ */
/* Core kernel API                                                     */
/* ------------------------------------------------------------------ */
void     mrtos_init(void);
void     mrtos_start(void) __attribute__((noreturn));
mrtos_err_t mrtos_task_create(mrtos_tcb_t *task, const char *name,
                              void (*entry)(void *), void *param,
                              mrtos_prio_t priority);
void     mrtos_task_exit(void) __attribute__((noreturn));
void     mrtos_task_delay(uint32_t ticks);
void     mrtos_task_delay_ms(uint32_t ms);
void     mrtos_task_yield(void);
void     mrtos_task_suspend(mrtos_tcb_t *task);
void     mrtos_task_resume(mrtos_tcb_t *task);
mrtos_tcb_t *mrtos_task_current(void);
mrtos_prio_t mrtos_task_priority(mrtos_tcb_t *task);
uint32_t mrtos_tick_count(void);
uint32_t mrtos_uptime_ms(void);

/* Direct-to-task notifications */
mrtos_err_t mrtos_notify(mrtos_tcb_t *task, uint32_t value);
mrtos_err_t mrtos_notify_wait(uint32_t timeout, uint32_t *value_out);
mrtos_err_t mrtos_notify_clear(void);

/* Synchronization */
void        mrtos_mutex_init(mrtos_mutex_t *m);
mrtos_err_t mrtos_mutex_lock(mrtos_mutex_t *m, uint32_t timeout);
mrtos_err_t mrtos_mutex_unlock(mrtos_mutex_t *m);
void        mrtos_sem_init(mrtos_sem_t *s, int32_t initial);
mrtos_err_t mrtos_sem_wait(mrtos_sem_t *s, uint32_t timeout);
mrtos_err_t mrtos_sem_post(mrtos_sem_t *s);
void        mrtos_event_init(mrtos_event_t *e);
mrtos_err_t mrtos_event_set(mrtos_event_t *e, uint32_t bits);
mrtos_err_t mrtos_event_clear(mrtos_event_t *e, uint32_t bits);
mrtos_err_t mrtos_event_wait(mrtos_event_t *e, uint32_t bits, uint8_t opts,
                             uint32_t *received, uint32_t timeout);
void        mrtos_cond_init(mrtos_cond_t *c);
mrtos_err_t mrtos_cond_wait(mrtos_cond_t *c, mrtos_mutex_t *m, uint32_t timeout);
mrtos_err_t mrtos_cond_signal(mrtos_cond_t *c);
mrtos_err_t mrtos_cond_broadcast(mrtos_cond_t *c);

/* Message queue */
mrtos_err_t mrtos_queue_init(mrtos_queue_t *q, void *buf,
                             size_t item_size, size_t max_items);
mrtos_err_t mrtos_queue_send(mrtos_queue_t *q, const void *item, uint32_t timeout);
mrtos_err_t mrtos_queue_recv(mrtos_queue_t *q, void *item, uint32_t timeout);
size_t      mrtos_queue_count(const mrtos_queue_t *q);

/* Stream buffer (SPSC) */
mrtos_err_t mrtos_stream_init(mrtos_stream_t *s, void *buf, size_t size);
mrtos_err_t mrtos_stream_write(mrtos_stream_t *s, const void *data,
                               size_t len, uint32_t timeout);
mrtos_err_t mrtos_stream_read(mrtos_stream_t *s, void *data,
                              size_t len, uint32_t timeout);
size_t      mrtos_stream_count(const mrtos_stream_t *s);

/* Work queue */
mrtos_err_t mrtos_workq_init(mrtos_workq_t *w);
mrtos_err_t mrtos_workq_submit(mrtos_workq_t *w, mrtos_work_fn_t fn,
                               void *arg, uint32_t timeout);
mrtos_err_t mrtos_workq_process(mrtos_workq_t *w, uint32_t timeout);

/* Software timers */
mrtos_err_t mrtos_timer_create(mrtos_timer_t *t, const char *name,
                               mrtos_timer_type_t type, uint32_t period_ms,
                               mrtos_timer_cb_t cb, void *arg);
mrtos_err_t mrtos_timer_start(mrtos_timer_t *t);
mrtos_err_t mrtos_timer_stop(mrtos_timer_t *t);

/* Diagnostics */
typedef struct {
    uint32_t tasks;                 /* created tasks                     */
    uint32_t switches;              /* total context switches            */
    uint32_t ticks;                 /* total ticks                       */
    uint32_t idle_ticks;            /* ticks spent in idle               */
} mrtos_stats_t;
void mrtos_get_stats(mrtos_stats_t *out);

/* Critical sections (port-level: mask the tick source) */
uint32_t mrtos_enter_critical(void);
void     mrtos_exit_critical(uint32_t state);

#endif /* MICRO_RTOS_H */
