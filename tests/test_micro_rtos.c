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

/* --- watchdog channels --- */
static mrtos_wdt_t wdt_a, wdt_b;
static volatile int g_wdt_fires;
static mrtos_wdt_t *g_wdt_fired_w;
static void wdt_expiry_cb(mrtos_wdt_t *w, void *arg)
{
    (void)arg;
    g_wdt_fires++;
    g_wdt_fired_w = w;
}

/* --- execution trace recorder --- */
#if MRTOS_ENABLE_TRACE
static volatile int g_tr_done;
static void trace_task(void *arg)       /* create/block/dispatch/exit     */
{
    (void)arg;
    mrtos_task_delay_ms(20);
    g_tr_done = 1;
}
#endif

/* --- tickless idle / power manager --- */
static volatile uint32_t g_pw_wake, g_pw_target;
static volatile int g_pw_ok;
static void power_sleeper(void *arg)
{
    (void)arg;
    uint32_t t0 = mrtos_tick_count();
    mrtos_task_delay_ms(200);           /* idle goes tickless meanwhile   */
    g_pw_wake   = mrtos_tick_count();
    g_pw_target = t0 + MRTOS_MS_TO_TICKS(200);
    g_pw_ok = 1;
}

static mrtos_timer_t pw_timer;
static volatile int g_pw_timer_fired;
static void pw_timer_cb(void *arg) { (void)arg; g_pw_timer_fired = 1; }

/* --- heap integrity: payload overrun into the next header --- */
static volatile int g_memcorrupt_ok;
static mrtos_mem_health_t g_mh;
static void mem_corrupt_task(void *arg)
{
    (void)arg;
    char *cp = mrtos_mem_alloc(64);
    char *cd = mrtos_mem_alloc(64);
    int ok = (cp != NULL && cd != NULL);
    ok &= mrtos_mem_check(&g_mh);       /* healthy right after alloc      */
    cp[64] = 0;                         /* overrun: clobber next header   */
    ok &= !mrtos_mem_check(&g_mh);
    ok &= (g_mh.errors >= 1);
    g_memcorrupt_ok = ok;
    /* pool intentionally left corrupt: no free afterwards */
}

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

    printf("--- heap integrity checker ---\n");
    check(mrtos_mem_check(NULL), "checker accepts NULL report");
    check(mrtos_mem_check(&g_mh) && g_mh.errors == 0,
          "healthy pool passes integrity check");
    g_memcorrupt_ok = 0;
    mrtos_task_create(&tA, "memcor", mem_corrupt_task, NULL, 3);
    mrtos_task_delay_ms(100);
    check(g_memcorrupt_ok == 1,
          "payload overrun into next header detected");
    mrtos_mem_dump();                   /* visual: corrupt header + counters */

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

    printf("--- tickless idle / power manager ---\n");
    mrtos_power_stats_t ps;
    check(mrtos_power_set_mode(MRTOS_POWER_RUN) == MRTOS_OK, "power mode API (RUN)");
    check(mrtos_power_get_mode() == MRTOS_POWER_RUN, "mode reported back");
    mrtos_power_stats(&ps);
    check(ps.sleep_events == 0, "no tickless sleep in RUN mode");

    check(mrtos_power_set_mode((mrtos_power_mode_t)42) == MRTOS_ERR_INVALID_PARAM,
          "invalid mode rejected");

    /* DEEP: task delays 200 ms while the idle task sleeps tickless */
    check(mrtos_power_set_mode(MRTOS_POWER_DEEP) == MRTOS_OK, "DEEP mode selected");
    g_pw_ok = 0;
    mrtos_task_create(&tA, "pwsleep", power_sleeper, NULL, 3);
    for (int i = 0; i < 40 && !g_pw_ok; i++)
        mrtos_task_delay_ms(25);
    check(g_pw_ok == 1, "sleeper ran under tickless idle");
    check(g_pw_wake >= g_pw_target && g_pw_wake < g_pw_target + 5,
          "woke on its deadline (no early wake, no drift)");
    mrtos_power_stats(&ps);
    check(ps.sleep_events > 0 && ps.sleep_ticks > 0, "tickless windows credited");
    check(ps.sleep_max >= 1, "longest window recorded");
    printf("  power: %lu windows, %lu ticks slept (max %lu), wake at %lu of %lu\n",
           (unsigned long)ps.sleep_events, (unsigned long)ps.sleep_ticks,
           (unsigned long)ps.sleep_max, (unsigned long)g_pw_wake,
           (unsigned long)g_pw_target);

    /* a one-shot software timer must also end a tickless window */
    g_pw_timer_fired = 0;
    check(mrtos_timer_create(&pw_timer, "pwt", MRTOS_TIMER_ONE_SHOT, 150,
                             pw_timer_cb, NULL) == MRTOS_OK, "timer created (tickless)");
    check(mrtos_timer_start(&pw_timer) == MRTOS_OK, "timer started (tickless)");
    for (int i = 0; i < 40 && !g_pw_timer_fired; i++)
        mrtos_task_delay_ms(25);
    check(g_pw_timer_fired == 1, "one-shot timer fires during tickless idle");
    mrtos_power_set_mode(MRTOS_POWER_RUN);      /* restore for later tests */

#if MRTOS_TIMING_JITTER_STATS
    {
        mrtos_stats_t stp;
        mrtos_get_stats(&stp);
        check(stp.jitter_max <= 10, "jitter budget held through tickless idle");
    }
#endif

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

    printf("--- CRC utilities ---\n");
    check(mrtos_crc8("123456789", 9) == 0xF4, "CRC-8 standard check value 0xF4");
    check(mrtos_crc16("123456789", 9) == 0x29B1,
          "CRC-16/CCITT-FALSE check value 0x29B1");
    check(mrtos_crc8("", 0) == 0x00, "CRC-8 of empty input is the init value");
    check(mrtos_crc16("", 0) == 0xFFFF, "CRC-16 of empty input is the init value");

    printf("--- watchdog channels ---\n");
    check(mrtos_wdt_count() == 0, "registry starts empty");
    check(mrtos_wdt_register(NULL, "x", 10, 0, NULL, NULL) == MRTOS_ERR_INVALID_PARAM,
          "NULL channel rejected");
    check(mrtos_wdt_register(&wdt_a, "bad", 0, 0, NULL, NULL) == MRTOS_ERR_INVALID_PARAM,
          "zero window rejected");
    check(mrtos_wdt_register(&wdt_a, "sensor", MRTOS_MS_TO_TICKS(500), 0, NULL, NULL) == MRTOS_OK,
          "channel A registered (500 ms window)");
    check(mrtos_wdt_register(&wdt_b, "hwfeed", MRTOS_MS_TO_TICKS(80), MRTOS_WDT_F_RESET,
                             wdt_expiry_cb, NULL) == MRTOS_OK,
          "channel B registered (80 ms window, expiry cb)");
    check(mrtos_wdt_register(&wdt_b, "dup", 100, 0, NULL, NULL) == MRTOS_ERR_INVALID_PARAM,
          "double registration rejected");
    check(mrtos_wdt_count() == 2, "registry counts channels");
    check(mrtos_wdt_kick(&wdt_a) == MRTOS_OK, "kick channel A");
    check(mrtos_wdt_remaining(&wdt_a) > 0,
          "remaining time positive right after kick");
    check(mrtos_wdt_check() == 0, "health scan: nothing expired yet");

    mrtos_task_delay_ms(120);           /* B is never kicked: window lapses */
    check(mrtos_wdt_check() == 1, "stalled channel detected on scan");
    check(g_wdt_fires == 1 && g_wdt_fired_w == &wdt_b,
          "expiry callback invoked for the stalled channel");
    check(wdt_b.expiries == 1, "expiry counted on the channel");
    check(mrtos_wdt_check() == 0,
          "re-armed channel does not re-fire immediately");
    check(mrtos_wdt_kick(&wdt_b) == MRTOS_OK, "stalled channel kicked");
    mrtos_wdt_dump();                   /* visual: channel table          */

    check(mrtos_wdt_unregister(&wdt_a) == MRTOS_OK, "unregister channel A");
    check(mrtos_wdt_unregister(&wdt_b) == MRTOS_OK, "unregister channel B");
    check(mrtos_wdt_unregister(&wdt_a) == MRTOS_ERR_INVALID_PARAM,
          "double unregister rejected");
    mrtos_task_delay_ms(600);           /* far past A's 500 ms window     */
    check(mrtos_wdt_check() == 0, "unregistered channels never expire");
    check(mrtos_wdt_count() == 0, "registry empty again");

    printf("--- execution trace recorder ---\n");
#if MRTOS_ENABLE_TRACE
    check(mrtos_trace_total() > 0, "scheduler events recorded since boot");
    check(mrtos_trace_count() > 0 && mrtos_trace_count() <= MRTOS_TRACE_DEPTH,
          "ring holds the recent history");
    check(mrtos_trace_total() >= mrtos_trace_count(),
          "total counts every record ever written");
    mrtos_trace_reset();
    check(mrtos_trace_count() == 0 && mrtos_trace_total() == 0 &&
          mrtos_trace_dropped() == 0, "reset clears ring and counters");
    g_tr_done = 0;
    mrtos_task_create(&tA, "tracer", trace_task, NULL, 3);
    for (int i = 0; i < 40 && !g_tr_done; i++)
        mrtos_task_delay_ms(25);
    check(g_tr_done == 1, "traced helper task ran");
    check(mrtos_trace_total() >= 4,
          "create/block/dispatch/wake/exit recorded");
    mrtos_trace_dump();                 /* visual: flight recorder        */
#else
    check(mrtos_trace_count() == 0 && mrtos_trace_total() == 0,
          "trace compiled out: zero records, zero RAM");
#endif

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
