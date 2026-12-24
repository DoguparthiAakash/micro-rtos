/*
 * Micro-RTOS demo — exercises the whole kernel on the POSIX simulator.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "micro_rtos.h"

static mrtos_tcb_t t_blink, t_sensor, t_agg, t_producer, t_consumer,
                    t_submitter, t_worker, t_monitor;
static mrtos_mutex_t print_lock;
static mrtos_queue_t sensor_q;
static mrtos_stream_t stream;
static mrtos_workq_t workq;
static mrtos_event_t ready_event;
static mrtos_sem_t data_sem;
static mrtos_timer_t blink_timer;
static mrtos_wdt_t wdt_sensors, wdt_blink;
static volatile uint32_t blink_count;
static volatile uint32_t work_done;
static volatile uint32_t demo_wdt_fires;

static uint8_t stream_buf[MRTOS_STREAM_SIZE];
static uint32_t sensor_msg[2];

#define SAY(...) do { \
    mrtos_mutex_lock(&print_lock, MRTOS_WAIT_FOREVER); \
    printf(__VA_ARGS__); \
    mrtos_mutex_unlock(&print_lock); \
} while (0)

static void sensors_stalled(mrtos_wdt_t *w, void *arg)
{
    (void)arg;
    SAY("[wdt   ] channel '%s' expired! (feeding hardware watchdog would go here)\n",
        w->name);
    demo_wdt_fires++;
}

/* ---- software timer callback (runs in scheduler context) ----
 * Watchdog kicks are critical-section guarded, so they are also legal
 * from this context on every port. */
static void blink_cb(void *arg)
{
    (void)arg;
    blink_count++;
    mrtos_wdt_kick(&wdt_blink);
}

/* ---- work queue item ---- */
static void work_hello(void *arg)
{
    (void)arg;
    work_done++;
}

/* ---- tasks ---- */
static void blink_task(void *arg)
{
    (void)arg;
    SAY("[blink ] one-shot timer, 50 ms\n");
    mrtos_timer_create(&blink_timer, "blink", MRTOS_TIMER_ONE_SHOT, 50, blink_cb, NULL);
    mrtos_timer_start(&blink_timer);
    mrtos_task_delay_ms(300);
    SAY("[blink ] done: %lu timer fires\n", (unsigned long)blink_count);
}

static void sensor_task(void *arg)
{
    (void)arg;
    mrtos_task_delay_ms(20);
    for (uint32_t i = 1; i <= 5; i++) {
        mrtos_queue_send(&sensor_q, &i, MRTOS_WAIT_FOREVER);
        mrtos_sem_post(&data_sem);
        SAY("[sensor] sample %lu queued\n", (unsigned long)i);
        mrtos_wdt_kick(&wdt_sensors);   /* deadline contract: 150 ms     */
        mrtos_task_delay_ms(30);
    }
    mrtos_event_set(&ready_event, 1u);          /* batch complete */
}

static void aggregator_task(void *arg)
{
    (void)arg;
    uint32_t sum = 0;
    for (int i = 0; i < 5; i++) {
        mrtos_sem_wait(&data_sem, MRTOS_WAIT_FOREVER);
        uint32_t msg;
        mrtos_queue_recv(&sensor_q, &msg, MRTOS_WAIT_FOREVER);
        sum += msg;
    }
    uint32_t bits = 0;
    mrtos_err_t err = mrtos_event_wait(&ready_event, 1u,
                                       MRTOS_EVENT_ALL | MRTOS_EVENT_CLEAR_ON_EXIT,
                                       &bits, MRTOS_WAIT_FOREVER);
    SAY("[agg   ] sum=%lu event=0x%lx err=%d\n",
        (unsigned long)sum, (unsigned long)bits, (int)err);
}

static void producer_task(void *arg)
{
    (void)arg;
    const char *msg = "micro-rtos stream!";
    mrtos_task_delay_ms(10);
    mrtos_stream_write(&stream, msg, strlen(msg), MRTOS_WAIT_FOREVER);
    SAY("[prod  ] wrote %zu bytes to stream\n", strlen(msg));
}

static void consumer_task(void *arg)
{
    (void)arg;
    char rx[32];
    memset(rx, 0, sizeof(rx));
    mrtos_stream_read(&stream, rx, 18, MRTOS_WAIT_FOREVER);
    SAY("[cons  ] read: \"%s\"\n", rx);
}

static void worker_task(void *arg)
{
    (void)arg;
    for (int i = 0; i < 3; i++)
        mrtos_workq_process(&workq, MRTOS_WAIT_FOREVER);
    SAY("[worker] processed %lu work items\n", (unsigned long)work_done);
}

static void submitter_task(void *arg)
{
    (void)arg;
    mrtos_task_delay_ms(5);
    for (int i = 0; i < 3; i++)
        mrtos_workq_submit(&workq, work_hello, NULL, MRTOS_WAIT_FOREVER);
}

/* Simulator-only: prints diagnostics and ends the process.
 * On real hardware the scheduler runs forever instead. */
static void monitor_task(void *arg)
{
    (void)arg;
    mrtos_task_delay_ms(400);

    /* deferred ring logger: records are buffered (never blocking) and
     * printed on demand — here, and after any fault via the hook */
    static uint8_t logbuf[256];
    mrtos_log_init(logbuf, sizeof(logbuf));
    mrtos_log_ts(MRTOS_LOG_INFO, "monitor snapshot");
    mrtos_log_ts(MRTOS_LOG_WARN, "ring wraps when full, oldest dropped");
    mrtos_log(MRTOS_LOG_ERROR, "errors always recorded");
    mrtos_log_dump();

    /* ps-style task table: state, CPU share, stack watermarks */
    mrtos_task_dump();

    mrtos_stats_t s;
    mrtos_get_stats(&s);
    printf("[mon   ] uptime=%lu ms ticks=%lu switches=%lu tasks=%lu idle=%lu\n",
           (unsigned long)mrtos_uptime_ms(), (unsigned long)s.ticks,
           (unsigned long)s.switches, (unsigned long)s.tasks,
           (unsigned long)s.idle_ticks);

    /* power manager: tickless windows taken while tasks were blocked */
    mrtos_power_stats_t pw;
    mrtos_power_stats(&pw);
    printf("[power ] mode=%d tickless windows=%lu ticks slept=%lu (max %lu)\n",
           (int)mrtos_power_get_mode(), (unsigned long)pw.sleep_events,
           (unsigned long)pw.sleep_ticks, (unsigned long)pw.sleep_max);

    /* watchdog channels: the sensor task finished its batch at ~170 ms
     * and (deliberately) stopped kicking — the health scan flags it as
     * stalled, the expiry callback fires and the channel re-arms. A
     * real application would restart the producer or feed the hardware
     * watchdog here. The blink channel (window 400 ms) is still within
     * its window, so it reports healthy. */
    uint32_t expired = mrtos_wdt_check();
    printf("[wdt   ] channels=%lu expired=%lu stalls=%lu\n",
           (unsigned long)mrtos_wdt_count(), (unsigned long)expired,
           (unsigned long)demo_wdt_fires);
    mrtos_wdt_dump();

#if MRTOS_ENABLE_TRACE
    printf("[trace ] %lu scheduler events recorded; flight recorder:\n",
           (unsigned long)mrtos_trace_total());
    mrtos_trace_dump();
#else
    printf("[trace ] disabled in this build (make trace enables it)\n");
#endif

    /* heap integrity + CRC helpers */
    mrtos_mem_init();
    printf("[mem   ] heap integrity: %s\n",
           mrtos_mem_check(NULL) ? "OK" : "CORRUPT");
    printf("[crc   ] crc8=0x%02x crc16=0x%04x (\"micro-rtos\")\n",
           mrtos_crc8("micro-rtos", 10), mrtos_crc16("micro-rtos", 10));
    fflush(stdout);
    exit(0);
}

int main(void)
{
    printf("Micro-RTOS v%d.%d.%d demo (profile: "
#ifdef MRTOS_PROFILE_TINY
           "TINY"
#else
           "STD"
#endif
           ", %d tasks max, %u Hz tick)\n",
           MRTOS_VERSION_MAJOR, MRTOS_VERSION_MINOR, MRTOS_VERSION_PATCH,
           MRTOS_MAX_TASKS, (unsigned)MRTOS_TICK_RATE_HZ);

    mrtos_init();
    mrtos_mutex_init(&print_lock);
    mrtos_sem_init(&data_sem, 0);
    mrtos_event_init(&ready_event);
    mrtos_queue_init(&sensor_q, sensor_msg, sizeof(uint32_t), 2);
    mrtos_stream_init(&stream, stream_buf, sizeof(stream_buf));
    mrtos_workq_init(&workq);

    /* watchdog channels guard the demo pipelines without owning a
     * task slot: the sensor feed (kicked every 30 ms) and the timer
     * callback (kicked from scheduler context) */
    mrtos_wdt_register(&wdt_sensors, "sensors", MRTOS_MS_TO_TICKS(150),
                       MRTOS_WDT_F_RESET, sensors_stalled, NULL);
    mrtos_wdt_register(&wdt_blink, "blink", MRTOS_MS_TO_TICKS(400),
                       0, NULL, NULL);

    /* tickless idle: while every task is blocked, the idle task stops
     * the tick and sleeps up to the next deadline — delays and timers
     * still fire exactly on time */
    mrtos_power_set_mode(MRTOS_POWER_DEEP);

    mrtos_task_create(&t_blink,     "blink",  blink_task,     NULL, 1);
    mrtos_task_create(&t_sensor,    "sensor", sensor_task,    NULL, 2);
    mrtos_task_create(&t_agg,       "agg",    aggregator_task,NULL, 2);
    mrtos_task_create(&t_producer,  "prod",   producer_task,  NULL, 3);
    mrtos_task_create(&t_consumer,  "cons",   consumer_task,  NULL, 4);
    mrtos_task_create(&t_submitter, "submit", submitter_task, NULL, 4);
    mrtos_task_create(&t_worker,    "worker", worker_task,    NULL, 4);
    mrtos_task_create(&t_monitor,   "mon",    monitor_task,   NULL, 5);

    printf("--- scheduler on ---\n");
    mrtos_start();                              /* never returns */
    return 0;
}
