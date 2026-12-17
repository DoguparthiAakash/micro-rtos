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
- Kernel profiles: `MRTOS_PROFILE_STD` (8 tasks / 8 priorities) and
  `MRTOS_PROFILE_TINY` (4 tasks / 4 priorities / 384 B stacks / 100 Hz tick)

## Ports

| Port | Path | Status |
| --- | --- | --- |
| POSIX simulator (Linux/macOS, pthread handoff model) | `src/port/port_posix.c` | tested |
| ARM Cortex-M (M0/M3/M4/M7, PendSV + SysTick) | `src/port/port_cortex_m.c` | reference, bring-up notes inline |

Port contract (see `src/port/port.h`): context setup/dispatch/park, tick
source, critical sections, idle. A custom board only needs to implement
these six functions.

## Build and run

```sh
make test      # build + run automated test suite
make demo      # build + run the feature demo
make tiny      # build the whole suite with the TINY profile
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
src/kernel.c              scheduler, tasks, delays, notifications, hooks
src/sync.c                mutex (PI), semaphore, event group, cond var
src/queue.c               message queue, stream buffer, work queue
src/timer.c               software timers
src/port/port.h           port contract
src/port/port_posix.c     POSIX simulator port (tested)
src/port/port_cortex_m.c  Cortex-M port (reference)
tests/test_micro_rtos.c   automated test suite
examples/demo.c           feature demo
```

## License

MIT — see [LICENSE](LICENSE). Derived from TinyOS
(https://github.com/cmc-labo/tinyos-rtos); the shrink and new features
were written for Micro-RTOS.
