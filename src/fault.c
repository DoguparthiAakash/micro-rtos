/*
 * Micro-RTOS fault handling: try/catch-style error unwinding.
 *
 * Setjmp/longjmp based, with all frames taken from a static pool —
 * no heap allocation, deterministic timing, ISR-safe by construction
 * (throws are only meaningful from task context).
 *
 * Semantics:
 *  - mrtos_try_begin() pushes a frame for the current task and returns
 *    its jmp_buf; the MRTOS_TRY macro fills it with setjmp().
 *  - mrtos_throw() longjmps to the most recent frame of the *calling*
 *    task and pops that frame first — so a rethrow from the CATCH
 *    block propagates to the enclosing handler instead of looping.
 *    The frame of a TRY block that completes normally is popped by
 *    its MRTOS_ENDTRY.
 *  - An uncaught throw records the error, invokes the weak
 *    mrtos_hook_uncaught() hook and terminates the offending task so
 *    a buggy task cannot take the kernel down.
 *  - Frames owned by a task are released when the task exits.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include "micro_rtos.h"
#include "port/port.h"

typedef struct fault_frame {
    struct fault_frame *prev;
    mrtos_tcb_t        *owner;
    jmp_buf             jb;
} fault_frame_t;

static fault_frame_t g_frame_pool[MRTOS_MAX_TASKS * MRTOS_TRY_DEPTH];
static fault_frame_t *g_top;                 /* most recent frame           */
static volatile mrtos_err_t g_last_error;
static volatile uint32_t g_throws, g_catches;

void mrtos__fault_task_exit(void);           /* internal, called by kernel  */

jmp_buf *mrtos_try_begin(void)
{
    uint32_t cs = mrtos_enter_critical();
    for (int i = 0; i < MRTOS_MAX_TASKS * MRTOS_TRY_DEPTH; i++) {
        fault_frame_t *f = &g_frame_pool[i];
        if (f->owner == NULL) {
            f->owner = mrtos_task_current();
            f->prev  = g_top;
            g_top    = f;
            mrtos_exit_critical(cs);
            return &f->jb;
        }
    }
    mrtos_exit_critical(cs);
    /* pool exhausted: treat as a fatal kernel configuration error */
    mrtos_dbg_print("mrtos: fault frame pool exhausted\n");
    abort();
}

void mrtos_try_end(void)
{
    uint32_t cs = mrtos_enter_critical();
    fault_frame_t *f = g_top;
    if (MRTOS_LIKELY(f != NULL)) {
        g_top = f->prev;
        f->owner = NULL;
        f->prev = NULL;
        g_catches++;
    }
    mrtos_exit_critical(cs);
}

void mrtos_throw(mrtos_err_t err)
{
    uint32_t cs = mrtos_enter_critical();
    fault_frame_t *f = g_top;
    mrtos_tcb_t *me = mrtos_task_current();
    mrtos_exit_critical(cs);

    if (f != NULL && (f->owner == me || (f->owner == NULL && me == NULL))) {
        g_throws++;
        g_last_error = err;
        /* pop before jumping: a rethrow in the CATCH block must reach
         * the *enclosing* handler, not loop on this one */
        uint32_t cs2 = mrtos_enter_critical();
        g_top = f->prev;
        f->owner = NULL;
        f->prev = NULL;
        mrtos_exit_critical(cs2);
        longjmp(f->jb, (int)err);
    }
    /* uncaught: report, then terminate the offending task (or process) */
    g_last_error = err;
    if (mrtos_hook_uncaught) mrtos_hook_uncaught(err);
    if (me != NULL) {
        mrtos_task_exit();                  /* noreturn */
    }
    abort();
}

mrtos_err_t mrtos_last_error(void) { return g_last_error; }

/* Release every frame owned by the exiting task. Called from
 * mrtos_task_exit() before the task parks. */
void mrtos__fault_task_exit(void)
{
    uint32_t cs = mrtos_enter_critical();
    mrtos_tcb_t *me = mrtos_task_current();
    for (int i = 0; i < MRTOS_MAX_TASKS * MRTOS_TRY_DEPTH; i++) {
        fault_frame_t *f = &g_frame_pool[i];
        if (f->owner == me) { f->owner = NULL; f->prev = NULL; }
    }
    /* drop frames that are no longer owned from the live chain */
    fault_frame_t **pp = &g_top;
    while (*pp) {
        if ((*pp)->owner == NULL) *pp = (*pp)->prev;
        else pp = &(*pp)->prev;
    }
    mrtos_exit_critical(cs);
}

void mrtos_get_fault_stats(uint32_t *throws, uint32_t *catches)
{
    if (throws)  *throws  = g_throws;
    if (catches) *catches = g_catches;
}

__attribute__((weak)) void mrtos__default_uncaught_hook(mrtos_err_t err)
{
    mrtos_dbg_print("mrtos: uncaught fault %d in task '%s' — task terminated\n",
                    (int)err, mrtos_task_current() ? mrtos_task_current()->name : "kernel");
}

/* Installable handler: applications may re-point this at runtime. */
void (*mrtos_hook_uncaught)(mrtos_err_t) = mrtos__default_uncaught_hook;

__attribute__((weak)) void mrtos_dbg_print(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}
