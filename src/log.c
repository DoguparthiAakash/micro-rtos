/*
 * Micro-RTOS — deferred ring-buffer logger.
 *
 * Crash-safe diagnostics: log lines are formatted and appended into a
 * caller-owned static ring buffer, and printed only when
 * mrtos_log_dump() is called (typically after a fault or on demand).
 * This avoids blocking UART writes in the critical path.
 *
 * Design:
 *   - zero heap: the ring lives in a static buffer the app provides
 *   - one record = [len byte][level byte][text] in a 128 B slot
 *   - level filter drops low-severity records at record time
 *   - wraps around when full, counting dropped records
 *   - ISR-safe via kernel critical sections (no blocking)
 *
 * SPDX-License-Identifier: MIT
 */
#include "micro_rtos.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#define MRTOS_LOG_MAX_REC   128u    /* 1 len byte + 1 level byte + text   */
#define MRTOS_LOG_MAX_TEXT  (MRTOS_LOG_MAX_REC - 2u)
#define MRTOS_LOG_TEMP_SZ   120u

static struct {
    uint8_t     *ring;
    size_t       size;
    size_t       head;              /* next write position          */
    uint32_t     count;             /* records currently stored     */
    uint32_t     dropped;           /* records lost on wrap         */
    uint32_t     seq;               /* total records ever written   */
    uint8_t      level;             /* minimum recordable level     */
    bool         ready;
} log_state;

static const char *const log_tag[] = { "DBG", "INF", "WRN", "ERR" };

mrtos_err_t mrtos_log_init(void *buf, size_t size)
{
    if (!buf || size < MRTOS_LOG_MAX_REC)
        return MRTOS_ERR_INVALID_PARAM;
    log_state.ring   = (uint8_t *)buf;
    log_state.size   = size - size % MRTOS_LOG_MAX_REC;
    log_state.head   = 0;
    log_state.count  = 0;
    log_state.dropped = 0;
    log_state.seq    = 0;
    log_state.level  = MRTOS_LOG_DEBUG;
    log_state.ready  = true;
    return MRTOS_OK;
}

void mrtos_log_set_level(mrtos_log_level_t lvl)
{
    if (lvl > MRTOS_LOG_ERROR) lvl = MRTOS_LOG_ERROR;
    log_state.level = (uint8_t)lvl;
}

static void log_append(const char *line, size_t len, uint8_t level)
{
    /* one record = 1 len byte + 1 level byte + text, 128 B slot */
    uint8_t rec[MRTOS_LOG_MAX_REC];
    if (len > MRTOS_LOG_MAX_TEXT)
        len = MRTOS_LOG_MAX_TEXT;
    rec[0] = (uint8_t)len;
    rec[1] = (uint8_t)level;
    memcpy(rec + 2, line, len);

    uint32_t state = mrtos_enter_critical();
    if (log_state.count >= log_state.size / MRTOS_LOG_MAX_REC) {
        /* full: overwrite the oldest record */
        log_state.head = (log_state.head + 1u) %
                         (log_state.size / MRTOS_LOG_MAX_REC);
        log_state.count--;
        log_state.dropped++;
    }
    memcpy(log_state.ring + log_state.head * MRTOS_LOG_MAX_REC,
           rec, MRTOS_LOG_MAX_REC);
    log_state.head = (log_state.head + 1u) %
                     (log_state.size / MRTOS_LOG_MAX_REC);
    log_state.count++;
    log_state.seq++;
    mrtos_exit_critical(state);
}

void mrtos_log(mrtos_log_level_t lvl, const char *fmt, ...)
{
    if (!log_state.ready || !fmt || lvl < log_state.level)
        return;

    char temp[MRTOS_LOG_TEMP_SZ];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(temp, sizeof(temp), fmt, ap);
    va_end(ap);
    if (n <= 0)
        return;
    if ((size_t)n >= sizeof(temp))
        n = (int)sizeof(temp) - 1;
    log_append(temp, (size_t)n, (uint8_t)lvl);
}

/* record with explicit tick stamp for post-mortem correlation */
void mrtos_log_ts(mrtos_log_level_t lvl, const char *fmt, ...)
{
    if (!log_state.ready || !fmt || lvl < log_state.level)
        return;

    char temp[MRTOS_LOG_TEMP_SZ];
    /* 9-byte tick stamp, e.g. "[ 12345] "; the value is clamped so the
     * stamp is always exactly 9 chars (6 digits max, fixed width) */
    unsigned long tk = (unsigned long)mrtos_tick_count();
    if (tk > 999999ul) tk = 999999ul;
    snprintf(temp, 10u, "[%6lu] ", tk);
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(temp + 9, sizeof(temp) - 9, fmt, ap);
    va_end(ap);
    if (n <= 0)
        return;
    if ((size_t)n >= sizeof(temp) - 9)
        n = (int)sizeof(temp) - 10;
    log_append(temp, (size_t)(n + 9), (uint8_t)lvl);
}

uint32_t mrtos_log_count(void)   { return log_state.ready ? log_state.count  : 0; }
uint32_t mrtos_log_dropped(void) { return log_state.ready ? log_state.dropped : 0; }
uint32_t mrtos_log_total(void)   { return log_state.ready ? log_state.seq     : 0; }

void mrtos_log_dump(void)
{
    if (!log_state.ready)
        return;
    uint32_t state = mrtos_enter_critical();
    uint32_t n = log_state.count;
    size_t   idx = (log_state.head + log_state.size / MRTOS_LOG_MAX_REC - n) %
                   (log_state.size / MRTOS_LOG_MAX_REC);
    mrtos_dbg_print("--- log: %u record(s) (%u dropped) ---\n",
                    (unsigned)n, (unsigned)log_state.dropped);
    while (n--) {
        const uint8_t *rec =
            log_state.ring + idx * MRTOS_LOG_MAX_REC;
        /* copy out to keep the critical section short; rec[1] holds the
         * severity recorded at write time */
        char line[MRTOS_LOG_MAX_REC];
        memcpy(line, rec + 2, rec[0]);
        line[rec[0]] = '\0';
        uint8_t lvl = rec[1] > 3u ? 3u : rec[1];
        mrtos_exit_critical(state);
        mrtos_dbg_print("%-3s %s\n", log_tag[lvl], line);
        state = mrtos_enter_critical();
        idx = (idx + 1u) % (log_state.size / MRTOS_LOG_MAX_REC);
    }
    mrtos_exit_critical(state);
}
