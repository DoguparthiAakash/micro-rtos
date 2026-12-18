/*
 * Micro-RTOS port: 32/64-bit RISC-V (RV32IMC, machine mode) — reference.
 *
 * Context switch = software save/restore in a machine trap handler:
 *  - tick: CLINT mtime comparator (mtimecmp) fires the machine timer
 *    interrupt; handler increments the pending tick and requests a
 *    context switch (sets a flag + mret into the scheduler);
 *  - the scheduler runs in machine mode on the boot stack; each task
 *    has a software-saved register frame (x1-x31 plus mstatus.MIE) on
 *    its private stack; tcb->ctx holds the task's sp.
 *
 * Bring-up checklist:
 *   1. Trap vector mtvec -> mrtos__trap_handler (asm below).
 *   2. Enable MIE.MTIE, load mtimecmp = mtime + period.
 *   3. Define MRTOS_CLINT_MTIME / MRTOS_CLINT_MTIMECMP for your SoC
 *      (SiFive/FE310: 0x0200BFF8/0x02004000; QEMU virt: same).
 *   4. port_task_setup fakes the initial frame: pc=entry, a0=param,
 *      sp top-aligned to 16.
 *
 * SPDX-License-Identifier: MIT
 */
#include "port.h"
#include <string.h>

#ifndef MRTOS_CLINT_MTIME
#define MRTOS_CLINT_MTIME     (*(volatile uint64_t *)0x0200BFF8u)
#endif
#ifndef MRTOS_CLINT_MTIMECMP
#define MRTOS_CLINT_MTIMECMP  (*(volatile uint64_t *)0x02004000u)
#endif
#ifndef MRTOS_RISCV_FREQ_HZ
#define MRTOS_RISCV_FREQ_HZ   32768u       /* CLINT RTC tick frequency */
#endif

static uint32_t g_timer_period;         /* in RTC ticks per kernel tick */

void port_init(void)
{
    /* mtvec is set by the startup code to mrtos__trap_handler. */
    g_timer_period = MRTOS_RISCV_FREQ_HZ / MRTOS_TICK_RATE_HZ;
}

void port_task_setup(mrtos_tcb_t *t, int slot, void (*entry)(void *), void *param)
{
    (void)slot;
    /*
     * Software frame, laid out from the stack top downward in the order
     * the trap handler restores it:
     *   x5-x7, x28-x31 (t3-t6), x10-x17 (a0-a7), x8,x9,x18-x27 (s regs),
     *   x1 (ra), mstatus(MIE on), pc.
     * The asm in mrtos__trap_handler mirrors this exactly; only the
     * first-switch frame differs: pc = entry, a0 = param, ra = 0.
     */
    uint32_t *sp = &t->stack[MRTOS_STACK_WORDS];
    sp -= 32;                               /* 32 saved words */
    memset(sp, 0, 32 * sizeof(uint32_t));
    sp[0]  = (uint32_t)entry;               /* pc  */
    sp[1]  = 0x00000080u;                   /* mstatus: MPIE set (MIE on mret) */
    sp[2]  = 0;                             /* ra  */
    sp[3]  = (uint32_t)param;               /* a0  */
    t->ctx = sp;
}

void port_dispatch(mrtos_tcb_t *t)
{
    (void)t;
    /* Perform the switch: mrtos__trap_handler with a "switch request"
     * flag, or a direct asm call sequence that saves the current frame
     * into the current TCB and loads t->ctx. Reference asm:

     *   save: csrr sp into current tcb->ctx after pushing the frame
     *   load: restore frame from t->ctx, mret to the saved pc
     */
}

void port_park(void) { port_dispatch(NULL); }

void port_start(void)
{
    mrtos__scheduler_loop();                /* machine mode, boot stack */
}

void port_tick_start(uint32_t rate_hz)
{
    (void)rate_hz;
    uint64_t now = MRTOS_CLINT_MTIME;
    MRTOS_CLINT_MTIMECMP = now + g_timer_period;
    /* asm: li t0, (1<<7); csrs mstatus, t0   — enable MTIE via mie */
}

void port_tick_stop(void)
{
    MRTOS_CLINT_MTIMECMP = (uint64_t)-1;    /* never fires again */
}

void port_idle(void)
{
    /* wfi wakes on the next machine timer interrupt */
    __asm volatile ("wfi");
}

/* Machine trap handler (reference skeleton):

 *   .globl mrtos__trap_handler
 *   mrtos__trap_handler:
 *     csrr  a0, mcause
 *     li    a1, 0x80000007        # machine timer interrupt
 *     bne   a0, a1, spill_check
 *     # reload mtimecmp, bump pending ticks, request switch
 *     call  mrtos__tick_pending_inc
 *     j     do_switch
 *   spill_check:                  # store the full register frame
 *     ... push x1..x31, mstatus onto current task stack ...
 *     csrr  sp_old, msp            # not used: tasks keep private sp
 *   do_switch:
 *     call  mrtos__scheduler_next  # picks next TCB (kernel-side)
 *     ... restore its frame, mret ...
 */
