/*
 * Micro-RTOS — compile-time configuration & hardware optimization layer.
 *
 * Everything here is resolved at compile time so that the generated code
 * matches the target hardware exactly:
 *   - hardware profile auto-detection (POSIX sim / Cortex-M0 / M4)
 *   - branch-prediction hints and hot-path attributes on the scheduler
 *   - static assertions that reject invalid kernel configurations early
 *   - sizing defaults for the try/catch stack and the static heap
 *   - deterministic timing policy (tick rate / jitter accounting)
 *
 * Applications may define MRTOS_HW_* before including micro_rtos.h to
 * pin the hardware target explicitly.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef MRTOS_CONFIG_H
#define MRTOS_CONFIG_H

/* ------------------------------------------------------------------ */
/* Hardware profile: auto-detect when not pinned by the application    */
/* ------------------------------------------------------------------ */
#if !defined(MRTOS_HW_POSIX) && !defined(MRTOS_HW_CORTEX_M4) && \
    !defined(MRTOS_HW_CORTEX_M0) && !defined(MRTOS_HW_ESP32) && \
    !defined(MRTOS_HW_RISCV) && !defined(MRTOS_HW_AVR)
#if defined(__XTENSA__) || defined(CONFIG_IDF_TARGET_ESP32) || defined(CONFIG_IDF_TARGET_ESP32S3)
#define MRTOS_HW_ESP32 1
#elif defined(__riscv)
#define MRTOS_HW_RISCV 1
#elif defined(__AVR__)
#define MRTOS_HW_AVR 1
#elif defined(__linux__) || defined(__APPLE__) || defined(__unix__) || defined(_WIN32)
#define MRTOS_HW_POSIX 1
#else
/* bare-metal default: assume an ARMv7-M class core */
#define MRTOS_HW_CORTEX_M4 1
#endif
#endif

#if defined(MRTOS_HW_CORTEX_M4)
#define MRTOS_HW_NAME       "cortex-m4"
#define MRTOS_HW_WORD_BYTES 4
#define MRTOS_HW_UNALIGNED_ACCESS 0    /* keep alignment, CMSIS-safe    */
#elif defined(MRTOS_HW_CORTEX_M0)
#define MRTOS_HW_NAME       "cortex-m0"
#define MRTOS_HW_WORD_BYTES 4
#define MRTOS_HW_UNALIGNED_ACCESS 0
#elif defined(MRTOS_HW_ESP32)
#define MRTOS_HW_NAME       "esp32"
#define MRTOS_HW_WORD_BYTES 4
#define MRTOS_HW_UNALIGNED_ACCESS 1
#elif defined(MRTOS_HW_RISCV)
#define MRTOS_HW_NAME       "riscv"
#define MRTOS_HW_WORD_BYTES 4
#define MRTOS_HW_UNALIGNED_ACCESS 0
#elif defined(MRTOS_HW_AVR)
#define MRTOS_HW_NAME       "avr"
#define MRTOS_HW_WORD_BYTES 2
#define MRTOS_HW_UNALIGNED_ACCESS 1
#else
#define MRTOS_HW_NAME       "posix-sim"
#define MRTOS_HW_WORD_BYTES (int)sizeof(void *)
#define MRTOS_HW_UNALIGNED_ACCESS 1
#endif

/* ------------------------------------------------------------------ */
/* Feature switches (opt-in features are OFF by default)               */
/* ------------------------------------------------------------------ */
/* Inter-device communication bus (ESP-NOW-style): peer devices, CRC-
 * protected frames, pub/sub callbacks. Disabled by default; enable
 * with -DMRTOS_ENABLE_NETBUS=1. */
#ifndef MRTOS_ENABLE_NETBUS
#define MRTOS_ENABLE_NETBUS 0
#endif

/* (Bus types are always defined in micro_rtos.h; only the code is
 * compiled out when the feature is disabled.) */
#ifndef MRTOS_BUS_MAX_NODES
#define MRTOS_BUS_MAX_NODES     8       /* known peer devices            */
#endif
#ifndef MRTOS_BUS_MAX_SUBS
#define MRTOS_BUS_MAX_SUBS      4       /* rx subscriptions per device   */
#endif
#ifndef MRTOS_BUS_MAX_PAYLOAD
#define MRTOS_BUS_MAX_PAYLOAD   64      /* bytes per frame payload       */
#endif

/* Service manager (always available; zero heap usage). */
#ifndef MRTOS_MAX_SERVICES
#ifdef MRTOS_PROFILE_TINY
#define MRTOS_MAX_SERVICES 4
#else
#define MRTOS_MAX_SERVICES 8
#endif
#endif

#define MRTOS_SVC_F_AUTO_RESTART 0x01   /* health check restarts faults  */

/* Execution trace recorder (opt-in, OFF by default): the kernel's
 * flight recorder. Enable with -DMRTOS_ENABLE_TRACE=1; the scheduler
 * then reports create/dispatch/block/wake/timeout/exit events into a
 * static ring of MRTOS_TRACE_DEPTH records. Disabled builds pay zero
 * RAM and zero CPU — the trace points compile to no-ops. */
#ifndef MRTOS_ENABLE_TRACE
#define MRTOS_ENABLE_TRACE 0
#endif
#ifndef MRTOS_TRACE_DEPTH
#ifdef MRTOS_PROFILE_TINY
#define MRTOS_TRACE_DEPTH 16
#else
#define MRTOS_TRACE_DEPTH 32
#endif
#endif

/* Watchdog channels (deadline monitor for tasks, drivers and ISRs;
 * always available). The caller owns the static mrtos_wdt_t; the
 * registry is an intrusive list capped by MRTOS_WDT_CHANNELS. */
#ifndef MRTOS_WDT_CHANNELS
#ifdef MRTOS_PROFILE_TINY
#define MRTOS_WDT_CHANNELS 4
#else
#define MRTOS_WDT_CHANNELS 8
#endif
#endif

#define MRTOS_WDT_F_RESET   0x01        /* call the callback on expiry   */
#define MRTOS_WDT_F_ONESHOT 0x02        /* latch: disable after 1st fire */

/* Tickless idle / power manager (opt-in, OFF by default): the idle task
 * stops the tick source for bounded windows (LIGHT / DEEP modes) while
 * deadlines and timer expiries keep firing exactly on time. Enable with
 * -DMRTOS_ENABLE_TICKLESS=1; the port must implement port_sleep_ticks().
 * Disabled builds use the kernel's weak no-op — zero overhead. */
#ifndef MRTOS_ENABLE_TICKLESS
#define MRTOS_ENABLE_TICKLESS 0
#endif
#ifndef MRTOS_TICKLESS_MAX_SLEEP
#define MRTOS_TICKLESS_MAX_SLEEP 1000   /* DEEP: max ticks per window    */
#endif
#ifndef MRTOS_TICKLESS_LIGHT_MAX
#define MRTOS_TICKLESS_LIGHT_MAX 50     /* LIGHT: max ticks per window   */
#endif
#ifndef MRTOS_TICKLESS_MIN_SLEEP
#define MRTOS_TICKLESS_MIN_SLEEP 3      /* skip windows shorter than this */
#endif

/* Milliseconds -> kernel ticks, rounded up (profile-aware: 100 Hz TINY
 * vs 1000 Hz STD give different tick counts for the same delay). */
#define MRTOS_MS_TO_TICKS(ms) \
    ((uint32_t)((((uint64_t)(ms)) * (MRTOS_TICK_RATE_HZ) + 999u) / 1000u))

/* ------------------------------------------------------------------ */
/* Compiler optimization hints (no-ops on compilers without builtins)  */
/* ------------------------------------------------------------------ */
#if defined(__GNUC__) || defined(__clang__)
#define MRTOS_LIKELY(x)     (__builtin_expect(!!(x), 1))
#define MRTOS_UNLIKELY(x)   (__builtin_expect(!!(x), 0))
#define MRTOS_HOT           __attribute__((hot))
#define MRTOS_PURE_FN       __attribute__((pure))
#else
#define MRTOS_LIKELY(x)     (x)
#define MRTOS_UNLIKELY(x)   (x)
#define MRTOS_HOT
#define MRTOS_PURE_FN
#endif

/* Branch-hinted error check used across the kernel hot paths. */
#define MRTOS_CHECK_PARAM(p) \
    do { if (MRTOS_UNLIKELY((p) == 0)) return MRTOS_ERR_INVALID_PARAM; } while (0)

/* ------------------------------------------------------------------ */
/* Compile-time optimization knobs                                     */
/* ------------------------------------------------------------------ */
/* Optimization level the kernel was tuned for: 1 = size (-Os), 2 = speed.
 * Informational: reported by mrtos_build_info(); pair it with the
 * -O flag chosen in the Makefile (make OPT=speed). */
#ifndef MRTOS_OPT_LEVEL
#define MRTOS_OPT_LEVEL 2
#endif

#define MRTOS_STRINGIFY_(x)   #x
#define MRTOS_STRINGIFY(x)    MRTOS_STRINGIFY_(x)

/* ------------------------------------------------------------------ */
/* Static assertions: fail the build on impossible configurations      */
/* ------------------------------------------------------------------ */
#define MRTOS_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)

MRTOS_STATIC_ASSERT((MRTOS_MAX_PRIORITIES) >= 2 &&
                    (MRTOS_MAX_PRIORITIES) <= 32,
                    "scheduler bitmap supports 2..32 priorities");
MRTOS_STATIC_ASSERT((MRTOS_MAX_TASKS) >= 2 &&
                    (MRTOS_MAX_TASKS) <= (MRTOS_MAX_PRIORITIES) * 4,
                    "task pool must be sane relative to priority levels");
MRTOS_STATIC_ASSERT((MRTOS_TICK_RATE_HZ) >= 1 && (MRTOS_TICK_RATE_HZ) <= 10000,
                    "tick rate out of range (1 Hz .. 10 kHz)");
MRTOS_STATIC_ASSERT((MRTOS_STACK_WORDS) >= 48,
                    "task stack too small for a C context");

/* ------------------------------------------------------------------ */
/* Static heap (memory dumper / leak tracker) sizing                   */
/* ------------------------------------------------------------------ */
#ifndef MRTOS_HEAP_SIZE
#ifdef MRTOS_PROFILE_TINY
#define MRTOS_HEAP_SIZE 1024
#else
#define MRTOS_HEAP_SIZE 4096
#endif
#endif

/* ------------------------------------------------------------------ */
/* Fault-handling (try/catch) sizing                                   */
/* ------------------------------------------------------------------ */
#ifndef MRTOS_TRY_DEPTH
#define MRTOS_TRY_DEPTH 4
#endif

MRTOS_STATIC_ASSERT((MRTOS_HEAP_SIZE) >= 256,
                    "heap size should be at least 256 bytes");
MRTOS_STATIC_ASSERT((MRTOS_TRY_DEPTH) >= 1 && (MRTOS_TRY_DEPTH) <= 16,
                    "try/catch nesting depth out of range");
MRTOS_STATIC_ASSERT((MRTOS_MAX_SERVICES) >= 1 && (MRTOS_MAX_SERVICES) <= 32,
                    "service count out of range");
MRTOS_STATIC_ASSERT((MRTOS_TRACE_DEPTH) >= 4 && (MRTOS_TRACE_DEPTH) <= 4096,
                    "trace ring depth out of range");
MRTOS_STATIC_ASSERT((MRTOS_WDT_CHANNELS) >= 1 && (MRTOS_WDT_CHANNELS) <= 64,
                    "watchdog channel count out of range");

/* ------------------------------------------------------------------ */
/* Deterministic timing policy                                         */
/* ------------------------------------------------------------------ */
/* When 1, the kernel records wake-up jitter (expected vs actual tick)
 * per timed wake-up; mrtos_get_stats() reports the worst case. */
#ifndef MRTOS_TIMING_JITTER_STATS
#define MRTOS_TIMING_JITTER_STATS 1
#endif

#endif /* MRTOS_CONFIG_H */
