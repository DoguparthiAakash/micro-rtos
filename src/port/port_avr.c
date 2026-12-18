/*
 * Micro-RTOS port: AVR (ATmega328P/2560 class) — reference port.
 *
 * Constraints of the target shape the design:
 *   - 8-bit core, hardware multibyte saves are expensive: the context
 *     switch saves r0-r23 + SREG (r24/r25 are call-clobbered and live
 *     in the C frame; r26-r31 = X/Y/Z are saved by the compiler around
 *     calls, so a cooperative switch at kernel call boundaries needs
 *     only the interrupt-scratch set);
 *   - preemption happens at kernel call boundaries (delay/block/yield),
 *     exactly like the POSIX simulator: the tick ISR only increments
 *     the pending counter, keeping ISR time short and deterministic;
 *   - Timer0 is reserved for Arduino timing; Timer1 (16-bit, CTC)
 *     generates the kernel tick.
 *
 * Bring-up checklist:
 *   1. Wire Timer1 CTC at MRTOS_TICK_RATE_HZ, TIMER1_OVF/COMPA vector
 *      -> mrtos__tick_isr (increments pending ticks only).
 *   2. Reserve the task pool in a linker section if RAM is tight
 *      (MRTOS_PROFILE_TINY: 4 tasks * 96 words = 1.5 KB of the 2 KB
 *      SRAM on an ATmega328P — use the TINY profile with 48-word
 *      stacks, or an ATmega2560 for the STD profile).
 *   3. Context switch: swap the SP between tasks (avr-gcc exposes SP
 *      via SPL/SPH) with the register frame pushed manually.
 *
 * SPDX-License-Identifier: MIT
 */
#include "port.h"
#include <string.h>

#define MRTOS_SPL (*(volatile uint8_t *)0x3Du)
#define MRTOS_SPH (*(volatile uint8_t *)0x3Eu)

static volatile uint8_t g_tick_armed;

void port_init(void)
{
    g_tick_armed = 0;
}

void port_task_setup(mrtos_tcb_t *t, int slot, void (*entry)(void *), void *param)
{
    (void)slot;
    /*
     * Fake the saved frame: SP, SREG, r0-r23, and the trampoline PC.
     * First switch pops into a trampoline that loads arg (r24:r25)
     * and calls entry — AVR passes the first two arguments in
     * r24:r25 and r22:r23.
     */
    uint8_t *sp = (uint8_t *)&t->stack[MRTOS_STACK_WORDS * 2]; /* bytes */
    *--sp = (uint8_t)((uintptr_t)entry & 0xFF);         /* return PC lo */
    *--sp = (uint8_t)(((uintptr_t)entry >> 8) & 0xFF);  /* return PC hi */
    *--sp = 0;                                          /* SREG */
    for (int i = 0; i < 24; i++) *--sp = 0;             /* r0-r23 */
    *--sp = 0;                                          /* r24 lo (arg) */
    *--sp = 0;                                          /* r25 hi */
    /* hint: keep param in the TCB; the trampoline reads t->param */
    t->ctx = sp;
}

void port_dispatch(mrtos_tcb_t *t)
{
    (void)t;
    /* Save current SP into the current TCB, load t->ctx into SP, pop
     * the frame. Runs with interrupts disabled. */
}

void port_park(void) { port_dispatch(NULL); }

void port_start(void)
{
    g_tick_armed = 1;
    mrtos__scheduler_loop();
}

void port_tick_start(uint32_t rate_hz)
{
    /* Timer1, CTC mode, OCR1A = F_CPU / (64 * rate_hz) - 1 */
    (void)rate_hz;
    /* TCCR1A = 0; TCCR1B = (1<<WGM12)|(1<<CS11)|(1<<CS10);
       OCR1A = (F_CPU/64/MRTOS_TICK_RATE_HZ) - 1;
       TIMSK1 = (1<<OCIE1A); */
}

void port_tick_stop(void)
{
    g_tick_armed = 0;
    /* TIMSK1 = 0; */
}

void port_idle(void)
{
    __asm volatile ("sleep" ::: "memory");
}

/* TIMER1_COMPA_vect: keep it minimal — two memory writes, no C calls
 * beyond the pending-tick increment. */
void mrtos__tick_isr(void)
{
    mrtos__tick_pending_inc();
    /* preemption happens at the next kernel call boundary */
}
