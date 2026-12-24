/*
 * Micro-RTOS automated test suite — runs on the POSIX simulator.
 * A runner task executes each scenario sequentially; every helper task
 * exits when done so its static slot is freed. The final reporter exits
 * the process with 0 (pass) or 1 (fail).
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "micro_rtos.h"

static int g_fail;
static mrtos_tcb_t tA, tB, tC, tD, tG;

static void check(int cond, const char *name)
{
    printf("  %s %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) g_fail++;
}

/* profile-relative priorities for the PI scenario */
#define PI_PRIO_HIGH  ((mrtos_prio_t)0)
#define PI_PRIO_LOW   ((mrtos_prio_t)(MRTOS_MAX_PRIORITIES - 2))

/* =================== scenario helpers (each task exits itself) ==== */

/* --- notifications --- */
static mrtos_tcb_t *g_notifier;
static volatile uint32_t g_got_notif;
static volatile mrtos_err_t g_notif_err;
static void notify_waiter_task(void *arg)
{
    (void)arg;
    uint32_t v = 0;
    g_notif_err = mrtos_notify_wait(500, &v);
    g_got_notif = v;
}
static void notifier_task(void *arg)
{
    (void)arg;
    mrtos_task_delay_ms(50);
    mrtos_notify(g_notifier, 0xBEEF);
}

/* --- events --- */
static mrtos_event_t evt;
static volatile uint32_t g_event_got;
static void event_waiter(void *arg)
{
    (void)arg;
    { uint32_t tmp; mrtos_event_wait(&evt, 0x3, MRTOS_EVENT_ALL, &tmp, MRTOS_WAIT_FOREVER); g_event_got = tmp; }
}
static void event_setter(void *arg)
{
    (void)arg;
    mrtos_task_delay_ms(30);
    mrtos_event_set(&evt, 0x1);
    mrtos_task_delay_ms(30);
    mrtos_event_set(&evt, 0x2);
}

/* --- stream buffer --- */
static mrtos_stream_t st;
static uint8_t stbuf[64];
static volatile char g_rx[24];
static void stream_tx(void *arg)
{
    (void)arg;
    mrtos_task_delay_ms(20);
    mrtos_stream_write(&st, "stream-data-1234", 16, MRTOS_WAIT_FOREVER);
}
static void stream_rx(void *arg)
{
    (void)arg;
    mrtos_stream_read(&st, (void *)g_rx, 16, MRTOS_WAIT_FOREVER);
}

/* --- work queue --- */
static mrtos_workq_t wq;
static volatile int g_work_count;
static void work_fn(void *arg) { (void)arg; g_work_count++; }
static void wq_worker(void *arg)
{
    (void)arg;
    mrtos_workq_process(&wq, MRTOS_WAIT_FOREVER);
    mrtos_workq_process(&wq, MRTOS_WAIT_FOREVER);
}
static void wq_submit(void *arg)
{
    (void)arg;
    mrtos_task_delay_ms(20);
    mrtos_workq_submit(&wq, work_fn, NULL, MRTOS_WAIT_FOREVER);
    mrtos_workq_submit(&wq, work_fn, NULL, MRTOS_WAIT_FOREVER);
}

/* --- message queue --- */
static mrtos_queue_t q;
static uint32_t qbuf[4];
static volatile uint32_t g_q_rx, g_q_sum;
static void q_producer(void *arg)
{
    (void)arg;
    for (uint32_t i = 1; i <= 4; i++)
        mrtos_queue_send(&q, &i, MRTOS_WAIT_FOREVER);
}
static void q_consumer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 4; i++) {
        uint32_t v;
        mrtos_queue_recv(&q, &v, MRTOS_WAIT_FOREVER);
        g_q_sum += v;
    }
    g_q_rx = 1;
}

/* --- mutex priority inheritance --- */
static mrtos_mutex_t pi_lock;
static mrtos_tcb_t *g_low;
static volatile mrtos_prio_t g_low_prio_boosted;   /* observed while boosted */
static volatile mrtos_prio_t g_low_prio_restored;  /* observed after unlock  */
static void pi_low_task(void *arg)
{
    (void)arg;
    mrtos_mutex_lock(&pi_lock, MRTOS_WAIT_FOREVER);
    mrtos_task_delay_ms(120);           /* hold the lock while high blocks */
    g_low_prio_boosted = mrtos_task_priority(g_low);
    mrtos_mutex_unlock(&pi_lock);
    g_low_prio_restored = mrtos_task_priority(g_low);
}
static void pi_high_task(void *arg)
{
    (void)arg;
    mrtos_mutex_lock(&pi_lock, MRTOS_WAIT_FOREVER);   /* boosts owner to 1 */
    mrtos_mutex_unlock(&pi_lock);
}

/* --- fault handling --- */
static volatile mrtos_err_t g_caught_err;
static volatile int g_catch_ran;
static mrtos_tcb_t *g_bad_task;
static volatile mrtos_err_t g_uncaught_err;

static void thrower_fn(void)                    /* throws from a callee */
{
    mrtos_throw(MRTOS_ERR_NO_RESOURCE);
}
static void bad_task(void *arg)
{
    (void)arg;
    g_bad_task = mrtos_task_current();
    mrtos_throw(MRTOS_ERR_BUSY);                /* uncaught: task must die */
    g_catch_ran = -1;                           /* must never run          */
}
static void uncaught_hook(mrtos_err_t err)
{
    g_uncaught_err = err;
}

/* --- memory dumper --- */
static volatile int g_mem_ok;
static void mem_task(void *arg)
{
    (void)arg;
    int ok = 1;
    size_t free0 = mrtos_mem_free_bytes();
    uint32_t leaks0 = mrtos_mem_leak_count();

    char *a = mrtos_mem_alloc(64);
    uint32_t *b = mrtos_mem_calloc(4, 4);
    ok &= (a != NULL && b != NULL);
    ok &= (b[0] == 0 && b[3] == 0);             /* calloc zeroed           */
    ok &= (mrtos_mem_leak_count() == leaks0 + 2);

    memset(a, 0x42, 64);
    ok &= (free0 - mrtos_mem_free_bytes() <= 128);   /* used some */

    mrtos_mem_free(a);
    mrtos_mem_free(b);
    ok &= (mrtos_mem_leak_count() == leaks0);
    ok &= (mrtos_mem_free_bytes() == free0);    /* memory reclaimed        */

    /* fragmentation: alloc/free/alloc pattern, then defrag */
    void *p1 = mrtos_mem_alloc(32);
    void *p2 = mrtos_mem_alloc(32);
    void *p3 = mrtos_mem_alloc(32);
    ok &= (p1 && p2 && p3);
    mrtos_mem_free(p2);                          /* hole in the middle     */
    mrtos_mem_defrag();                          /* merge free blocks      */
    void *p4 = mrtos_mem_alloc(96);              /* needs a merged region  */
    ok &= (p4 != NULL);
    mrtos_mem_free(p1); mrtos_mem_free(p3); mrtos_mem_free(p4);

    mrtos_err_t fe = mrtos_mem_free((char *)p1 + 1); /* foreign pointer    */
    ok &= (fe == MRTOS_ERR_INVALID_PARAM);
    g_mem_ok = ok;
}

/* --- service manager --- */
static mrtos_svc_t svcA, svcB;
static mrtos_sem_t stall_sem;
static void svc_beater(void *arg)
{
    mrtos_svc_t *self = (mrtos_svc_t *)arg;
    for (;;) {
        mrtos_svc_heartbeat(self);
        mrtos_task_delay_ms(20);
    }
}
static void svc_staller(void *arg)          /* beats once, then stalls */
{
    mrtos_svc_t *self = (mrtos_svc_t *)arg;
    mrtos_svc_heartbeat(self);
    mrtos_task_delay_ms(1000);              /* window is 100 ticks: fault */
}

/* --- inter-device communication bus (opt-in) --- */
#if MRTOS_ENABLE_NETBUS
static mrtos_bus_t busA, busB;
static char g_bus_rx[MRTOS_BUS_MAX_PAYLOAD + 1];
static volatile uint8_t g_bus_src, g_bus_bc;
static void bus_rx_cb(const mrtos_bus_frame_t *frm, void *user)
{
    (void)user;
    memcpy(g_bus_rx, frm->payload, frm->len);
    g_bus_rx[frm->len] = 0;
    g_bus_src = frm->src;
    if (frm->dst == MRTOS_BUS_BROADCAST) g_bus_bc = 1;
}
static mrtos_err_t link_a_send(const uint8_t *raw, size_t len, void *ctx)
{
    (void)ctx;
    return mrtos_bus_rx_frame(&busB, raw, len);   /* cross-wired links */
}
static mrtos_err_t link_b_send(const uint8_t *raw, size_t len, void *ctx)
{
    (void)ctx;
    return mrtos_bus_rx_frame(&busA, raw, len);
}
#endif

/* --- fixed-block memory pool --- */
static mrtos_pool_t tpool;
static uint8_t poolbuf[128];            /* 12 B blocks -> 8 x 16 B blocks */

/* --- deferred ring logger --- */
static uint8_t logbuf[512];             /* 4 x 128 B record slots         */

/* --- queue peek + flush: blocked sender wakes when consumer flushes --- */
static mrtos_queue_t qf, qf2;
static uint32_t qfbuf[4], qf2buf[2];
static volatile int g_flush_send_ok = -1;
static void flush_sender(void *arg)
{
    (void)arg;
    uint32_t val = 7;
    g_flush_send_ok = (mrtos_queue_send(&qf2, &val, 500) == MRTOS_OK);
}
static void flusher_task(void *arg)
{
    (void)arg;
    mrtos_task_delay_ms(30);            /* let the sender block on full  */
    mrtos_queue_flush(&qf2);
}

/* --- stream flush --- */
static mrtos_stream_t sf;
static uint8_t sfbuf[16];

/* --- scheduler trace: helper blocks once, then exits --- */
#if MRTOS_ENABLE_TRACE
static mrtos_sem_t trace_sem;
static void trace_helper(void *arg)
{
    (void)arg;
    mrtos_sem_wait(&trace_sem, 40);     /* BLOCK, then TIMEOUT, then exit */
}
#endif

/* --- diagnostics shell --- */
#if MRTOS_ENABLE_SHELL
static char shbuf[MRTOS_SHELL_MAX_LINE];
#endif

/* --- stack guard: deep recursion exercises the watermark --- */
static volatile size_t g_deep_free, g_deep_total;
static volatile int g_deep_over, g_deep_ok;
static void deep_recurse(int depth)
{
    volatile char pad[256];             /* force real stack reservation   */
    memset((void *)pad, depth, sizeof(pad));
    if (depth > 0) {
        deep_recurse(depth - 1);
        return;
    }
    g_deep_total = mrtos_task_stack_size(mrtos_task_current());
    g_deep_free  = mrtos_task_stack_free(mrtos_task_current());
    g_deep_over  = mrtos_task_stack_overflowed(mrtos_task_current());
    g_deep_ok = 1;
}
static void deep_task(void *arg)
{
    (void)arg;
    deep_recurse(24);                   /* ~6 KB of frames                */
}

/* =================== runner =================== */
static void runner_task(void *arg)
{
    (void)arg;
    uint32_t v;
    printf("--- notifications ---\n");
    mrtos_task_create(&tA, "nwait", notify_waiter_task, NULL, 2);
    g_notifier = &tA;
    mrtos_task_create(&tB, "notif", notifier_task, NULL, 2);
    mrtos_task_delay_ms(150);
    check(g_notif_err == MRTOS_OK, "notify_wait wakes with value");
    check(g_got_notif == 0xBEEF, "notification payload");

    printf("--- timeout ---\n");
    mrtos_sem_t s;
    mrtos_sem_init(&s, 0);
    v = (mrtos_err_t)mrtos_sem_wait(&s, 80);
    check((mrtos_err_t)v == MRTOS_ERR_TIMEOUT, "sem_wait timeout");

    printf("--- event group ---\n");
    mrtos_event_init(&evt);
    mrtos_task_create(&tA, "evt-w", event_waiter, NULL, 3);
    mrtos_task_create(&tB, "evt-s", event_setter, NULL, 3);
    mrtos_task_delay_ms(150);
    check(g_event_got == 0x3, "event ALL bits delivered");

    printf("--- stream buffer ---\n");
    mrtos_stream_init(&st, stbuf, sizeof(stbuf));
    memset((void *)g_rx, 0, sizeof(g_rx));
    mrtos_task_create(&tA, "stx", stream_tx, NULL, 3);
    mrtos_task_create(&tB, "srx", stream_rx, NULL, 3);
    mrtos_task_delay_ms(150);
    check(strcmp((const char *)g_rx, "stream-data-1234") == 0, "stream byte round-trip");

    printf("--- work queue ---\n");
    mrtos_workq_init(&wq);
    g_work_count = 0;
    mrtos_task_create(&tA, "wqw", wq_worker, NULL, 3);
    mrtos_task_create(&tB, "wqs", wq_submit, NULL, 3);
    mrtos_task_delay_ms(150);
    check(g_work_count == 2, "work items executed");

    printf("--- message queue ---\n");
    mrtos_queue_init(&q, qbuf, sizeof(uint32_t), 4);
    g_q_rx = g_q_sum = 0;
    mrtos_task_create(&tA, "q-prod", q_producer, NULL, 3);
    mrtos_task_create(&tB, "q-cons", q_consumer, NULL, 3);
    mrtos_task_delay_ms(150);
    check(g_q_rx == 1 && g_q_sum == 10, "queue FIFO + sum");

    printf("--- mutex priority inheritance ---\n");
    mrtos_mutex_init(&pi_lock);
    g_low = &tC;
    mrtos_task_create(&tC, "pi-low",  pi_low_task,  NULL, PI_PRIO_LOW);
    mrtos_task_delay_ms(30);            /* low now holds the lock */
    mrtos_task_create(&tD, "pi-high", pi_high_task, NULL, PI_PRIO_HIGH);
    mrtos_task_delay_ms(200);
    check(g_low_prio_boosted == PI_PRIO_HIGH, "owner boosted to waiter priority");
    check(g_low_prio_restored == PI_PRIO_LOW, "owner priority restored after unlock");

    printf("--- try / catch fault handling ---\n");
    g_catch_ran = 0;
    MRTOS_TRY {
        thrower_fn();
        g_catch_ran = -1;                       /* must be skipped         */
    } MRTOS_CATCH(e) {
        g_caught_err = e;
        g_catch_ran = 1;
    } MRTOS_ENDTRY;
    check(g_catch_ran == 1, "catch block ran after throw from callee");
    check(g_caught_err == MRTOS_ERR_NO_RESOURCE, "thrown error code delivered");

    g_caught_err = MRTOS_OK;
    MRTOS_TRY {
        MRTOS_TRY {
            MRTOS_VERIFY(1 + 1 == 3);           /* inner VERIFY fails      */
        } MRTOS_CATCH(e) {
            g_caught_err = e;                   /* caught by inner handler */
            mrtos_throw(MRTOS_ERR_TIMEOUT);     /* rethrow to outer        */
        } MRTOS_ENDTRY;
        g_caught_err = MRTOS_ERR_GENERIC;
    } MRTOS_CATCH(e2) {
        g_caught_err = e2;
    } MRTOS_ENDTRY;
    check(g_caught_err == MRTOS_ERR_TIMEOUT, "nested try + rethrow unwinds");

    MRTOS_TRY {
        mrtos_throw(MRTOS_ERR_NO_MEMORY);
    } MRTOS_CATCH(e) {
        (void)e;
    } MRTOS_ENDTRY;
    check(mrtos_last_error() == MRTOS_ERR_NO_MEMORY, "last_error recorded");

    printf("--- uncaught throw terminates the task ---\n");
    mrtos_hook_uncaught = uncaught_hook;
    mrtos_stats_t s1, s2;
    mrtos_get_stats(&s1);
    mrtos_task_create(&tD, "bad", bad_task, NULL, 3);
    mrtos_task_delay_ms(100);
    mrtos_get_stats(&s2);
    check(g_uncaught_err == MRTOS_ERR_BUSY, "uncaught fault reported via hook");
    check(s2.tasks == s1.tasks && g_catch_ran == 1,
          "faulting task terminated, code after throw not reached");
    mrtos_hook_uncaught = 0;                    /* restore default hook    */

    printf("--- memory dumper / leak tracking ---\n");
    mrtos_mem_init();
    g_mem_ok = 0;
    mrtos_task_create(&tA, "mem", mem_task, NULL, 3);
    mrtos_task_delay_ms(100);
    check(g_mem_ok == 1, "alloc/calloc/free/defrag round-trip");
    check(mrtos_mem_leak_count() == 0, "no leaks after frees");
    mrtos_mem_dump();

    printf("--- deterministic timing (jitter) ---\n");
    mrtos_stats_t stj;
    mrtos_get_stats(&stj);
#if MRTOS_TIMING_JITTER_STATS
    check(stj.jitter_events > 0 && stj.jitter_max <= 10,
          "timed wake-ups observed, jitter within budget");
    printf("  jitter: max=%u ticks over %u wake-ups\n",
           (unsigned)stj.jitter_max, (unsigned)stj.jitter_events);
#endif
    printf("  build: %s\n", mrtos_build_info());

    printf("--- service manager ---\n");
    mrtos_sem_init(&stall_sem, 0);
    mrtos_svc_register(&svcA, "beater",  &tC, svc_beater,  &svcA, 3,
                       MRTOS_MS_TO_TICKS(200), 0);
    mrtos_svc_register(&svcB, "staller", &tD, svc_staller, &svcB, 3,
                       MRTOS_MS_TO_TICKS(100), MRTOS_SVC_F_AUTO_RESTART);
    check(mrtos_svc_start(&svcA) == MRTOS_OK, "service A started");
    check(mrtos_svc_start(&svcB) == MRTOS_OK, "service B started");
    mrtos_task_delay_ms(50);
    check(mrtos_svc_count_running() == 2, "two services running");
    check(mrtos_svc_state(&svcA) == MRTOS_SVC_RUNNING, "service A healthy");

    mrtos_task_delay_ms(150);               /* staller's beat window (100) expires */
    uint32_t ev = mrtos_svc_check_health();
    check(ev == 1, "stalled service detected by health check");
    check(mrtos_svc_state(&svcB) == MRTOS_SVC_RUNNING && svcB.restarts == 1,
          "stalled service auto-restarted");
    check(mrtos_svc_check_health() == 0, "healthy run: no spurious faults");

    mrtos_svc_stop(&svcA);
    check(mrtos_svc_state(&svcA) == MRTOS_SVC_STOPPED &&
          mrtos_svc_count_running() == 1, "service stopped on demand");
    check(mrtos_svc_start(&svcA) == MRTOS_OK &&
          mrtos_svc_count_running() == 2, "service resumed after stop");
    mrtos_svc_dump();

#if MRTOS_ENABLE_NETBUS
    printf("--- inter-device communication bus ---\n");
    mrtos_bus_link_t la = { link_a_send, NULL };
    mrtos_bus_link_t lb = { link_b_send, NULL };
    check(mrtos_bus_init(&busA, 1, &la) == MRTOS_OK, "device A on bus");
    check(mrtos_bus_init(&busB, 2, &lb) == MRTOS_OK, "device B on bus");
    check(mrtos_bus_subscribe(&busB, 0x42, bus_rx_cb, NULL) == MRTOS_OK,
          "device B subscribes to type 0x42");

    g_bus_bc = 0;
    mrtos_bus_send(&busA, 2, 0x42, "hello", 5);
    check(strcmp(g_bus_rx, "hello") == 0 && g_bus_src == 1,
          "unicast A->B delivered with payload + sender id");

    mrtos_bus_send(&busA, MRTOS_BUS_BROADCAST, 0x42, "bcast", 5);
    check(strcmp(g_bus_rx, "bcast") == 0 && g_bus_bc == 1,
          "broadcast frame received");

    mrtos_bus_node_t *p = mrtos_bus_peer(&busB, 1);
    check(p != NULL && p->alive, "peer A tracked by device B");

    /* corrupted frame: CRC must catch it */
    uint8_t bad[8] = { 2, 1, 0x42, 9, 1, 0x00 /* wrong crc */, 'X', 0 };
    mrtos_err_t ce = mrtos_bus_rx_frame(&busB, bad, 7);
    check(ce == MRTOS_ERR_GENERIC && busB.crc_errors == 1,
          "corrupted frame rejected by CRC-8");

    mrtos_bus_unsubscribe(&busB, 0x42);
    mrtos_bus_send(&busA, 2, 0x42, "lost", 4);
    check(busB.rx_drops >= 1 && strcmp(g_bus_rx, "bcast") == 0,
          "frame with no subscriber is dropped, callback not fired");
    mrtos_bus_dump(&busA);
    mrtos_bus_dump(&busB);
#else
    printf("--- inter-device bus: compiled OUT (default) ---\n");
    mrtos_bus_t b;
    check(mrtos_bus_init(&b, 1, NULL) == MRTOS_ERR_NOT_INITIALIZED,
          "bus API disabled by default returns NOT_INITIALIZED");
#endif

    printf("--- fixed-block memory pool ---\n");
    check(mrtos_pool_init(&tpool, poolbuf, sizeof(poolbuf), 12) == MRTOS_OK,
          "pool init (12 B blocks, word-rounded)");
    check(mrtos_pool_count(&tpool) == 8, "block count from buffer size");
    void *blk[8];
    int pallok = 1;
    for (int i = 0; i < 8; i++) {
        blk[i] = mrtos_pool_alloc(&tpool);
        pallok &= (blk[i] != NULL);
    }
    check(pallok, "allocate all 8 blocks");
    check(mrtos_pool_alloc(&tpool) == NULL, "exhausted pool returns NULL");
    check(mrtos_pool_count(&tpool) == 0 && mrtos_pool_min_free(&tpool) == 0,
          "count + worst-case pressure mark");
    check(mrtos_pool_free(&tpool, blk[2]) == MRTOS_OK, "block freed");
    check(mrtos_pool_free(&tpool, blk[2]) == MRTOS_ERR_INVALID_PARAM,
          "double free rejected");
    check(mrtos_pool_free(&tpool, poolbuf + 5) == MRTOS_ERR_INVALID_PARAM,
          "foreign pointer rejected");
    check(mrtos_pool_free(&tpool, (char *)blk[3] + 1) == MRTOS_ERR_INVALID_PARAM,
          "misaligned pointer rejected");
    void *rb = mrtos_pool_alloc(&tpool);
    check(rb == blk[2] && mrtos_pool_count(&tpool) == 0,
          "freed block reused (LIFO free list)");

    printf("--- deferred ring logger ---\n");
    check(mrtos_log_init(logbuf, sizeof(logbuf)) == MRTOS_OK,
          "logger init (512 B ring = 4 records)");
    mrtos_log_set_level(MRTOS_LOG_WARN);
    mrtos_log(MRTOS_LOG_DEBUG, "filtered out");
    check(mrtos_log_total() == 0, "level filter drops low-severity records");
    mrtos_log_ts(MRTOS_LOG_ERROR, "boot fail %d", 7);
    check(mrtos_log_count() == 1, "tick-stamped record stored");
    for (int i = 0; i < 6; i++)
        mrtos_log(MRTOS_LOG_WARN, "flood %d", i);
    check(mrtos_log_total() == 7, "records counted");
    check(mrtos_log_count() == 4 && mrtos_log_dropped() == 3,
          "full ring wraps, oldest records dropped");
    mrtos_log_dump();                   /* visual: tags + tick stamps   */

    printf("--- stack guard + per-task accounting ---\n");
    check(mrtos_task_stack_free(NULL) == 0, "NULL task handled");
    size_t tot = mrtos_task_stack_size(mrtos_task_current());
    size_t fre = mrtos_task_stack_free(mrtos_task_current());
    check(tot > 0 && fre > 0 && fre <= tot, "stack watermark reported");
    check(!mrtos_task_stack_overflowed(mrtos_task_current()), "canary intact");

    /* Burn ~120 ms of CPU, then park: runtime ticks are charged when a
     * task parks (pending tick count at park time), and on the 100 Hz
     * TINY profile a shorter burst would round down to zero ticks. */
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t deadline = (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec
                        + 120000000ull;
    volatile unsigned sink = 0;
    do {
        for (unsigned i = 0; i < 1000u; i++) sink += i;
        clock_gettime(CLOCK_MONOTONIC, &ts);
    } while ((uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec < deadline);
    (void)sink;

    g_deep_ok = 0;
    mrtos_task_create(&tA, "deep", deep_task, NULL, 2);
    /* bounded wait for the deep task on any profile (the tick backlog
     * from the CPU burn above can swallow a fixed delay on 100 Hz) */
    for (int i = 0; i < 40 && !g_deep_ok; i++)
        mrtos_task_delay_ms(25);
    check(g_deep_ok == 1, "deep recursion task ran");
    check(mrtos_task_runtime_ticks(mrtos_task_current()) > 0,
          "runtime ticks charged to the running task");
#if defined(__GLIBC__)
    check(g_deep_free > 0 && g_deep_free < g_deep_total - 4096,
          "watermark tracks real (host) stack usage");
#else
    check(g_deep_free > 0, "watermark reported");
#endif
    check(g_deep_over == 0, "no overflow under deep recursion");
    mrtos_task_dump();                  /* visual: ps-style table       */

    printf("--- queue peek + flush ---\n");
    mrtos_queue_init(&qf, qfbuf, sizeof(uint32_t), 4);
    v = 11; mrtos_queue_send(&qf, &v, 0);
    v = 22; mrtos_queue_send(&qf, &v, 0);
    check(mrtos_queue_count(&qf) == 2, "two items queued");
    check(mrtos_queue_peek(&qf, &v) == MRTOS_OK && v == 11,
          "peek returns head without consuming");
    check(mrtos_queue_count(&qf) == 2, "peek does not consume");
    check(mrtos_queue_peek(&qf, &v) == MRTOS_OK && v == 11,
          "peek is repeatable");
    check(mrtos_queue_flush(&qf) == MRTOS_OK, "queue flushed");
    check(mrtos_queue_count(&qf) == 0, "flush empties the queue");
    check(mrtos_queue_peek(&qf, &v) == MRTOS_ERR_TIMEOUT,
          "peek on empty queue times out");

    printf("--- flush wakes blocked senders ---\n");
    mrtos_queue_init(&qf2, qf2buf, sizeof(uint32_t), 2);
    v = 1;
    mrtos_queue_send(&qf2, &v, 0);
    mrtos_queue_send(&qf2, &v, 0);              /* fill: 2/2               */
    g_flush_send_ok = -1;
    mrtos_task_create(&tA, "f-send", flush_sender, NULL, 3);
    mrtos_task_create(&tB, "f-flush", flusher_task, NULL, 3);
    mrtos_task_delay_ms(150);
    check(g_flush_send_ok == 1, "blocked sender wakes after flush");
    check(mrtos_queue_count(&qf2) == 1, "sender re-enqueued after flush");

    printf("--- stream flush ---\n");
    mrtos_stream_init(&sf, sfbuf, sizeof(sfbuf));
    mrtos_stream_write(&sf, "abcdef", 6, 0);
    check(mrtos_stream_count(&sf) == 6, "stream holds six bytes");
    check(mrtos_stream_flush(&sf) == MRTOS_OK && mrtos_stream_count(&sf) == 0,
          "stream flushed empty");
    mrtos_stream_write(&sf, "xyz", 3, 0);
    uint8_t sfrx[4] = { 0 };
    check(mrtos_stream_read(&sf, sfrx, 3, 0) == MRTOS_OK &&
          memcmp(sfrx, "xyz", 3) == 0, "stream usable after flush");

    printf("--- task lookup + cpu load ---\n");
    check(mrtos_task_count() >= 1, "task count reports live tasks");
    check(mrtos_task_find_by_name("runner") == mrtos_task_current(),
          "find_by_name locates the runner");
    check(mrtos_task_find_by_name("no-such-task-xyz") == NULL,
          "find_by_name misses unknown names");
    check(mrtos_task_find_by_name(NULL) == NULL &&
          mrtos_task_find_by_name("") == NULL,
          "find_by_name rejects NULL/empty names");
    uint32_t load = mrtos_cpu_load_pct();
    check(load <= 100, "cpu load within 0..100");
    printf("  cpu load: %u%%\n", (unsigned)load);

    printf("--- scheduler trace ---\n");
#if MRTOS_ENABLE_TRACE
    mrtos_sem_init(&trace_sem, 0);
    mrtos_trace_clear();
    /* the runner holds the CPU until it parks, so the only record
     * between clear and the scan is the helper's CREATE event        */
    mrtos_task_create(&tA, "traced", trace_helper, NULL, 3);
    check(mrtos_trace_count() == 1, "exactly the CREATE record stored");
    mrtos_trace_rec_t rec;
    bool seen_create = false;
    for (uint32_t i = 0; i < mrtos_trace_count(); i++) {
        mrtos_trace_get(i, &rec);
        if (rec.ev == MRTOS_TRACE_CREATE && strcmp(rec.name, "traced") == 0)
            seen_create = true;
    }
    check(seen_create, "CREATE event carries the task name");
    check(!mrtos_trace_get(mrtos_trace_count(), &rec),
          "trace_get past the end returns false");
    mrtos_task_delay_ms(120);           /* helper: BLOCK, TIMEOUT, EXIT  */
    check(mrtos_trace_total() >= 4, "block/timeout/exit events recorded");
    check(mrtos_trace_count() <= MRTOS_TRACE_DEPTH,
          "ring accounting stays within depth");
    mrtos_trace_dump();                 /* visual: tick-stamped events   */
#else
    mrtos_trace_rec_t rec;
    check(mrtos_trace_init() == MRTOS_ERR_NOT_INITIALIZED,
          "trace compiled out: init reports NOT_INITIALIZED");
    check(mrtos_trace_count() == 0 && mrtos_trace_total() == 0 &&
          mrtos_trace_dropped() == 0, "trace compiled out: counters zero");
    check(!mrtos_trace_get(0, &rec),
          "trace compiled out: get returns false");
    mrtos_trace_clear();                /* no-ops must be safe to call   */
    mrtos_trace_dump();
#endif

    printf("--- diagnostics shell ---\n");
#if MRTOS_ENABLE_SHELL
    check(mrtos_shell_init(shbuf, sizeof(shbuf)) == MRTOS_OK, "shell init");
    check(mrtos_shell_exec("help") == MRTOS_OK, "exec help");
    check(mrtos_shell_exec("version") == MRTOS_OK, "exec version");
    check(mrtos_shell_exec("uptime") == MRTOS_OK, "exec uptime");
    check(mrtos_shell_exec("stats") == MRTOS_OK, "exec stats");
    check(mrtos_shell_exec("load") == MRTOS_OK, "exec load");
    check(mrtos_shell_exec("ps") == MRTOS_OK, "exec ps");
    check(mrtos_shell_exec("mem") == MRTOS_OK, "exec mem");
    check(mrtos_shell_exec("log") == MRTOS_OK, "exec log");
    check(mrtos_shell_exec("svc") == MRTOS_OK, "exec svc");
    check(mrtos_shell_exec("find runner") == MRTOS_OK, "exec find <task>");
    check(mrtos_shell_exec("find") == MRTOS_ERR_INVALID_PARAM,
          "find without argument rejected");
    check(mrtos_shell_exec("bogus") == MRTOS_ERR_INVALID_PARAM,
          "unknown command rejected");
    check(mrtos_shell_exec("") == MRTOS_ERR_INVALID_PARAM,
          "empty command rejected");
    check(mrtos_shell_feed("sta", 3) == MRTOS_OK, "feed accepts partial line");
    check(mrtos_shell_feed("ts\r\n", 4) == MRTOS_OK,
          "chunked CRLF line executed");
    check(mrtos_shell_feed("nope\n", 5) == MRTOS_ERR_INVALID_PARAM,
          "feed executes the line and reports the result");
    char longline[140];
    memset(longline, 'a', sizeof(longline) - 1);
    longline[sizeof(longline) - 1] = '\n';
    check(mrtos_shell_feed(longline, sizeof(longline)) == MRTOS_ERR_NO_MEMORY,
          "overlong line discarded, feed reports NO_MEMORY");
    check(mrtos_shell_feed("help\n", 5) == MRTOS_OK,
          "shell still working after a discarded line");
#if MRTOS_ENABLE_TRACE
    check(mrtos_shell_exec("trace") == MRTOS_OK, "exec trace");
    check(mrtos_shell_exec("traceclear") == MRTOS_OK, "exec traceclear");
#endif
#else
    char tmp[32];
    check(mrtos_shell_init(tmp, sizeof(tmp)) == MRTOS_ERR_NOT_INITIALIZED,
          "shell compiled out: init reports NOT_INITIALIZED");
    check(mrtos_shell_exec("help") == MRTOS_ERR_NOT_INITIALIZED &&
          mrtos_shell_feed("help", 4) == MRTOS_ERR_NOT_INITIALIZED,
          "shell compiled out: exec/feed report NOT_INITIALIZED");
#endif

    printf("--- version ---\n");
    check(MRTOS_VERSION_MAJOR == 1 && MRTOS_VERSION_MINOR == 2,
          "kernel version 1.2.x");

    /* ---- report ---- */
    printf("=====================\n");
    printf("FAILURES: %d\n", g_fail);
    mrtos_stats_t st2;
    mrtos_get_stats(&st2);
    printf("stats: ticks=%u switches=%u tasks=%u\n",
           (unsigned)st2.ticks, (unsigned)st2.switches, (unsigned)st2.tasks);
    fflush(stdout);
    exit(g_fail ? 1 : 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("Micro-RTOS test suite\n=====================\n");
    mrtos_init();
    if (mrtos_task_create(&tG, "runner", runner_task, NULL, 1) != MRTOS_OK) {
        printf("FAIL create runner\n");
        return 1;
    }
    mrtos_start();
    return 1;   /* unreachable */
}
