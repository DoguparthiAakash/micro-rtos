/*
 * Port interface — every port must provide these.
 * SPDX-License-Identifier: MIT
 */
#ifndef MRTOS_PORT_H
#define MRTOS_PORT_H

#include "micro_rtos.h"

/* Called once from mrtos_init() before any task exists. */
void port_init(void);

/* Build a task context so that resuming it runs entry(param),
 * and mrtos_task_exit() if the entry function returns.
 * `slot` is 0..MRTOS_MAX_TASKS-1 for user tasks, MRTOS_MAX_TASKS for idle;
 * the port may use it to index its own static context storage. */
#define MRTOS_SLOT_IDLE ((int)MRTOS_MAX_TASKS)
void port_task_setup(mrtos_tcb_t *t, int slot, void (*entry)(void *), void *param);

/* Enter a task from scheduler context (never "returns" to caller;
 * control comes back when the task parks itself via port_park). */
void port_dispatch(mrtos_tcb_t *t);

/* Park the running task: switch back to scheduler context.
 * Control re-enters the task when it is dispatched again. */
void port_park(void);

/* Start the scheduler: enters the kernel scheduler loop. Never returns. */
void port_start(void) __attribute__((noreturn));

/* Start / stop the periodic tick source. */
void port_tick_start(uint32_t rate_hz);
void port_tick_stop(void);

/* Idle: save power / let the port breathe between ticks. */
void port_idle(void);

/* ---- Tickless idle (optional; used by src/power.c) ----
 * Stop the tick source, sleep for up to `ticks` ticks, restart the
 * tick source and return the whole number of ticks actually slept —
 * the kernel credits that count so delays and timers stay exact.
 * Return 0 when the port cannot stop its tick source (nothing to
 * credit; the power manager then never takes a window). The kernel
 * provides a weak default with exactly that behavior. */
uint32_t port_sleep_ticks(uint32_t ticks);

/* ---- Stack guard (optional override) ----
 * The kernel fills every task stack with MRTOS_STACK_FILL_WORD at creation
 * and parks MRTOS_STACK_CANARY_WORD at the bottom word. The weak default
 * (kernel.c) measures untouched pattern words + canary on the TCB stack —
 * this is what the Cortex-M/ESP32/RISC-V/AVR reference ports use.
 * Ports whose tasks run on other stack storage (the POSIX simulator runs
 * tasks on host pthread stacks) override it to report the real stack.
 * Return false to make the kernel fall back to the TCB-stack scan. */
typedef struct {
    size_t size;            /* total stack bytes for this task          */
    size_t free;            /* high-water free bytes (never touched)    */
    bool   overflowed;      /* guard word clobbered / overflow seen     */
} mrtos_stack_info_t;

bool port_stack_query(mrtos_tcb_t *t, mrtos_stack_info_t *out);

/* Implemented by the kernel, used by the port: */
void mrtos__tick_pending_inc(void);
void mrtos__scheduler_loop(void) __attribute__((noreturn));

#endif /* MRTOS_PORT_H */
