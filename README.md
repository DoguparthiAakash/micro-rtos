# Micro-RTOS

**Ultra-lightweight deterministic real-time kernel for 8/16/32-bit and legacy CPUs.**

Derived from [TinyOS](https://github.com/cmc-labo/tinyos-rtos) (MIT) and shrunk
to the core kernel — then extended with capabilities the original did not have
as part of its core: direct-to-task notifications, a deferred work queue, a
byte stream buffer, runtime hooks, scalable kernel profiles and fully static
memory (zero heap, zero dynamic allocation) — plus an execution trace
recorder, watchdog deadline channels, a tickless power manager, sticky
notifications and CRC utilities added in v1.2.

## Design goals

| Goal | How it is met |
| --- | --- |
| Minimal RAM/flash | Static TCB pool, per-profile sizing, no heap |
| Deterministic scheduling | Fixed-priority preemptive, round-robin within priority |
| Cheap/obsolete/DIY hardware | Kernel profile builds (TINY = 4 tasks / 384 B stacks), small HAL surface |
| Power efficiency | Idle hook + port idle (WFI on Cortex-M, usleep on POSIX) |
| Diagnostics | Task/system statistics, runtime hooks for tracing |
| Testability | Automated test suite on the POSIX simulator |

## Features

- Preemptive fixed-priority scheduler with round-robin time slicing
- Tasks: create (pre- or post-start), delay, yield, suspend/resume, exit
- Mutex with priority inheritance
- Counting semaphore, event groups (ALL/ANY/CLEAR_ON_EXIT), condition variables
- Message queue (fixed-size items, caller-owned static buffer)
- **Stream buffer** (byte ring, SPSC) — new
- **Work queue** (deferred execution) — new
- **Direct-to-task notifications** (fastest wake-up path, no queue overhead) — new
- Software timers (one-shot / auto-reload)
- **Runtime hooks**: `mrtos_hook_idle`, `mrtos_hook_tick`, `mrtos_hook_dispatch` — new
- Diagnostics: `mrtos_get_stats()` (ticks, context switches, idle time, tasks)
- **Compile-time hardware optimization**: hardware profiles, static kernel
  configuration assertions, branch-prediction hints on scheduler hot paths,
  wake-up jitter accounting (`mrtos_get_stats()` reports worst-case lateness) — new
- **Fault handling**: try/catch-style error unwinding
  (`MRTOS_TRY` / `MRTOS_CATCH` / `MRTOS_ENDTRY` / `mrtos_throw`), static
  frame pool, uncaught faults terminate only the offending task — new
- **Memory dumper & leak detection**: static heap with boundary-tag blocks,
  `mrtos_mem_alloc/free/calloc`, automatic coalescing + `mrtos_mem_defrag()`,
  `mrtos_mem_dump()` pool map, leak/peak/failed-alloc accounting — new
- **Fixed-block memory pool**: deterministic O(1) allocation from a caller-owned
  static buffer, intrusive free list (zero RAM overhead), ownership-checked
  free (foreign/misaligned/double-frees rejected), pressure high-water mark — new
- **Deferred ring logger**: crash-safe, never blocks the critical path; records
  are buffered in a static ring and printed only on `mrtos_log_dump()`; level
  filter, tick-stamped records, wrap/drop accounting — new
- **Stack guard & per-task accounting**: every stack pattern-filled with a
  bottom overflow canary, `mrtos_task_stack_free()` high-water mark, overflow
  flag, per-task runtime ticks, `mrtos_task_dump()` ps-style task report — new
- **Service manager**: named services with lifecycle states, heartbeat
  watchdog, automatic restart policy, registry dump — zero heap usage — new
- **Inter-device communication bus** (ESP-NOW-style): CRC-protected frames,
  publish/subscribe, peer tracking, broadcast — *disabled by default*,
  enabled with `-DMRTOS_ENABLE_NETBUS=1` — new
- **Execution trace recorder** (kernel flight recorder, opt-in) — new in v1.2
- **Watchdog channels** (deadline monitor for tasks, drivers and ISRs) — new in v1.2
- **Tickless power manager** (RUN/LIGHT/DEEP idle modes, opt-in) — new in v1.2
- **CRC utilities** (CRC-8/CRC-16-CCITT, zero tables) — new in v1.2
- **Sticky notifications** (a notify that lands before the wait is held,
  not lost) — fixed semantics in v1.2
- **Benchmark suite** (`make bench`: context switch, semaphore, queue,
  mutex, stream costs) — new in v1.2
- Kernel profiles: `MRTOS_PROFILE_STD` (8 tasks / 8 priorities) and
  `MRTOS_PROFILE_TINY` (4 tasks / 4 priorities / 384 B stacks / 100 Hz tick)

## Ports

| Port | Path | Status |
| --- | --- | --- |
| POSIX simulator (Linux/macOS, pthread handoff model) | `src/port/port_posix.c` | tested |
| ARM Cortex-M (M0/M3/M4/M7, PendSV + SysTick) | `src/port/port_cortex_m.c` | reference, bring-up notes inline |
| ESP32 / ESP32-S3 (Xtensa, IDF/FreeRTOS host mapping) | `src/port/port_esp32.c` | reference, mapping checklist inline |
| RISC-V RV32 (machine mode, CLINT mtime tick) | `src/port/port_riscv.c` | reference, trap-handler skeleton inline |
| AVR (ATmega328P/2560, Timer1 tick, cooperative switch) | `src/port/port_avr.c` | reference, RAM constraints noted inline |

Hardware targets are auto-detected at compile time (`__XTENSA__` → ESP32,
`__riscv` → RISC-V, `__AVR__` → AVR) or pinned with the `MRTOS_HW_*` flags
in `include/mrtos_config.h`.

Port contract (see `src/port/port.h`): context setup/dispatch/park, tick
source, critical sections, idle. A custom board only needs to implement
these six functions — plus, optionally, `port_stack_query()` for the stack
guard when tasks do not run on their TCB stack.

## Compile-time hardware optimization

`include/mrtos_config.h` resolves the entire hardware/timing configuration
at build time so the generated code matches the target exactly:

- **Hardware profiles** — `MRTOS_HW_POSIX` / `MRTOS_HW_CORTEX_M0` /
  `MRTOS_HW_CORTEX_M4` (auto-detected; pin one with `-D` to cross-build).
- **Static assertions** — impossible configurations (bad tick rate, too
  many priorities, undersized stacks) fail the *build*, not the bench.
- **Branch hints & hot-path attributes** — `MRTOS_LIKELY/UNLIKELY` and
  `MRTOS_HOT` on the scheduler loop, tick processing and ready-queue code.
- **Deterministic timing** — every timed wake-up records its lateness in
  ticks; `mrtos_get_stats()` returns `jitter_max` / `jitter_events` so you
  can prove the system reacts when expected (the test suite asserts a
  jitter budget of 10 ticks on the simulator; on real hardware it should
  stay at 0-1).
- **Optimization level** — `make` (default, `-O2`) or `make OPT=size`
  (`-Os` + section garbage collection) for footprint-critical builds.
- `mrtos_build_info()` reports the compiled configuration at runtime.

## Fault handling (try/catch)

```c
MRTOS_TRY {
    parse_packet(buf);          /* any call depth may throw */
    MRTOS_VERIFY(len <= MAX);   /* assert-style check */
} MRTOS_CATCH (e) {
    log_fault(e);               /* e = mrtos_err_t thrown code */
    if (fatal) mrtos_throw(e);  /* rethrow to the enclosing handler */
} MRTOS_ENDTRY;
```

Frames come from a static pool (`MRTOS_TRY_DEPTH` per task) — no heap, no
allocation, deterministic. An uncaught throw calls the installable
`mrtos_hook_uncaught` pointer and then terminates *only the offending
task*, so a buggy task cannot take the kernel down. Frames are released
automatically when a task exits. Do not leave a `MRTOS_TRY` block via
`return`/`break` on the success path (the frame would leak until task exit).

## Memory dumper & leak detection

The kernel core is fully static; `src/memtrack.c` adds an optional
allocator for runtime buffers:

```c
mrtos_mem_init();
char *buf = mrtos_mem_alloc(256);   /* first-fit, 8-byte aligned     */
mrtos_mem_free(buf);                /* immediate coalescing          */
mrtos_mem_defrag();                 /* merge all adjacent free blocks */
mrtos_mem_dump();                   /* full pool map + accounting    */
```

`mrtos_mem_dump()` prints every block (used/free, size, offset), the
allocation counters (allocs, frees, peak usage, failed allocations) and an
explicit `LEAKS DETECTED` / `no leaks` verdict via `mrtos_mem_leak_count()`.
Output goes through the weak `mrtos_dbg_print()` — override it to route
to UART/RTT on bare metal. Pool size is `MRTOS_HEAP_SIZE` (4 KB STD /
1 KB TINY by default; override with `-D`).

## Fixed-block memory pool

`src/pool.c` adds deterministic O(1) allocation of *fixed-size* blocks from
a caller-owned static buffer — the right tool for ISR message slots, packet
buffers and driver buffers where the general heap is too slow or
non-deterministic:

```c
static mrtos_pool_t      pool;
static uint8_t           poolbuf[8 * 32];    /* 8 blocks of 32 bytes      */

mrtos_pool_init(&pool, poolbuf, sizeof(poolbuf), 32);
msg_t *m = mrtos_pool_alloc(&pool);          /* NULL when exhausted       */
mrtos_pool_free(&pool, m);                   /* ownership-checked         */

if (mrtos_pool_min_free(&pool) == 0)         /* worst-case pressure seen  */
    resize_pool();                           /* your call                 */
```

The free list is intrusive (the first word of each free block stores the
next pointer), so a pool costs zero RAM beyond the buffer itself.
`mrtos_pool_free()` validates ownership — foreign pointers, misaligned
addresses and double-frees are rejected with `MRTOS_ERR_INVALID_PARAM` —
and allocation/free are ISR-safe via kernel critical sections.
`mrtos_pool_min_free()` reports the worst-case pressure high-water mark so
you can size pools from evidence, not guesses.

## Deferred ring logger

`src/log.c` records diagnostics without ever blocking the critical path:
lines are formatted into a caller-owned static ring and printed only when
`mrtos_log_dump()` is called — typically after a fault or on demand, so a
slow UART never stalls a hot path:

```c
static uint8_t logbuf[512];                  /* 4 records x 128 B         */

mrtos_log_init(logbuf, sizeof(logbuf));
mrtos_log_set_level(MRTOS_LOG_INFO);         /* drop DEBUG at record time */
mrtos_log_ts(MRTOS_LOG_INFO, "sensor %u = %d mV", id, mv);   /* stamped  */
mrtos_log(MRTOS_LOG_ERROR, "crc fail on frame %u", seq);

mrtos_log_dump();                            /* print ring, oldest first  */
```

Records carry a severity tag (DBG/INF/WRN/ERR) and, with `mrtos_log_ts`, a
tick stamp for post-mortem timing correlation. A full ring wraps around and
counts the dropped records (`mrtos_log_dropped()`, `mrtos_log_total()`), so
the dump always shows the *most recent* history. ISR-safe via kernel
critical sections, zero heap.

## Stack guard & per-task accounting

Every task stack is filled with `MRTOS_STACK_FILL_WORD` at creation and
carries a `MRTOS_STACK_CANARY_WORD` sentinel at its bottom. The watermark
counts never-touched bytes — the classic high-water answer to "how big
must my stacks really be?" — and the canary flags a stack that grew past
its end:

```c
printf("free: %zu of %zu B\n",
       mrtos_task_stack_free(task), mrtos_task_stack_size(task));
if (mrtos_task_stack_overflowed(task)) panic();

/* per-task CPU accounting (ticks held while dispatched): */
uint32_t ran = mrtos_task_runtime_ticks(task);

/* ps-style report over all live tasks + idle: */
mrtos_task_dump();
```

`mrtos_task_dump()` prints name, state, priority, context switches, CPU
share and the stack watermark for every live task, e.g.:

```
task dump @ tick 400
name        state     p   switch  cpu% stack used/total note
mon         RUN       5        2    0% 12296/262144 B
idle        READY     7      393  100% 10360/262144 B
```

Stack measurement is port-aware: the reference ports (Cortex-M, ESP32,
RISC-V, AVR) measure the task's own TCB stack via the pattern + canary;
the POSIX simulator overrides the `port_stack_query()` hook to report the
real host-stack usage of each task's pthread (high-water mark, since
written bytes stay written). A port may return false to fall back to the
TCB-stack scan.

## Service manager

A *service* is a named task with a lifecycle and a health contract — the
management layer for building robust multi-service firmware:

```c
static mrtos_svc_t  svc_log;
static mrtos_tcb_t  tcb_log;            /* caller-owned static TCB */

static void logger(void *arg) {
    mrtos_svc_t *self = arg;
    for (;;) {
        mrtos_svc_heartbeat(self);      /* health contract */
        /* ... flush log buffers ... */
        mrtos_task_delay_ms(20);
    }
}

mrtos_svc_register(&svc_log, "logger", &tcb_log, logger, &svc_log, 3,
                   MRTOS_MS_TO_TICKS(200), MRTOS_SVC_F_AUTO_RESTART);
mrtos_svc_start(&svc_log);

/* periodic health scan (monitor task / tick hook): */
if (mrtos_svc_check_health()) /* a stalled service was flagged/restarted */;
```

`mrtos_svc_check_health()` scans the registry; any RUNNING service that
missed its heartbeat window is marked `FAULTED` and — with the
`MRTOS_SVC_F_AUTO_RESTART` flag — restarted, with the restart count kept
for diagnostics. Start/stop are cheap suspend/resume operations, so no
task-pool slots churn. `mrtos_svc_dump()` prints the whole registry
(state, last beat, window, restarts). Zero heap usage; works on TINY.

## Execution trace recorder

`src/trace.c` is the kernel's flight recorder. Build with
`-DMRTOS_ENABLE_TRACE=1` (`make trace`) and the scheduler's hot paths
report create / dispatch / block / wake / timeout / exit events into a
static ring of `MRTOS_TRACE_DEPTH` records:

```c
mrtos_trace_reset();
/* ... run ... */
mrtos_trace_dump();          /* causal history, oldest first          */
printf("total=%u dropped=%u\n", mrtos_trace_total(), mrtos_trace_dropped());
```

A full ring overwrites the oldest records and counts the drops, so the
dump always shows the most recent history — typically the moments right
before a fault. Records are written under the kernel critical section,
so they stay consistent from task, scheduler and ISR contexts.
Disabled builds pay zero RAM and zero CPU: the trace points compile to
no-ops and stub APIs keep applications linking.

## Watchdog channels

Complementary to the service manager: channels guard ISRs, driver
queues, sensor polls — code paths that have no TCB:

```c
static mrtos_wdt_t  wdt;

static void wdt_expired(mrtos_wdt_t *w, void *arg) { /* recover/log */ }

mrtos_wdt_register(&wdt, "sensor", MRTOS_MS_TO_TICKS(200),
                   MRTOS_WDT_F_RESET, wdt_expired, NULL);

/* owner, every cycle: */
mrtos_wdt_kick(&wdt);

/* periodic health scan (monitor task / tick hook): */
if (mrtos_wdt_check()) /* a deadline was missed; callbacks already ran */;
```

Expired channels are re-armed inside the scan (no repeat firing); the
`MRTOS_WDT_F_RESET` callback runs after the scan released the lock, so
it may call back into the kernel. `MRTOS_WDT_F_ONESHOT` latches the
fault: the channel leaves the registry after its first expiry.
Kicks are ISR-safe, tick arithmetic is wrap-safe, zero heap.

## Power manager (tickless idle)

Opt-in (`-DMRTOS_ENABLE_TICKLESS=1`; the POSIX port implements the
required `port_sleep_ticks()`): the idle task stops the tick source for
bounded windows while deadlines and timers stay exact:

```c
mrtos_power_set_mode(MRTOS_POWER_LIGHT);   /* short tickless windows */
mrtos_power_set_mode(MRTOS_POWER_DEEP);    /* long windows           */
mrtos_power_set_mode(MRTOS_POWER_RUN);     /* periodic tick as before */

mrtos_power_stats_t ps;
mrtos_power_stats(&ps);   /* sleep_events / sleep_ticks / sleep_max */
```

The manager asks the kernel for the next deadline (delayed tasks,
blocking timeouts) and the timer module for the earliest expiry, sleeps
up to that point — never past an event already due — and credits the
ticks the port reports as slept, so wakes and timers fire exactly on
time and the jitter accounting keeps working across windows. Ports that
cannot stop their tick source return 0 and the manager never takes a
window. Disabled builds use the kernel's weak no-op — zero overhead.

## CRC utilities

```c
uint8_t  c8  = mrtos_crc8(buf, len);    /* CRC-8 poly 0x07 (netbus) */
uint16_t c16 = mrtos_crc16(buf, len);   /* CRC-16/CCITT-FALSE       */
```

Bit-at-a-time implementations: zero tables, zero heap, a handful of
code bytes — suitable for every profile including TINY.
`check("123456789")` is `0xF4` (CRC-8) and `0x29B1` (CRC-16).

## Benchmarks

```sh
make bench
```

Measures the scheduler and IPC primitive costs on the POSIX simulator:
context switch (notification round-trip), semaphore post+wait round
trip, queue send+recv, uncontended mutex lock+unlock and stream
throughput. Host-relative numbers — meant for comparing primitives and
catching regressions.

## Inter-device communication bus (opt-in, OFF by default)

Devices running micro-rtos can talk to each other ESP-NOW-style over any
byte transport you provide (UART, SPI, CAN, ESP-NOW, or sockets in the
simulator). Frames are small and CRC-8 protected:

```
[ dst | src | type | seq | len | crc | payload ... ]
```

```c
/* compile with: make net   (adds -DMRTOS_ENABLE_NETBUS=1) */

static mrtos_err_t uart_send(const uint8_t *raw, size_t len, void *ctx) {
    uart_write(raw, len);               /* your transport */
    return MRTOS_OK;
}

mrtos_bus_t bus;
mrtos_bus_link_t link = { uart_send, NULL };
mrtos_bus_init(&bus, NODE_ID_ME, &link);
mrtos_bus_subscribe(&bus, MSG_TELEMETRY, on_telemetry, NULL);

mrtos_bus_send(&bus, NODE_ID_OTHER, MSG_TELEMETRY, &sample, sizeof(sample));
mrtos_bus_send(&bus, MRTOS_BUS_BROADCAST, MSG_TIME_SYNC, &t, sizeof(t));

/* transport RX path (task context): */
mrtos_bus_rx_frame(&bus, raw, len);
```

Features: publish/subscribe by frame type, unicast or broadcast delivery,
peer tracking with last-seen ticks (`mrtos_bus_peer`, `mrtos_bus_prune_peers`),
CRC error / drop counters, `mrtos_bus_dump()` report. All state is static
(peer table 8 nodes, 4 subscriptions, 64-byte payloads — all configurable
via `MRTOS_BUS_*` in `mrtos_config.h`). **The feature is compiled out
entirely unless `-DMRTOS_ENABLE_NETBUS=1`** — disabled builds expose only
stubs that return `MRTOS_ERR_NOT_INITIALIZED`, so nothing lands on the
device unless you ask for it.

## Build and run

```sh
make test      # build + run automated test suite (79 checks)
make demo      # build + run the feature demo
make bench     # build + run the microbenchmark suite
make tiny      # build the whole suite with the TINY profile
make trace     # test suite with trace recorder + tickless idle enabled
make size      # size-optimized build (-Os, dead-code stripped)
make net       # test suite with the inter-device bus enabled (opt-in)
make clean
```

Every push and pull request runs the full matrix (default, demo, bench,
TINY, trace, netbus, size, plus an ASan/UBSan build) in GitHub Actions
(`.github/workflows/ci.yml`); the trace build runs 91 checks.

## Example

```c
static mrtos_tcb_t  task;
static mrtos_sem_t  sem;

static void worker(void *arg) {
    for (;;) {
        mrtos_sem_wait(&sem, MRTOS_WAIT_FOREVER);
        mrtos_hook_idle();          /* your hook, if overridden */
        /* ... work ... */
    }
}

int main(void) {
    mrtos_init();
    mrtos_sem_init(&sem, 0);
    mrtos_task_create(&task, "worker", worker, NULL, 2);
    mrtos_start();                  /* never returns */
}
```

## Repository layout

```
include/micro_rtos.h      public API (single header)
include/mrtos_config.h    HW profiles, optimization knobs, static assertions
src/kernel.c              scheduler, tasks, delays, notifications, hooks,
                          stack guard, per-task accounting, task dump
src/sync.c                mutex (PI), semaphore, event group, cond var
src/queue.c               message queue, stream buffer, work queue
src/timer.c               software timers
src/fault.c               try/catch fault handling (static frame pool)
src/memtrack.c            static heap, memory dumper, leak detection
src/pool.c                fixed-block memory pool (deterministic O(1))
src/log.c                 deferred ring logger (crash-safe diagnostics)
src/service.c             service manager: lifecycle, heartbeat, restart
src/trace.c               execution trace recorder (opt-in, off by default)
src/watchdog.c            watchdog deadline channels
src/power.c               tickless idle power manager (opt-in)
src/crc.c                 CRC-8 / CRC-16-CCITT utilities
src/netbus.c              inter-device bus (opt-in, off by default)
src/port/port.h           port contract (+ optional stack query hook)
src/port/port_posix.c     POSIX simulator port (tested)
src/port/port_cortex_m.c  Cortex-M port (reference)
src/port/port_esp32.c     ESP32/S3 port (reference, IDF mapping)
src/port/port_riscv.c     RISC-V RV32 port (reference)
src/port/port_avr.c       AVR port (reference)
tests/test_micro_rtos.c   automated test suite
examples/demo.c           feature demo
examples/bench.c          microbenchmark suite (make bench)
```

## License

MIT — see [LICENSE](LICENSE). Derived from TinyOS
(https://github.com/cmc-labo/tinyos-rtos); the shrink and new features
were written for Micro-RTOS.
