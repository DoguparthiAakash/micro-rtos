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

/* Implemented by the kernel, used by the port: */
void mrtos__tick_pending_inc(void);
void mrtos__scheduler_loop(void) __attribute__((noreturn));

#endif /* MRTOS_PORT_H */
