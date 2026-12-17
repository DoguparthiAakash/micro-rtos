/*
 * Micro-RTOS port: ARM Cortex-M (M0/M3/M4/M7), ARMv6/7-M.
 *
 * Context switch uses PendSV with the standard double-word-aligned SP:
 *  - SysTick handler increments the tick and pends PendSV;
 *  - PendSV stores r4-r11 + the port "in task" flag onto the PSP,
 *    saves PSP into tcb->ctx, loads the next task's PSP and restores.
 *
 * tcb->ctx holds the task's PSP value. The scheduler runs in thread mode
 * on the MSP; a dispatched task runs on its own PSP.
 *
 * Bring-up checklist (port.h contract):
 *   - startup code sets VTOR and a stack for MSP (used by scheduler);
 *   - define SysTick_Handler() and PendSV_Handler() in the vector table;
 *   - call mrtos_init() then mrtos_start() from main().
 *
 * SPDX-License-Identifier: MIT
 */
#include "port.h"
#include <string.h>

/* Cortex-M register definitions (CMSIS-compatible, minimal) */
#define MRTOS_SYST_CSR  (*(volatile uint32_t *)0xE000E010u)
#define MRTOS_SYST_RVR  (*(volatile uint32_t *)0xE000E014u)
#define MRTOS_SYST_CVR  (*(volatile uint32_t *)0xE000E018u)
#define MRTOS_SHPR3     (*(volatile uint32_t *)0xE000ED20u)
#define MRTOS_ICSR      (*(volatile uint32_t *)0xE000ED04u)
#define MRTOS_ICSR_PENDSVSET    (1u << 28)
#define MRTOS_ICSR_PENDSVCLR    (1u << 27)

#define MRTOS_SYSTICK_PRIO    15u        /* lowest exception priority */
#define MRTOS_PENDSV_PRIO     15u
#define MRTOS_SHPR3_MASK      ((MRTOS_PENDSV_PRIO << 16) | (MRTOS_SYSTICK_PRIO << 24))

/* CPU core clock — define in your build when porting. */
#ifndef MRTOS_CPU_CLOCK_HZ
#define MRTOS_CPU_CLOCK_HZ 16000000u   /* typical reset value of HSI */
#endif

extern void mrtos__pendsv_switch(void);     /* asm, below */

static volatile uint32_t g_tick_armed;
static uint32_t g_systick_reload;

void port_init(void)
{
    g_tick_armed = 0;
    /* PendSV and SysTick at lowest priority */
    MRTOS_SHPR3 = (MRTOS_SHPR3 & ~0xFF000000u) | MRTOS_SHPR3_MASK;
}

void port_task_setup(mrtos_tcb_t *t, int slot, void (*entry)(void *), void *param)
{
    (void)slot;
    /*
     * Fake a full Cortex-M exception frame at the top of the task stack
     * so that the first context switch "returns" into the task.
     * Frame layout (full descending): xPSR, PC, LR, R12, R3, R2, R1, R0.
     * For M3/M4/M7 the exception frame is hardware-unwound; for M0 the
     * same layout is used by PendSV's software unwind.
     */
    uint32_t *sp = &t->stack[MRTOS_STACK_WORDS];  /* top of stack */
    sp -= 8;
    /* 8-word software area below the hw frame is reserved by PendSV
     * for r4-r11 + flag on first switch; we pre-create it so the very
     * first switch uses the same path as all later ones. */
    sp -= 10;                                      /* r4,r5,r6,r7,r8,r9,r10,r11,flag,align */
    sp[8]  = 0;                                    /* port flag: not "in task" yet */
    sp[9]  = 0;                                    /* padding / alignment       */
    sp[10] = 0x01000000u;                          /* xPSR: T bit set           */
    sp[11] = (uint32_t)entry;                      /* PC                        */
    sp[12] = 0xFFFFFFFDu;                          /* LR: return to thread/PSP  */
    sp[13] = 0;                                    /* R12                       */
    sp[14] = 0; sp[15] = 0;                        /* R3, R2                    */
    sp[16] = (uint32_t)param;                      /* R1                        */
    sp[17] = (uint32_t)param;                      /* R0                        */
    t->ctx = sp;
}

void port_dispatch(mrtos_tcb_t *t)
{
    (void)t;
    /* Pend PendSV; the handler performs the switch using
     * mrtos__next_task() provided by the kernel glue below. */
    MRTOS_ICSR = MRTOS_ICSR_PENDSVSET;
    __asm volatile ("dsb" ::: "memory");
    __asm volatile ("isb" ::: "memory");
}

void port_park(void)
{
    /* Same mechanism: PendSV stores current context and dispatches the
     * next ready task chosen by the scheduler. */
    port_dispatch(NULL);
}

void port_start(void)
{
    g_tick_armed = 1;
    /* enter the scheduler loop on the MSP; it dispatches via PendSV */
    mrtos__scheduler_loop();
}

void port_tick_start(uint32_t rate_hz)
{
    g_systick_reload = ((MRTOS_CPU_CLOCK_HZ / rate_hz) - 1u) & 0x00FFFFFFu;
    MRTOS_SYST_RVR = g_systick_reload;
    MRTOS_SYST_CVR = 0;
    MRTOS_SYST_CSR = 7u;            /* enable, enable interrupt, CPU clock */
}

void port_tick_stop(void)
{
    g_tick_armed = 0;
    MRTOS_SYST_CSR = 0;
}

void port_idle(void)
{
    __asm volatile ("wfi");
}

/* SysTick handler: bump tick, request preemption. */
void SysTick_Handler(void)
{
    mrtos__tick_pending_inc();
    if (g_tick_armed) MRTOS_ICSR = MRTOS_ICSR_PENDSVSET;
}

/* ------------------------------------------------------------------ */
/* Kernel glue used by PendSV assembly                                 */
/* ------------------------------------------------------------------ */
/* The scheduler loop chooses the next task and stores it here;
 * PendSV performs the actual stack switch. */
static mrtos_tcb_t * volatile g_port_next;

void mrtos__port_set_next(mrtos_tcb_t *t) { g_port_next = t; }
mrtos_tcb_t *mrtos__port_get_next(void)   { return g_port_next; }

/*
 * mrtos__pendsv_switch (ARMv7-M assembly):
 *
 * PendSV_Handler:
 *   mrs r0, psp
 *   cbz r0, first_switch
 *   stmdb r0!, {r4-r11}          ; save callee-saved regs
 *   ldr r1, =mrtos_task_current
 *   ldr r1, [r1]                 ; current TCB
 *   str r0, [r1, #0]             ; save PSP into tcb->ctx
 * first_switch:
 *   ldr r1, =mrtos__port_get_next
 *   blx r1                       ; r0 = next TCB
 *   ldr r0, [r0, #0]             ; next PSP
 *   ldmia r0!, {r4-r11}          ; restore callee-saved regs
 *   msr psp, r0
 *   mov r0, #0
 *   msr basepri, r0              ; enable interrupts
 *   bx lr
 */
