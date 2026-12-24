/*
 * Micro-RTOS — ultra-lightweight deterministic real-time kernel
 *
 * Derived from TinyOS (https://github.com/cmc-labo/tinyos-rtos, MIT).
 * Shrunk to the core kernel and extended with task notifications,
 * a work queue, a stream buffer, runtime hooks, scalable kernel
 * profiles, fully static memory, tickless idle and heap diagnostics.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef MICRO_RTOS_H
#define MICRO_RTOS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <setjmp.h>

#define MRTOS_VERSION_MAJOR 1
#define MRTOS_VERSION_MINOR 3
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

#include "mrtos_config.h"       /* HW profile, optimization, assertions */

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
    uint32_t runtime_ticks;                 /* ticks spent holding the CPU   */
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

/* Stack guard: every task stack is filled with MRTOS_STACK_FILL_WORD at
 * creation and carries MRTOS_STACK_CANARY_WORD as the bottom overflow
 * sentinel. The watermark counts never-touched bytes; the canary flags a
 * stack that grew past its end. On the POSIX simulator the port reports
 * the real host-stack usage; on reference ports the TCB stack is measured. */
#define MRTOS_STACK_FILL_WORD    0xA5A5A5A5u   /* untouched stack memory       */
#define MRTOS_STACK_CANARY_WORD  0xC0DECAFEu   /* bottom overflow sentinel     */

size_t   mrtos_task_stack_size(mrtos_tcb_t *task);       /* total stack bytes       */
size_t   mrtos_task_stack_free(mrtos_tcb_t *task);       /* high-water free bytes   */
bool     mrtos_task_stack_overflowed(mrtos_tcb_t *task); /* canary clobbered?       */
uint32_t mrtos_task_runtime_ticks(mrtos_tcb_t *task);    /* CPU time held (ticks)   */
void     mrtos_task_dump(void);                          /* ps-style task report    */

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
#if MRTOS_TIMING_JITTER_STATS
    uint32_t jitter_max;            /* worst wake-up lateness in ticks   */
    uint32_t jitter_events;         /* timed wake-ups measured           */
#endif
} mrtos_stats_t;
void mrtos_get_stats(mrtos_stats_t *out);

/* ------------------------------------------------------------------ */
/* Power management: tickless idle                                     */
/* ------------------------------------------------------------------ */
/* In the RUN mode (default) the periodic tick runs exactly as before.
 * In LIGHT/DEEP the idle task stops the tick source and sleeps until
 * the next timed event (delayed task, blocking timeout or software
 * timer), crediting the slept ticks on wake via port_sleep_ticks()
 * (see src/port/port.h). LIGHT caps the sleep window for fast average
 * wake-up latency; DEEP sleeps up to the next deadline or
 * MRTOS_TICKLESS_MAX_SLEEP. Ports that cannot stop their tick source
 * return 0 from port_sleep_ticks() and no suppression happens. */
typedef enum {
    MRTOS_POWER_RUN  = 0,           /* periodic tick, no tickless sleep  */
    MRTOS_POWER_LIGHT,              /* tickless, window <= LIGHT_MAX     */
    MRTOS_POWER_DEEP                /* tickless, up to next deadline     */
} mrtos_power_mode_t;

typedef struct {
    uint32_t sleep_events;          /* tickless windows taken            */
    uint32_t sleep_ticks;           /* ticks credited through sleep      */
    uint32_t sleep_max;             /* longest single window (ticks)     */
} mrtos_power_stats_t;

mrtos_err_t        mrtos_power_set_mode(mrtos_power_mode_t mode);
mrtos_power_mode_t mrtos_power_get_mode(void);
void               mrtos_power_stats(mrtos_power_stats_t *out);

/* ------------------------------------------------------------------ */
/* Execution trace recorder (opt-in: -DMRTOS_ENABLE_TRACE=1)           */
/* ------------------------------------------------------------------ */
/* Records the scheduler events (create/dispatch/block/wake/timeout/exit)
 * in a static ring with tick stamps — a flight recorder for "what was
 * the kernel doing right before the fault?". Compiled out unless the
 * MRTOS_ENABLE_TRACE build flag is set: disabled builds carry zero RAM
 * and zero CPU cost (the trace points become no-ops), and the API
 * below reports an empty trace. mrtos_trace_dump() prints the ring
 * oldest-first through mrtos_dbg_print(); records reference the task
 * TCBs, so dump resolves the task names. */
typedef enum {
    MRTOS_TRACE_CREATE   = 0,       /* task created & readied            */
    MRTOS_TRACE_DISPATCH = 1,       /* task given the CPU                */
    MRTOS_TRACE_BLOCK    = 2,       /* task blocked (wait/delay)         */
    MRTOS_TRACE_WAKE     = 3,       /* task readied by a wake-up         */
    MRTOS_TRACE_TIMEOUT  = 4,       /* task readied by wait timeout      */
    MRTOS_TRACE_EXIT     = 5        /* task terminated                   */
} mrtos_trace_event_t;

void     mrtos_trace_dump(void);        /* print the ring, oldest first  */
void     mrtos_trace_reset(void);       /* clear the ring + counters     */
uint32_t mrtos_trace_count(void);       /* records currently stored      */
uint32_t mrtos_trace_dropped(void);     /* records lost to ring overrun  */
uint32_t mrtos_trace_total(void);       /* records ever written          */

/* ------------------------------------------------------------------ */
/* Compile-time optimization knobs                                     */
/* ------------------------------------------------------------------ */
/* Report the build configuration the kernel was compiled with. */
const char *mrtos_build_info(void);

/* ------------------------------------------------------------------ */
/* Fault handling: try/catch-style error unwinding (setjmp based)      */
/* ------------------------------------------------------------------ */
/* Usage:
 *     MRTOS_TRY {
 *         ... code that may mrtos_throw() or fail ...
 *     } MRTOS_CATCH (_mrtos_err) {
 *         ... recovery: the catch variable holds the thrown code ...
 *     } MRTOS_ENDTRY;
 * Frames live in a static per-kernel pool: no heap is used. A throw
 * from any function called inside the TRY block unwinds here; the
 * thrown frame is popped by mrtos_throw() itself, so rethrowing from
 * the CATCH block propagates to the enclosing handler. Do not leave
 * the TRY block via return/break on the success path (the frame would
 * leak until the task exits). */
jmp_buf *mrtos_try_begin(void);             /* push a frame, returns its buf */
void     mrtos_try_end(void);               /* pop one frame (done by macro) */
void     mrtos_throw(mrtos_err_t err) __attribute__((noreturn));
mrtos_err_t mrtos_last_error(void);         /* last thrown (uncaught) code   */

#define MRTOS_TRY        \
    do { mrtos_err_t _mrtos_err = (mrtos_err_t)setjmp(*mrtos_try_begin()); \
         if (_mrtos_err == MRTOS_OK) {
#define MRTOS_CATCH(errvar) \
         } else { mrtos_err_t (errvar) = _mrtos_err; {
#define MRTOS_ENDTRY \
         } } if (_mrtos_err == MRTOS_OK) mrtos_try_end(); } while (0)

/* Assert a condition inside a TRY block: throws on failure. */
#define MRTOS_VERIFY(expr) \
    do { if (MRTOS_UNLIKELY(!(expr))) mrtos_throw(MRTOS_ERR_GENERIC); } while (0)

/* Fault statistics / uncaught-fault hook (runtime-installable pointer). */
void mrtos_get_fault_stats(uint32_t *throws, uint32_t *catches);
extern void (*mrtos_hook_uncaught)(mrtos_err_t err);

/* ------------------------------------------------------------------ */
/* Static heap + memory dumper (leak detection, defragmentation)       */
/* ------------------------------------------------------------------ */
mrtos_err_t mrtos_mem_init(void);
void       *mrtos_mem_alloc(size_t size);
void       *mrtos_mem_calloc(size_t n, size_t size);
mrtos_err_t mrtos_mem_free(void *p);        /* returns MRTOS_ERR_INVALID_PARAM for foreign ptrs */
void        mrtos_mem_defrag(void);         /* merge adjacent free blocks      */
size_t      mrtos_mem_used_bytes(void);
size_t      mrtos_mem_free_bytes(void);
uint32_t    mrtos_mem_leak_count(void);     /* blocks allocated but never freed */
void        mrtos_mem_dump(void);           /* human-readable memory report    */

/* Heap integrity checker: walks the whole pool and verifies every block
 * header (magic, bounds, exact total size), the coalescing invariant
 * (no two adjacent free blocks) and the accounting cross-check (used
 * bytes and outstanding allocations must match the counters). Detects
 * payload overruns that clobbered the next header. out may be NULL. */
typedef struct {
    uint32_t errors;                /* problems found (0 = healthy)      */
    uint32_t blocks_used, blocks_free;
    size_t   bytes_used, bytes_free;
    size_t   first_bad_offset;      /* offset of first corrupt header    */
} mrtos_mem_health_t;

bool mrtos_mem_check(mrtos_mem_health_t *out);   /* false = damaged   */

/* Diagnostics output hook (weak: defaults to printf on the POSIX port).
 * Override on bare metal to route to UART / RTT / ITM. */
void mrtos_dbg_print(const char *fmt, ...) __attribute__((format(printf,1,2)));

/* ------------------------------------------------------------------ */
/* Fixed-block memory pool — deterministic O(1) allocation             */
/* ------------------------------------------------------------------ */
/* Allocates fixed-size blocks from a caller-owned static buffer in O(1).
 * The free list is intrusive (zero RAM overhead beyond the buffer) and
 * mrtos_pool_free() validates ownership: foreign pointers, misaligned
 * addresses and double-frees are rejected. ISR-safe via kernel critical
 * sections; min_free exposes the worst-case pool pressure. Ideal for
 * fixed-size ISR messages, packet buffers and driver buffers. */
typedef struct {
    uint8_t *base;                  /* first block                        */
    size_t   block_size;            /* rounded up to word alignment       */
    uint32_t block_count;
    uint32_t free_count;
    uint32_t min_free;              /* high-water pressure mark           */
    void    *free_head;             /* intrusive free list                */
    bool     ready;
} mrtos_pool_t;

mrtos_err_t mrtos_pool_init(mrtos_pool_t *p, void *buf,
                            size_t buf_size, size_t block_size);
void       *mrtos_pool_alloc(mrtos_pool_t *p);          /* NULL when empty  */
mrtos_err_t mrtos_pool_free(mrtos_pool_t *p, void *blk);
size_t      mrtos_pool_count(const mrtos_pool_t *p);    /* free blocks      */
uint32_t    mrtos_pool_min_free(const mrtos_pool_t *p); /* worst-case free  */

/* ------------------------------------------------------------------ */
/* Deferred ring logger — crash-safe, never blocks the critical path   */
/* ------------------------------------------------------------------ */
/* Records are formatted into a caller-owned static ring buffer and
 * printed only by mrtos_log_dump() (on fault or on demand), so logging
 * never stalls a UART in the hot path. Level filter drops low-severity
 * records at record time; a full ring wraps and counts dropped records.
 * Records carry a tick stamp (mrtos_log_ts) for post-mortem timing.
 * ISR-safe, zero heap. */
typedef enum {
    MRTOS_LOG_DEBUG = 0,
    MRTOS_LOG_INFO  = 1,
    MRTOS_LOG_WARN  = 2,
    MRTOS_LOG_ERROR = 3
} mrtos_log_level_t;

mrtos_err_t mrtos_log_init(void *buf, size_t size);   /* size >= 128 B    */
void        mrtos_log_set_level(mrtos_log_level_t lvl);
void        mrtos_log(mrtos_log_level_t lvl, const char *fmt, ...)
            __attribute__((format(printf, 2, 3)));
void        mrtos_log_ts(mrtos_log_level_t lvl, const char *fmt, ...)
            __attribute__((format(printf, 2, 3)));    /* tick-stamped     */
uint32_t    mrtos_log_count(void);      /* records currently stored        */
uint32_t    mrtos_log_dropped(void);    /* records lost on wrap            */
uint32_t    mrtos_log_total(void);      /* records ever written            */
void        mrtos_log_dump(void);       /* print the ring, oldest first    */

/* ------------------------------------------------------------------ */
/* Service manager — efficient lifecycle management for task services  */
/* ------------------------------------------------------------------ */
/* A "service" is a named long-running task with a health contract: the
 * task periodically calls mrtos_svc_heartbeat(), and a health check
 * detects stalled services, marks them FAULTED and (optionally, with
 * MRTOS_SVC_F_AUTO_RESTART) restarts them. Zero heap usage: the caller
 * owns the static TCB and the registry is a static slot list. */
typedef enum {
    MRTOS_SVC_STOPPED = 0,
    MRTOS_SVC_RUNNING,
    MRTOS_SVC_FAULTED
} mrtos_svc_state_t;

typedef struct mrtos_service {
    const char         *name;
    mrtos_tcb_t        *task;               /* caller-owned static TCB     */
    void             (*entry)(void *);
    void               *arg;
    mrtos_prio_t        prio;
    volatile mrtos_svc_state_t state;
    volatile uint32_t   last_beat;          /* tick of last heartbeat      */
    uint32_t            beat_timeout;       /* ticks; 0 = no watchdog      */
    uint8_t             flags;              /* MRTOS_SVC_F_*               */
    uint8_t             restarts;           /* auto-restart count          */
    bool                has_task;           /* TCB already created once    */
} mrtos_svc_t;

mrtos_err_t mrtos_svc_register(mrtos_svc_t *s, const char *name,
                               mrtos_tcb_t *tcb, void (*entry)(void *),
                               void *arg, mrtos_prio_t prio,
                               uint32_t beat_timeout, uint8_t flags);
mrtos_err_t mrtos_svc_start(mrtos_svc_t *s);
mrtos_err_t mrtos_svc_stop(mrtos_svc_t *s);
mrtos_err_t mrtos_svc_restart(mrtos_svc_t *s);
void        mrtos_svc_heartbeat(mrtos_svc_t *s);    /* call from the task */
mrtos_svc_state_t mrtos_svc_state(const mrtos_svc_t *s);
uint32_t    mrtos_svc_check_health(void);   /* scan registry; returns # of
                                             * faulted (or restarted) svcs */
uint32_t    mrtos_svc_count_running(void);
void        mrtos_svc_dump(void);           /* full registry report       */

/* ------------------------------------------------------------------ */
/* Watchdog channels — deadline monitor for tasks, drivers and ISRs    */
/* ------------------------------------------------------------------ */
/* A watchdog channel is a named deadline contract: the owner kicks it
 * periodically with mrtos_wdt_kick() (ISR-safe) and a health scan
 * (mrtos_wdt_check(), from a monitor task or the tick hook) detects
 * any channel that has not been kicked within its window. On expiry
 * the channel's callback runs (MRTOS_WDT_F_RESET) — feed a hardware
 * watchdog, log, restart the offending worker — and the channel is
 * re-armed; MRTOS_WDT_F_ONESHOT instead disables it after the first
 * expiry. Complementary to the service manager (which manages tasks):
 * channels can guard ISRs, driver queues and code paths without a TCB.
 * Zero heap: the caller owns the static mrtos_wdt_t. */
typedef struct mrtos_wdt mrtos_wdt_t;
typedef void (*mrtos_wdt_fn_t)(mrtos_wdt_t *w, void *arg);

#define MRTOS_WDT_F_RESET    0x01    /* invoke cb on expiry              */
#define MRTOS_WDT_F_ONESHOT  0x02    /* disable after the first expiry   */

struct mrtos_wdt {
    const char       *name;
    uint32_t          window;           /* ticks allowed between kicks  */
    volatile uint32_t last_kick;        /* tick of the last kick        */
    uint32_t          expiries;         /* expiries detected so far     */
    uint8_t           flags;            /* MRTOS_WDT_F_*                */
    bool              registered;
    mrtos_wdt_fn_t    cb;               /* expiry callback (may be NULL)*/
    void             *arg;
    struct mrtos_wdt *next;             /* registry link (intrusive)    */
};

mrtos_err_t mrtos_wdt_register(mrtos_wdt_t *w, const char *name,
                               uint32_t window, uint8_t flags,
                               mrtos_wdt_fn_t cb, void *arg);
mrtos_err_t mrtos_wdt_unregister(mrtos_wdt_t *w);
mrtos_err_t mrtos_wdt_kick(mrtos_wdt_t *w);     /* ISR-safe              */
uint32_t    mrtos_wdt_remaining(const mrtos_wdt_t *w);  /* ticks to expiry   */
uint32_t    mrtos_wdt_check(void);  /* scan registry; returns # expired   */
uint32_t    mrtos_wdt_count(void);  /* registered channels                */
void        mrtos_wdt_dump(void);   /* full channel report                */

/* Critical sections (port-level: mask the tick source) */
uint32_t mrtos_enter_critical(void);
void     mrtos_exit_critical(uint32_t state);

/* ------------------------------------------------------------------ */
/* Inter-device communication bus (ESP-NOW-style) — OFF by default     */
/* ------------------------------------------------------------------ */
/* Types are always declared so applications compile against them;
 * the implementation is compiled out unless -DMRTOS_ENABLE_NETBUS=1,
 * in which case the API returns MRTOS_ERR_NOT_INITIALIZED. */
#define MRTOS_BUS_BROADCAST     0xFFu   /* dst = every device           */
#define MRTOS_BUS_MAX_FRAME     (6 + MRTOS_BUS_MAX_PAYLOAD)

typedef struct mrtos_bus_frame {
    uint8_t dst;                    /* node id or MRTOS_BUS_BROADCAST     */
    uint8_t src;                    /* sender node id                     */
    uint8_t type;                   /* application-defined message type   */
    uint8_t seq;                    /* sender sequence counter (wraps)    */
    uint8_t len;                    /* payload bytes (0..MAX_PAYLOAD)     */
    uint8_t crc;                    /* CRC-8 over all preceding fields    */
    uint8_t payload[MRTOS_BUS_MAX_PAYLOAD];
} mrtos_bus_frame_t;

/* Transport link: the app provides the send primitive (UART/SPI/ESPNOW/
 * socket) and feeds received bytes to mrtos_bus_rx_frame(). */
typedef struct {
    mrtos_err_t (*send)(const uint8_t *raw, size_t len, void *ctx);
    void *ctx;
} mrtos_bus_link_t;

typedef void (*mrtos_bus_rx_fn)(const mrtos_bus_frame_t *frm, void *user);

typedef struct mrtos_bus_node {
    uint8_t      node_id;
    const char  *name;                  /* optional peer label           */
    uint32_t     last_seen;             /* tick of last frame from peer  */
    bool         alive;                 /* set on first contact          */
} mrtos_bus_node_t;

typedef struct mrtos_bus {
    uint8_t            node_id;         /* this device's id (0xFF resvd) */
    mrtos_bus_link_t   link;
    mrtos_bus_node_t   peers[MRTOS_BUS_MAX_NODES];
    struct { mrtos_bus_rx_fn fn; void *user; uint8_t type; } subs[MRTOS_BUS_MAX_SUBS];
    volatile uint32_t  tx_frames, rx_frames, rx_drops, crc_errors;
    volatile uint8_t   seq;
    bool               ready;
} mrtos_bus_t;

mrtos_err_t mrtos_bus_init(mrtos_bus_t *bus, uint8_t node_id,
                           const mrtos_bus_link_t *link);
mrtos_err_t mrtos_bus_subscribe(mrtos_bus_t *bus, uint8_t type,
                                mrtos_bus_rx_fn fn, void *user);
mrtos_err_t mrtos_bus_unsubscribe(mrtos_bus_t *bus, uint8_t type);
mrtos_err_t mrtos_bus_send(mrtos_bus_t *bus, uint8_t dst, uint8_t type,
                           const void *payload, uint8_t len);
/* Feed a raw frame received from the link; validates CRC and dispatches
 * to subscribers. Call from task context (not ISR) or defer via the
 * work queue. */
mrtos_err_t mrtos_bus_rx_frame(mrtos_bus_t *bus, const uint8_t *raw, size_t len);
mrtos_bus_node_t *mrtos_bus_peer(mrtos_bus_t *bus, uint8_t node_id);
uint32_t mrtos_bus_prune_peers(mrtos_bus_t *bus, uint32_t timeout_ticks);
void mrtos_bus_dump(mrtos_bus_t *bus);

/* ------------------------------------------------------------------ */
/* CRC utilities — tiny checksums for payloads, config blocks, frames  */
/* ------------------------------------------------------------------ */
/* mrtos_crc8() is the same CRC the netbus frames use (poly 0x07,
 * MSB-first, init 0x00); standard check value for "123456789" = 0xF4.
 * mrtos_crc16() is CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF);
 * check value for "123456789" = 0x29B1. Zero heap, zero tables. */
uint8_t  mrtos_crc8(const void *data, size_t len);
uint16_t mrtos_crc16(const void *data, size_t len);

#endif /* MICRO_RTOS_H */
