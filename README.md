# Micro-RTOS

**Ultra-lightweight deterministic real-time kernel for 8/16/32-bit and legacy CPUs.**

Derived from [TinyOS](https://github.com/cmc-labo/tinyos-rtos) (MIT) and shrunk
to the core kernel — then extended with capabilities the original did not have
as part of its core: direct-to-task notifications, a deferred work queue, a
byte stream buffer, runtime hooks, scalable kernel profiles, fully static
memory (zero heap, zero dynamic allocation), tickless low-power idle, a heap
integrity checker, watchdog channels and an execution trace recorder.

## Design goals

| Goal | How it is met |
| --- | --- |
| Minimal RAM/flash | Static TCB pool, per-profile sizing, no heap |
| Deterministic scheduling | Fixed-priority preemptive, round-robin within priority |
| Cheap/obsolete/DIY hardware | Kernel profile builds (TINY = 4 tasks / 384 B stacks), small HAL surface |
| Power efficiency | Tickless idle (RUN/LIGHT/DEEP), idle hook + port idle (WFI on Cortex-M, usleep on POSIX) |
| Diagnostics | Task/system statistics, runtime hooks, execution trace recorder, heap integrity checker |
| Testability | Automated test suite on the POSIX simulator, microbenchmarks for primitive costs |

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
- **Tickless idle & power modes** (`mrtos_power_set_mode()`): RUN / LIGHT / DEEP,
  the idle task stops the tick and sleeps to the next deadline, slept ticks are
  credited on wake — new
- **Heap integrity checker** (`mrtos_mem_check()`): header-chain walk,
  coalescing + accounting cross-checks, catches payload overruns — new
- **CRC utilities** (`mrtos_crc8()` / `mrtos_crc16()`): zero-table checksums for
  payloads and frames, same CRC-8 the bus uses — new
- **Watchdog channels** (`mrtos_wdt_*`): named deadline contracts with ISR-safe
  kicks, health scan, expiry callbacks, one-shot latching — new
- **Execution trace recorder** (opt-in `-DMRTOS_ENABLE_TRACE=1`): scheduler
  flight recorder (create/dispatch/block/wake/timeout/exit) in a static ring — new
- **Microbenchmark suite** (`make bench`): context-switch latency, semaphore
  round-trip, queue/mutex/stream costs — new
- **Stack guard & per-task accounting**: every stack pattern-filled with a
  bottom overflow canary, `mrtos_task_stack_free()` high-water mark, overflow
  flag, per-task runtime ticks, `mrtos_task_dump()` ps-style task report — new
- **Service manager**: named services with lifecycle states, heartbeat
  watchdog, automatic restart policy, registry dump — zero heap usage — new
- **Inter-device communication bus** (ESP-NOW-style): CRC-protected frames,
  publish/subscribe, peer tracking, broadcast — *disabled by default*,
  enabled with `-DMRTOS_ENABLE_NETBUS=1` — new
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
guard when tasks do not run on their TCB stack, and `port_sleep_ticks()`
for tickless low-power sleep (a board that keeps its tick running simply
gets the weak default, which never suppresses).

## Compile-time hardware optimization

`include/mrtos_config.h` resolves the entire hardware/timing configuration
at build time so the generated code matches the target exactly:

- **Hardware profiles** — `MRTOS_HW_POSIX` / `MRTOS_HW_CORTEX_M0` /
  `MRTOS_HW_CORTEX_M4` (auto-detected; pin one with `-D` to cross-build).
- **Static assertions** — impossible configurations (bad tick rate, too
  many priorities, undersized stacks, inverted tickless bounds) fail the
  *build*, not the bench.
- **Branch hints & hot-path attributes** — `MRTOS_LIKELY/UNLIKELY` and
  `MRTOS_HOT` on the scheduler loop, tick processing and ready-queue code.
- **Deterministic timing** — every timed wake-up records its lateness in
  ticks; `mrtos_get_stats()` returns `jitter_max` / `jitter_events` so you
  can prove the system reacts when expected (the test suite asserts a
  jitter budget of 10 ticks on the simulator; on real hardware it should
  stay at 0-1, including across tickless windows).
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

### Heap integrity checker

`mrtos_mem_check()` walks the whole pool and verifies the invariants the
allocator maintains:

- every block header (magic, bounds) and an exact chain tiling of the pool —
  a payload overrun that clobbered the next header is caught here;
- the coalescing invariant (no two adjacent free blocks);
- the accounting cross-check: used bytes and outstanding allocations must
  match the counters (double-free drift, silent leaks).

```c
mrtos_mem_health_t h;
if (!mrtos_mem_check(&h))
    panic();                       /* h.errors, h.first_bad_offset ...   */
```

It returns `false` and fills the report (error count, block/byte totals,
offset of the first corrupt header) so a watchdog or service can trigger
a dump and recovery. Zero cost unless called.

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

## Execution trace recorder (opt-in, OFF by default)

`src/trace.c` is the kernel's flight recorder: every scheduler event — task
create, dispatch, block, wake, timeout and exit — is stamped with the tick
and buffered in a static ring. After a fault (or on demand) the ring answers
"what exactly was the kernel doing right before this?":

```sh
make trace                    # build + run the test suite with tracing on
# or: make test TRACE=1, or add -DMRTOS_ENABLE_TRACE=1 to your build
```

```c
mrtos_trace_dump();           /* oldest first, with tick deltas:      */
```

```
trace: 40 record(s) (ring 128, dropped 0)
seq    tick    delta  event     task
28     2649    2      WAKE      tracer
29     2649    0      DISPATCH  tracer
30     2663    14     BLOCK     beater
31     2665    2      TIMEOUT   runner
```

A full ring overwrites the oldest records and counts the drops
(`mrtos_trace_dropped()`), so the dump always shows the most recent history.
Records are written under the kernel critical section (task, scheduler and
ISR contexts are all safe). **The feature compiles to zero code and zero RAM
unless the build flag is set** — the trace points become `((void)0)` and
`src/trace.c` only keeps stubs so applications still link.

## Watchdog channels

A watchdog channel is a named deadline contract for anything that must make
progress — a task, an ISR-driven driver, a sensor poll. The owner kicks the
channel periodically; a health scan detects any channel that missed its
window, fires its expiry callback, re-arms it and keeps the expiry count:

```c
static mrtos_wdt_t  wdt_sensors;
static mrtos_wdt_t  wdt_hw;

/* expiry callback: restart the producer / feed the hardware watchdog */
static void sensors_stalled(mrtos_wdt_t *w, void *arg) { reset_sensor(); }

mrtos_wdt_register(&wdt_sensors, "sensors", MRTOS_MS_TO_TICKS(150),
                   MRTOS_WDT_F_RESET, sensors_stalled, NULL);
mrtos_wdt_register(&wdt_hw, "hwfeed", MRTOS_MS_TO_TICKS(200), 0, NULL, NULL);

/* from tasks, ISRs or timer callbacks — critical-section guarded: */
mrtos_wdt_kick(&wdt_sensors);

/* periodic health scan (monitor task or tick hook): */
if (mrtos_wdt_check()) /* n channels expired this scan */;

mrtos_wdt_remaining(&wdt_hw);    /* ticks left before expiry           */
mrtos_wdt_dump();                /* channel table: window, kick, left, */
                                 /* expiries, flags                    */
```

`MRTOS_WDT_F_ONESHOT` latches the channel after its first expiry — a fault
stays visible until something re-registers it. Kicks are safe from any
context that can enter the kernel critical section (including ISRs and
scheduler-context timer callbacks); tick arithmetic is wrap-safe. Channels
guard code paths *without* a TCB — the complement to the service manager,
which manages tasks. Zero heap: the caller owns the static `mrtos_wdt_t`,
and the registry holds up to `MRTOS_WDT_CHANNELS` (4 TINY / 8 STD) channels.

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

## Power management (tickless idle)

Battery-powered boards spend most of their life idle — and in the RUN mode
the kernel still interrupts every tick to do nothing. With the power
manager the idle task instead stops the tick source and sleeps until the
next timed event (delayed task, blocking timeout or software timer); the
slept ticks are credited in one step on wake, so deadlines and timers
still fire exactly on time and the jitter accounting keeps working:

```c
mrtos_power_set_mode(MRTOS_POWER_DEEP);  /* RUN (default) / LIGHT / DEEP */

mrtos_power_stats_t ps;
mrtos_power_stats(&ps);                  /* windows, ticks slept, max */
```

| Mode | Behavior |
| --- | --- |
| `MRTOS_POWER_RUN` | periodic tick, no suppression (default — zero change) |
| `MRTOS_POWER_LIGHT` | tickless, window capped at `MRTOS_TICKLESS_LIGHT_MAX` (4 ticks) for fast average wake-up |
| `MRTOS_POWER_DEEP` | tickless, window up to the next deadline or `MRTOS_TICKLESS_MAX_SLEEP` |

The mechanism is port-mediated: `port_sleep_ticks()` (weak default returns 0
= no suppression) stops the tick, sleeps, restarts it and reports the whole
ticks slept. The POSIX port implements it; on a Cortex-M it maps to
SysTick-off + `WFI` on an LPTIM/RTC deadline; on AVR to Timer1-off +
`sleep_cpu()`.

## CRC utilities

Tiny bit-at-a-time checksums for sensor payloads, configuration blocks and
bus frames — zero tables, zero heap, a handful of code bytes:

```c
uint8_t  c8  = mrtos_crc8(buf, len);    /* poly 0x07, init 0x00          */
uint16_t c16 = mrtos_crc16(buf, len);   /* CRC-16/CCITT-FALSE            */
```

`mrtos_crc8()` is the same CRC the inter-device bus protects its frames
with. Standard check values: `"123456789"` -> CRC-8 `0xF4`,
CRC-16/CCITT-FALSE `0x29B1` (both asserted by the test suite).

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
make test      # build + run automated test suite (91 checks)
make demo      # build + run the feature demo
make bench     # build + run the microbenchmark suite
make tiny      # build the whole suite with the TINY profile
make size      # size-optimized build (-Os, dead-code stripped)
make net       # test suite with the inter-device bus enabled (opt-in)
make trace     # test suite with the execution trace recorder (opt-in)
make clean
```

## Microbenchmarks

`make bench` builds and runs `examples/bench.c`, which measures the cost of
the scheduler and IPC primitives on the simulator:

```
operation                                        cost
context switch (notify round-trip)            9562 ns/sw
semaphore post+wait round-trip               17940 ns/trip
queue send+recv (4 B item)                    2326 ns/item
mutex lock+unlock (uncontended)                 42 ns/op
stream write+read (128 B chunks)             34915 ns/KiB
```

Ping-pong benchmarks hand the CPU back and forth through the primitive under
test (one park + one dispatch per switch); throughput benchmarks time the
producer-side loop of a producer/consumer pair. Figures are host-relative —
use them to compare primitives against each other and to catch regressions,
not as absolute hardware numbers. On a real port the same structure applies
with cycle-counter timing.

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
    mrtos_power_set_mode(MRTOS_POWER_DEEP);   /* tickless idle */
    mrtos_start();                  /* never returns */
}
```

## Repository layout

```
include/micro_rtos.h      public API (single header)
include/mrtos_config.h    HW profiles, optimization knobs, static assertions
src/kernel.c              scheduler, tasks, delays, notifications, hooks,
                          stack guard, per-task accounting, task dump,
                          tickless deadline/credit support
src/sync.c                mutex (PI), semaphore, event group, cond var
src/queue.c               message queue, stream buffer, work queue
src/timer.c               software timers (+ next-deadline query)
src/fault.c               try/catch fault handling (static frame pool)
src/memtrack.c            static heap, memory dumper, leak detection,
                          integrity checker
src/pool.c                fixed-block memory pool (deterministic O(1))
src/log.c                 deferred ring logger (crash-safe diagnostics)
src/service.c             service manager: lifecycle, heartbeat, restart
src/netbus.c              inter-device bus (opt-in, off by default)
src/power.c               power manager: tickless idle, RUN/LIGHT/DEEP modes
src/crc.c                 CRC-8 / CRC-16 checksum utilities
src/trace.c               execution trace recorder (opt-in flight recorder)
src/watchdog.c            watchdog channels: deadline monitor, expiry cb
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
