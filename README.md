# Micro-RTOS

**Ultra-lightweight deterministic real-time kernel for 8/16/32-bit and legacy CPUs.**

Derived from [TinyOS](https://github.com/cmc-labo/tinyos-rtos) (MIT) and shrunk
to the core kernel — then extended with capabilities the original did not have
as part of its core: direct-to-task notifications, a deferred work queue, a
byte stream buffer, runtime hooks, scalable kernel profiles and fully static
memory (zero heap, zero dynamic allocation).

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
these six functions.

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
make test      # build + run automated test suite (35 checks)
make demo      # build + run the feature demo
make tiny      # build the whole suite with the TINY profile
make size      # size-optimized build (-Os, dead-code stripped)
make net       # test suite with the inter-device bus enabled (opt-in)
make clean
```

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
src/kernel.c              scheduler, tasks, delays, notifications, hooks
src/sync.c                mutex (PI), semaphore, event group, cond var
src/queue.c               message queue, stream buffer, work queue
src/timer.c               software timers
src/fault.c               try/catch fault handling (static frame pool)
src/memtrack.c            static heap, memory dumper, leak detection
src/service.c             service manager: lifecycle, heartbeat, restart
src/netbus.c              inter-device bus (opt-in, off by default)
src/port/port.h           port contract
src/port/port_posix.c     POSIX simulator port (tested)
src/port/port_cortex_m.c  Cortex-M port (reference)
src/port/port_esp32.c     ESP32/S3 port (reference, IDF mapping)
src/port/port_riscv.c     RISC-V RV32 port (reference)
src/port/port_avr.c       AVR port (reference)
tests/test_micro_rtos.c   automated test suite
examples/demo.c           feature demo
```

## License

MIT — see [LICENSE](LICENSE). Derived from TinyOS
(https://github.com/cmc-labo/tinyos-rtos); the shrink and new features
were written for Micro-RTOS.
