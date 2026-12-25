/*
 * Internal trace hooks shared by the kernel and src/trace.c.
 *
 * Every scheduler event funnels through MRTOS__TRACE(): a real call
 * into the recorder when MRTOS_ENABLE_TRACE is set, and a no-op
 * otherwise — disabled builds pay zero RAM and zero CPU for tracing.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef MRTOS_TRACE_INTERNAL_H
#define MRTOS_TRACE_INTERNAL_H

#include "micro_rtos.h"

#if MRTOS_ENABLE_TRACE

void mrtos__trace(uint8_t ev, const mrtos_tcb_t *t);

#define MRTOS__TRACE(ev, t) mrtos__trace((ev), (t))

#else

#define MRTOS__TRACE(ev, t) ((void)0)

#endif /* MRTOS_ENABLE_TRACE */

#endif /* MRTOS_TRACE_INTERNAL_H */
