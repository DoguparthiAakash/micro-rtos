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

/* Scheduler trace (opt-in, OFF by default): tick-stamped event ring for
 * post-mortem scheduling analysis; dump on demand or from the shell.
 * Enable with -DMRTOS_ENABLE_TRACE=1. RAM cost when enabled is
 * MRTOS_TRACE_DEPTH * ~20 B (e.g. 64 x 20 B = 1280 B on 32-bit CPUs;
 * shrink DEPTH on tiny targets). */
#ifndef MRTOS_ENABLE_TRACE
#define MRTOS_ENABLE_TRACE 0
#endif
#ifndef MRTOS_TRACE_DEPTH
#define MRTOS_TRACE_DEPTH 64    /* stored records (oldest overwritten)   */
#endif

/* Diagnostics shell (opt-in, OFF by default): line-oriented command
 * console over any byte transport; commands print via the weak
 * mrtos_dbg_print(). Enable with -DMRTOS_ENABLE_SHELL=1. The line
 * buffer is caller-owned static memory; MRTOS_SHELL_MAX_LINE bounds
 * the command + argument length. */
#ifndef MRTOS_ENABLE_SHELL
#define MRTOS_ENABLE_SHELL 0
#endif
#ifndef MRTOS_SHELL_MAX_LINE
#define MRTOS_SHELL_MAX_LINE 96 /* max command line length               */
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
MRTOS_STATIC_ASSERT((MRTOS_TRACE_DEPTH) >= 8 && (MRTOS_TRACE_DEPTH) <= 4096,
                    "trace depth out of range (8..4096 records)");
MRTOS_STATIC_ASSERT((MRTOS_SHELL_MAX_LINE) >= 16 &&
                    (MRTOS_SHELL_MAX_LINE) <= 512,
                    "shell line buffer out of range (16..512 bytes)");

/* ------------------------------------------------------------------ */
/* Deterministic timing policy                                         */
/* ------------------------------------------------------------------ */
/* When 1, the kernel records wake-up jitter (expected vs actual tick)
 * per timed wake-up; mrtos_get_stats() reports the worst case. */
#ifndef MRTOS_TIMING_JITTER_STATS
#define MRTOS_TIMING_JITTER_STATS 1
#endif

#endif /* MRTOS_CONFIG_H */
