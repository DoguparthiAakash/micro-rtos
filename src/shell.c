/*
 * Micro-RTOS diagnostics shell — opt-in command interpreter.
 *
 * A tiny line-oriented console that turns any byte transport (UART,
 * USB CDC, socket, semihosting stdin) into a kernel inspector: task
 * table, scheduler statistics, memory map, deferred log, service
 * registry and scheduler trace are one command away on the bench.
 *
 * Feed received bytes with mrtos_shell_feed() (chunked, CRLF or LF
 * line endings both work) or run a single command directly with
 * mrtos_shell_exec(). Output goes through the weak mrtos_dbg_print()
 * — override it to route to the same transport used for input.
 *
 * The feature is compiled out entirely unless -DMRTOS_ENABLE_SHELL=1;
 * disabled builds expose only stubs that return
 * MRTOS_ERR_NOT_INITIALIZED, so nothing lands on the device unless
 * you ask for it. Zero heap: the line buffer is caller-owned static
 * memory (MRTOS_SHELL_MAX_LINE by default) and command dispatch uses
 * a static table.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include <stdio.h>
#include "micro_rtos.h"

#if MRTOS_ENABLE_SHELL

static struct {
    char   *buf;                    /* caller-owned line buffer         */
    size_t  size;                   /* buffer capacity                  */
    size_t  len;                    /* bytes in the current line        */
    bool    over;                   /* current line already too long    */
    bool    ready;
} sh;

typedef mrtos_err_t (*shell_fn_t)(const char *arg);

typedef struct {
    const char *name;
    shell_fn_t  fn;
    const char *help;
} shell_cmd_t;

/* forward declarations (the help command iterates the table) */
static mrtos_err_t cmd_help(const char *arg);
static mrtos_err_t cmd_version(const char *arg);
static mrtos_err_t cmd_uptime(const char *arg);
static mrtos_err_t cmd_ps(const char *arg);
static mrtos_err_t cmd_stats(const char *arg);
static mrtos_err_t cmd_load(const char *arg);
static mrtos_err_t cmd_find(const char *arg);
static mrtos_err_t cmd_mem(const char *arg);
static mrtos_err_t cmd_log(const char *arg);
static mrtos_err_t cmd_svc(const char *arg);
#if MRTOS_ENABLE_TRACE
static mrtos_err_t cmd_trace(const char *arg);
static mrtos_err_t cmd_traceclear(const char *arg);
#endif

static const shell_cmd_t sh_cmds[] = {
    { "help",       cmd_help,       "list commands" },
    { "version",    cmd_version,    "kernel version + build config" },
    { "uptime",     cmd_uptime,     "time since boot" },
    { "ps",         cmd_ps,         "task table (state, cpu, stacks)" },
    { "stats",      cmd_stats,      "scheduler statistics" },
    { "load",       cmd_load,       "cpu load percent" },
    { "find",       cmd_find,       "find task by name" },
    { "mem",        cmd_mem,        "static heap map + leaks" },
    { "log",        cmd_log,        "deferred ring log dump" },
    { "svc",        cmd_svc,        "service registry dump" },
#if MRTOS_ENABLE_TRACE
    { "trace",      cmd_trace,      "scheduler trace dump" },
    { "traceclear", cmd_traceclear, "clear the trace ring" },
#endif
};

#define SH_CMD_COUNT (sizeof(sh_cmds) / sizeof(sh_cmds[0]))

mrtos_err_t mrtos_shell_init(void *linebuf, size_t size)
{
    if (!linebuf || size < 16) return MRTOS_ERR_INVALID_PARAM;
    sh.buf   = (char *)linebuf;
    sh.size  = size;
    sh.len   = 0;
    sh.over  = false;
    sh.ready = true;
    return MRTOS_OK;
}

/* ---- command implementations (task context; each prints via the
 * weak mrtos_dbg_print() so the output lands wherever diagnostics go) */

static mrtos_err_t cmd_help(const char *arg)
{
    (void)arg;
    mrtos_dbg_print("commands:");
    for (uint32_t i = 0; i < SH_CMD_COUNT; i++)
        mrtos_dbg_print("  %-11s %s", sh_cmds[i].name, sh_cmds[i].help);
    return MRTOS_OK;
}

static mrtos_err_t cmd_version(const char *arg)
{
    (void)arg;
    mrtos_dbg_print("micro-rtos v%d.%d.%d (%s)",
                    MRTOS_VERSION_MAJOR, MRTOS_VERSION_MINOR,
                    MRTOS_VERSION_PATCH, mrtos_build_info());
    return MRTOS_OK;
}

static mrtos_err_t cmd_uptime(const char *arg)
{
    (void)arg;
    mrtos_dbg_print("uptime %lu ms (%lu ticks)",
                    (unsigned long)mrtos_uptime_ms(),
                    (unsigned long)mrtos_tick_count());
    return MRTOS_OK;
}

static mrtos_err_t cmd_ps(const char *arg)
{
    (void)arg;
    mrtos_task_dump();
    return MRTOS_OK;
}

static mrtos_err_t cmd_stats(const char *arg)
{
    (void)arg;
    mrtos_stats_t s;
    mrtos_get_stats(&s);
    mrtos_dbg_print("tasks=%lu switches=%lu ticks=%lu idle=%lu",
                    (unsigned long)s.tasks, (unsigned long)s.switches,
                    (unsigned long)s.ticks, (unsigned long)s.idle_ticks);
#if MRTOS_TIMING_JITTER_STATS
    mrtos_dbg_print("jitter: max=%lu ticks over %lu wake-ups",
                    (unsigned long)s.jitter_max,
                    (unsigned long)s.jitter_events);
#endif
    return MRTOS_OK;
}

static mrtos_err_t cmd_load(const char *arg)
{
    (void)arg;
    mrtos_dbg_print("cpu load %u%%", (unsigned)mrtos_cpu_load_pct());
    return MRTOS_OK;
}

static mrtos_err_t cmd_find(const char *arg)
{
    if (!arg || !arg[0]) return MRTOS_ERR_INVALID_PARAM;
    mrtos_tcb_t *t = mrtos_task_find_by_name(arg);
    if (!t) {
        mrtos_dbg_print("no task named \"%s\"", arg);
        return MRTOS_OK;
    }
    static const char *const st_name[] = {
        "READY", "RUN", "BLOCKED", "SUSPEND", "DEAD"
    };
    uint8_t st = (uint8_t)t->state;
    mrtos_dbg_print("%s: state=%s prio=%u switches=%lu runtime=%lu ticks",
                    t->name, st_name[st < 5 ? st : 4],
                    (unsigned)t->priority,
                    (unsigned long)t->switches,
                    (unsigned long)mrtos_task_runtime_ticks(t));
    return MRTOS_OK;
}

static mrtos_err_t cmd_mem(const char *arg)
{
    (void)arg;
    mrtos_mem_dump();
    return MRTOS_OK;
}

static mrtos_err_t cmd_log(const char *arg)
{
    (void)arg;
    mrtos_log_dump();
    return MRTOS_OK;
}

static mrtos_err_t cmd_svc(const char *arg)
{
    (void)arg;
    mrtos_svc_dump();
    return MRTOS_OK;
}

#if MRTOS_ENABLE_TRACE
static mrtos_err_t cmd_trace(const char *arg)
{
    (void)arg;
    mrtos_trace_dump();
    return MRTOS_OK;
}

static mrtos_err_t cmd_traceclear(const char *arg)
{
    (void)arg;
    mrtos_trace_clear();
    mrtos_dbg_print("trace cleared");
    return MRTOS_OK;
}
#endif

mrtos_err_t mrtos_shell_exec(const char *line)
{
    if (!sh.ready) return MRTOS_ERR_NOT_INITIALIZED;
    if (!line) return MRTOS_ERR_INVALID_PARAM;

    /* split into command + single argument (static, no heap) */
    char cmd[MRTOS_SHELL_MAX_LINE];
    char arg[MRTOS_SHELL_MAX_LINE];
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = 0;
    while (*p && *p != ' ' && *p != '\t' && n < sizeof(cmd) - 1)
        cmd[n++] = *p++;
    cmd[n] = '\0';
    if (n == 0) return MRTOS_ERR_INVALID_PARAM;         /* empty line   */

    while (*p == ' ' || *p == '\t') p++;
    n = 0;
    while (*p && n < sizeof(arg) - 1) arg[n++] = *p++;
    arg[n] = '\0';

    for (uint32_t i = 0; i < SH_CMD_COUNT; i++) {
        if (strcmp(cmd, sh_cmds[i].name) == 0)
            return sh_cmds[i].fn(arg);
    }
    mrtos_dbg_print("unknown command \"%s\" (try help)", cmd);
    return MRTOS_ERR_INVALID_PARAM;
}

mrtos_err_t mrtos_shell_feed(const char *data, size_t len)
{
    if (!sh.ready) return MRTOS_ERR_NOT_INITIALIZED;
    if (!data) return MRTOS_ERR_INVALID_PARAM;

    mrtos_err_t last = MRTOS_OK;    /* result of the last completed line */
    for (size_t i = 0; i < len; i++) {
        char c = data[i];
        if (c == '\r' || c == '\n') {
            if (sh.over) {                          /* discarded line    */
                sh.over = false;
                sh.len = 0;
                last = MRTOS_ERR_NO_MEMORY;
                continue;
            }
            if (sh.len == 0) continue;              /* empty line: skip  */
            sh.buf[sh.len] = '\0';
            mrtos_err_t e = mrtos_shell_exec(sh.buf);
            sh.len = 0;
            last = e;
            continue;
        }
        if (sh.len + 1 >= sh.size) {                /* line too long     */
            sh.over = true;                         /* drop the rest     */
            continue;
        }
        sh.buf[sh.len++] = c;
    }
    return last;
}

#else /* !MRTOS_ENABLE_SHELL: compiled out, API stays linkable */

mrtos_err_t mrtos_shell_init(void *linebuf, size_t size)
{
    (void)linebuf; (void)size;
    return MRTOS_ERR_NOT_INITIALIZED;
}

mrtos_err_t mrtos_shell_feed(const char *data, size_t len)
{
    (void)data; (void)len;
    return MRTOS_ERR_NOT_INITIALIZED;
}

mrtos_err_t mrtos_shell_exec(const char *line)
{
    (void)line;
    return MRTOS_ERR_NOT_INITIALIZED;
}

#endif /* MRTOS_ENABLE_SHELL */
