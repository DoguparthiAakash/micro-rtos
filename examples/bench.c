/*
 * Micro-RTOS microbenchmarks — scheduler & IPC primitive costs on the
 * POSIX simulator.
 *
 * Methodology:
 *   - ping-pong benchmarks (context switch, semaphore) hand the CPU
 *     back and forth between two equal-priority tasks through the
 *     primitive under test; each hand-off is one park + one dispatch,
 *     i.e. exactly the cost a real interrupt-driven kernel pays per
 *     context switch;
 *   - throughput benchmarks (queue, stream) run a producer/consumer
 *     pair and time the producer-side loop;
 *   - the mutex benchmark measures uncontended lock/unlock, i.e. the
 *     critical-section + priority-inheritance bookkeeping cost.
 *
 * Numbers are host-relative (a laptop CPU, pthread handoff model) and
 * meant for comparing primitives against each other and for catching
 * regressions — not as absolute hardware figures. On real ports the
 * same structure applies with cycle-counter timing.
 *
 * Build & run:  make bench
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "micro_rtos.h"

#define TRIPS       1000    /* ping-pong round trips                  */
#define QUEUE_ITEMS 10000   /* queue throughput items                 */
#define STREAM_CHUNKS 512   /* 512 x 128 B = 64 KiB through the stream */

static mrtos_tcb_t t_runner, t_ping, t_pong, t_prod, t_cons, t_bench;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* ---- 1. context switch: notification ping-pong ---- */
static volatile uint64_t g_ns_per_switch;
static void ping_notify(void *arg)
{
    (void)arg;
    uint32_t v;
    uint64_t t0 = now_ns();
    for (int i = 0; i < TRIPS; i++) {
        mrtos_notify(&t_pong, 1);
        mrtos_notify_wait(MRTOS_WAIT_FOREVER, &v);
    }
    g_ns_per_switch = (now_ns() - t0) / (2u * (uint32_t)TRIPS);
}
static void pong_notify(void *arg)
{
    (void)arg;
    uint32_t v;
    for (int i = 0; i < TRIPS; i++) {
        mrtos_notify_wait(MRTOS_WAIT_FOREVER, &v);
        mrtos_notify(&t_ping, 1);
    }
}

/* ---- 2. semaphore round-trip ---- */
static mrtos_sem_t sem_ping, sem_pong;
static volatile uint64_t g_ns_per_semtrip;
static void ping_sem(void *arg)
{
    (void)arg;
    uint64_t t0 = now_ns();
    for (int i = 0; i < TRIPS; i++) {
        mrtos_sem_post(&sem_pong);
        mrtos_sem_wait(&sem_ping, MRTOS_WAIT_FOREVER);
    }
    g_ns_per_semtrip = (now_ns() - t0) / (uint32_t)TRIPS;
}
static void pong_sem(void *arg)
{
    (void)arg;
    for (int i = 0; i < TRIPS; i++) {
        mrtos_sem_wait(&sem_pong, MRTOS_WAIT_FOREVER);
        mrtos_sem_post(&sem_ping);
    }
}

/* ---- 3. message queue throughput ---- */
static mrtos_queue_t bqueue;
static uint32_t bqueue_buf[8];
static volatile uint64_t g_ns_per_item;
static void producer(void *arg)
{
    (void)arg;
    uint32_t item = 0;
    uint64_t t0 = now_ns();
    for (uint32_t i = 0; i < QUEUE_ITEMS; i++)
        mrtos_queue_send(&bqueue, &item, MRTOS_WAIT_FOREVER);
    g_ns_per_item = (now_ns() - t0) / QUEUE_ITEMS;
}
static void consumer(void *arg)
{
    (void)arg;
    uint32_t item;
    for (uint32_t i = 0; i < QUEUE_ITEMS; i++)
        mrtos_queue_recv(&bqueue, &item, MRTOS_WAIT_FOREVER);
}

/* ---- 4. mutex lock/unlock (uncontended) ---- */
static mrtos_mutex_t bmtx;
static volatile uint64_t g_ns_per_lock;
static void bench_mutex(void *arg)
{
    (void)arg;
    uint64_t t0 = now_ns();
    for (int i = 0; i < 100000; i++) {
        mrtos_mutex_lock(&bmtx, MRTOS_WAIT_FOREVER);
        mrtos_mutex_unlock(&bmtx);
    }
    g_ns_per_lock = (now_ns() - t0) / 100000u;
}

/* ---- 5. stream buffer throughput (SPSC) ---- */
static mrtos_stream_t bstream;
static uint8_t bstream_buf[1024];
static uint8_t payload[128];
static volatile uint64_t g_ns_per_kib;
static void stream_writer(void *arg)
{
    (void)arg;
    uint64_t t0 = now_ns();
    for (int i = 0; i < STREAM_CHUNKS; i++)
        mrtos_stream_write(&bstream, payload, sizeof(payload),
                           MRTOS_WAIT_FOREVER);
    g_ns_per_kib = (now_ns() - t0) * 1024u / (STREAM_CHUNKS * sizeof(payload));
}
static void stream_reader(void *arg)
{
    (void)arg;
    uint8_t rx[128];
    for (int i = 0; i < STREAM_CHUNKS; i++)
        mrtos_stream_read(&bstream, rx, sizeof(payload), MRTOS_WAIT_FOREVER);
}

/* ---- runner ---- */
static void wait_term(const mrtos_tcb_t *a, const mrtos_tcb_t *b)
{
    for (int i = 0; i < 400; i++) {
        bool da = (a->state == MRTOS_TASK_TERMINATED);
        bool db = (b == NULL) || (b->state == MRTOS_TASK_TERMINATED);
        if (da && db) return;
        mrtos_task_delay_ms(10);
    }
}

static void bench_runner(void *arg)
{
    (void)arg;
    printf("Micro-RTOS microbenchmarks (%s)\n", mrtos_build_info());
    printf("====================================\n");
    printf("%-38s %14s\n", "operation", "cost");

    /* context switch (notify round-trip) */
    mrtos_task_create(&t_pong, "pong", pong_notify, NULL, 2);
    mrtos_task_create(&t_ping, "ping", ping_notify, NULL, 2);
    wait_term(&t_ping, &t_pong);
    printf("%-38s %10lu ns/sw\n", "context switch (notify round-trip)",
           (unsigned long)g_ns_per_switch);

    /* semaphore round-trip */
    mrtos_sem_init(&sem_ping, 0);
    mrtos_sem_init(&sem_pong, 0);
    mrtos_task_create(&t_pong, "pong", pong_sem, NULL, 2);
    mrtos_task_create(&t_ping, "ping", ping_sem, NULL, 2);
    wait_term(&t_ping, &t_pong);
    printf("%-38s %10lu ns/trip\n", "semaphore post+wait round-trip",
           (unsigned long)g_ns_per_semtrip);

    /* queue throughput */
    mrtos_queue_init(&bqueue, bqueue_buf, sizeof(uint32_t), 8);
    mrtos_task_create(&t_cons, "cons", consumer, NULL, 2);
    mrtos_task_create(&t_prod, "prod", producer, NULL, 2);
    wait_term(&t_prod, &t_cons);
    printf("%-38s %10lu ns/item\n", "queue send+recv (4 B item)",
           (unsigned long)g_ns_per_item);

    /* uncontended mutex */
    mrtos_mutex_init(&bmtx);
    mrtos_task_create(&t_bench, "mtx", bench_mutex, NULL, 2);
    wait_term(&t_bench, NULL);
    printf("%-38s %10lu ns/op\n", "mutex lock+unlock (uncontended)",
           (unsigned long)g_ns_per_lock);

    /* stream throughput */
    mrtos_stream_init(&bstream, bstream_buf, sizeof(bstream_buf));
    mrtos_task_create(&t_cons, "srd", stream_reader, NULL, 2);
    mrtos_task_create(&t_prod, "swr", stream_writer, NULL, 2);
    wait_term(&t_prod, &t_cons);
    printf("%-38s %10lu ns/KiB\n", "stream write+read (128 B chunks)",
           (unsigned long)g_ns_per_kib);

    printf("\nnote: simulator figures (pthread handoff model, host CPU) —\n"
           "use them to compare primitives and catch regressions.\n");
    fflush(stdout);
    exit(0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    mrtos_init();
    if (mrtos_task_create(&t_runner, "bench", bench_runner, NULL, 1) != MRTOS_OK) {
        printf("FAIL create runner\n");
        return 1;
    }
    mrtos_start();
    return 1;   /* unreachable */
}
