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
    check(v == MRTOS_ERR_TIMEOUT, "sem_wait timeout");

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
