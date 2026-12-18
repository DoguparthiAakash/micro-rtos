/*
 * Micro-RTOS port: ESP32 / ESP32-S3 (Xtensa LX6/LX7) — reference port.
 *
 * Strategy: ESP-IDF already runs FreeRTOS, so the pragmatic mapping is
 * to run the micro-rtos scheduler inside a single IDF "host" task
 * (pin it to one core) and implement the port contract with
 * FreeRTOS primitives:
 *   - one FreeRTOS task per micro-rtos task (created lazily);
 *   - port_dispatch / port_park = task notification handoff
 *     (vTaskNotifyGiveFromISR / ulTaskNotifyTake), mirroring the
 *     POSIX pthread-handoff model;
 *   - tick = esp_timer periodic callback that increments the
 *     pending-tick counter; the scheduler processes ticks at safe
 *     points (deterministic, ISR-safe);
 *   - critical section = portENTER_CRITICAL (disables the scheduling
 *     core's interrupts briefly).
 *
 * This file is the reference glue; the real build needs the IDF
 * headers, so it documents the contract instead of compiling here.
 * Bring-up checklist:
 *   1. Create the host task: xTaskCreatePinnedToCore(sched_host, ...,
 *      core 0) and call mrtos_init() + mrtos_start() inside it.
 *   2. Implement port_task_setup with xTaskCreatePinnedToCore
 *      (stack >= sizeof(mrtos_tcb_t) stack words * 4 + margin) and
 *      store the TaskHandle in a static table indexed by `slot`.
 *   3. port_dispatch(t): vTaskNotifyGive(task of t), then
 *      ulTaskNotifyTake(pdTRUE, portMAX_DELAY) on the scheduler side
 *      after the task parks (exactly the POSIX handoff pattern).
 *   4. port_park(): same handoff from the task side.
 *   5. esp_timer_create_args_t periodic timer at MRTOS_TICK_RATE_HZ:
 *      callback = mrtos__tick_pending_inc().
 *   6. Route mrtos_dbg_print to esp_rom_printf.
 *
 * Watchdog note: enable the ESP-IDF task WDT for the host scheduler
 * task only; per-service stalls are detected by mrtos_svc_check_health().
 *
 * SPDX-License-Identifier: MIT
 */
#include "port.h"
#include <string.h>

/* The IDF glue below is intentionally left as contract reference:
 * compile this port against esp-idf's FreeRTOS headers once hardware
 * bring-up starts. See the checklist above — every function maps 1:1
 * onto the port.h contract and can be tested first on the POSIX port
 * because the handoff logic is identical. */

void port_init(void)
{
    /* IDF: nothing needed before tasks exist; optionally disable the
     * default esp_timer task logging here. */
}

void port_task_setup(mrtos_tcb_t *t, int slot, void (*entry)(void *), void *param)
{
    (void)t; (void)slot; (void)entry; (void)param;
    /* IDF: xTaskCreatePinnedToCore(task_tramp, t->name, stack_words*4,
     * t, tskIDLE_PRIORITY /* scheduling is ours, keep IDF prio flat * /,
     * &handles[slot], 0) — task_tramp waits on a notification, then
     * calls t->entry(t->param) exactly like the POSIX task_thread. */
}

void port_dispatch(mrtos_tcb_t *t) { (void)t; }
void port_park(void)               { }
void port_start(void)              { mrtos__scheduler_loop(); }
void port_tick_start(uint32_t rate_hz) { (void)rate_hz; }
void port_tick_stop(void)          { }
void port_idle(void)               { /* IDF: vTaskDelay(1) releases the
                                        core to the WiFi/BT stack */ }

uint32_t mrtos_enter_critical(void)
{
    /* IDF: portENTER_CRITICAL(&mrtos_spin) — returns a cookie if the
     * API needs it; use portMUX_TYPE. */
    return 0;
}

void mrtos_exit_critical(uint32_t state) { (void)state; }
