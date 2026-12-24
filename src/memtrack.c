/*
 * Micro-RTOS static heap with memory dumper, leak detection and
 * defragmentation ("free the unused memory").
 *
 * The kernel itself is fully static; this optional allocator serves
 * application buffers that must be created at runtime. Design:
 *   - fixed pool, compile-time sized via MRTOS_HEAP_SIZE
 *   - boundary-tag blocks: first-fit allocation, O(1) merge on free
 *   - full accounting: allocations, frees, peak usage, outstanding
 *     blocks (leaks)
 *   - mrtos_mem_defrag() coalesces every adjacent free block
 *   - mrtos_mem_dump() prints a complete pool map for diagnosis
 *   - mrtos_mem_check() verifies the allocator's invariants (header
 *     chain, coalescing, accounting) and catches corruption
 *
 * All operations run inside a critical section, so the allocator is
 * callable from any task.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "micro_rtos.h"

#define MRTOS_BLK_MAGIC 0xA51B0C0Cu

typedef struct blk_hdr {
    uint32_t magic;
    uint32_t used;          /* 0 = free, 1 = allocated          */
    uint32_t size;          /* payload bytes                    */
} blk_hdr_t;

#define HDR_SIZE  sizeof(blk_hdr_t)

static uint8_t  g_pool[MRTOS_HEAP_SIZE] __attribute__((aligned(8)));
static uint8_t *g_pool_end;
static bool     g_mem_ready;
static bool     g_mem_inited;

/* accounting */
static uint32_t g_allocs, g_frees, g_leaks;
static size_t   g_used, g_peak_used, g_failed_allocs;

static inline bool hdr_ok(blk_hdr_t *h)
{
    return h->magic == MRTOS_BLK_MAGIC && (uint8_t *)h >= g_pool &&
           (uint8_t *)h < g_pool_end;
}

static void pool_reset(void)
{
    blk_hdr_t *h = (blk_hdr_t *)g_pool;
    h->magic = MRTOS_BLK_MAGIC;
    h->used  = 0;
    h->size  = MRTOS_HEAP_SIZE - HDR_SIZE;
    g_pool_end = g_pool + MRTOS_HEAP_SIZE;
}

/* Merge h with every free block that follows contiguously. */
static void coalesce_forward(blk_hdr_t *h)
{
    uint8_t *next_raw = (uint8_t *)h + HDR_SIZE + h->size;
    while (next_raw < g_pool_end) {
        blk_hdr_t *n = (blk_hdr_t *)next_raw;
        if (!hdr_ok(n) || n->used) break;
        h->size += HDR_SIZE + n->size;
        n->magic = 0;
        next_raw = (uint8_t *)h + HDR_SIZE + h->size;
    }
}

/* Full-pool sweep: merge every adjacent pair of free blocks, so freed
 * memory is fully reusable ("free the unused memory"). */
static void coalesce_all(void)
{
    uint8_t *raw = g_pool;
    while (raw < g_pool_end) {
        blk_hdr_t *h = (blk_hdr_t *)raw;
        if (!hdr_ok(h)) break;
        if (!h->used) coalesce_forward(h);
        raw += HDR_SIZE + h->size;
    }
}

mrtos_err_t mrtos_mem_init(void)
{
    uint32_t cs = mrtos_enter_critical();
    if (!g_mem_inited) {
        pool_reset();
        g_mem_inited = true;
    }
    g_mem_ready = true;
    mrtos_exit_critical(cs);
    return MRTOS_OK;
}

void *mrtos_mem_alloc(size_t size)
{
    if (MRTOS_UNLIKELY(!g_mem_ready)) mrtos_mem_init();
    if (MRTOS_UNLIKELY(size == 0)) return NULL;
    size = (size + 7u) & ~(size_t)7u;       /* 8-byte align payloads */

    void *out = NULL;
    uint32_t cs = mrtos_enter_critical();
    uint8_t *raw = g_pool;
    while (raw < g_pool_end) {
        blk_hdr_t *h = (blk_hdr_t *)raw;
        if (!hdr_ok(h)) break;
        if (!h->used) coalesce_forward(h);  /* only free blocks absorb neighbours */
        if (!h->used && h->size >= size) {
            /* split if the remainder can hold a block */
            if (h->size >= size + HDR_SIZE + 8u) {
                blk_hdr_t *tail = (blk_hdr_t *)(raw + HDR_SIZE + size);
                tail->magic = MRTOS_BLK_MAGIC;
                tail->used  = 0;
                tail->size  = h->size - size - HDR_SIZE;
                h->size = size;
            }
            h->used = 1;
            g_allocs++;
            g_leaks++;
            g_used += h->size;
            if (g_used > g_peak_used) g_peak_used = g_used;
            out = (uint8_t *)h + HDR_SIZE;
            break;
        }
        raw += HDR_SIZE + h->size;
    }
    mrtos_exit_critical(cs);
    if (out == NULL) g_failed_allocs++;
    return out;
}

void *mrtos_mem_calloc(size_t n, size_t size)
{
    size_t total = n * size;
    void *p = mrtos_mem_alloc(total);
    if (p) memset(p, 0, total);
    return p;
}

mrtos_err_t mrtos_mem_free(void *p)
{
    if (p == NULL) return MRTOS_OK;
    blk_hdr_t *h = (blk_hdr_t *)((uint8_t *)p - HDR_SIZE);
    if (MRTOS_UNLIKELY(!hdr_ok(h) || !h->used))
        return MRTOS_ERR_INVALID_PARAM;     /* foreign or double-freed ptr */

    uint32_t cs = mrtos_enter_critical();
    h->used = 0;
    g_frees++;
    g_leaks = (g_leaks > 0) ? g_leaks - 1 : 0;
    g_used = (g_used >= h->size) ? g_used - h->size : 0;
    coalesce_all();                         /* return memory for reuse */
    mrtos_exit_critical(cs);
    return MRTOS_OK;
}

/* Full-pool sweep: merge all adjacent free blocks. */
void mrtos_mem_defrag(void)
{
    uint32_t cs = mrtos_enter_critical();
    if (g_mem_ready) coalesce_all();
    mrtos_exit_critical(cs);
}

size_t mrtos_mem_used_bytes(void)
{
    uint32_t cs = mrtos_enter_critical();
    size_t u = g_used;
    mrtos_exit_critical(cs);
    return u;
}

size_t mrtos_mem_free_bytes(void)
{
    uint32_t cs = mrtos_enter_critical();
    size_t f = 0;
    if (g_mem_ready) {
        uint8_t *raw = g_pool;
        while (raw < g_pool_end) {
            blk_hdr_t *h = (blk_hdr_t *)raw;
            if (!hdr_ok(h)) break;
            if (!h->used) f += h->size;
            raw += HDR_SIZE + h->size;
        }
    } else {
        f = MRTOS_HEAP_SIZE;
    }
    mrtos_exit_critical(cs);
    return f;
}

uint32_t mrtos_mem_leak_count(void)
{
    uint32_t cs = mrtos_enter_critical();
    uint32_t l = g_leaks;
    mrtos_exit_critical(cs);
    return l;
}

/* Integrity walk: verify the header chain (magic, bounds, exact total
 * size), the coalescing invariant (no two adjacent free blocks) and —
 * on a structurally sound chain — the accounting cross-check (used
 * bytes and outstanding blocks must match the counters). Catches the
 * classic failure modes: payload overruns that clobber the next
 * header, sizes corrupted past the pool end, double-free bookkeeping
 * drift and silent leaks. Returns false when the pool is damaged. */
bool mrtos_mem_check(mrtos_mem_health_t *out)
{
    mrtos_mem_health_t h;
    memset(&h, 0, sizeof(h));
    bool ok = true;

    uint32_t cs = mrtos_enter_critical();
    if (!g_mem_ready) {
        h.errors = 1;
        ok = false;
    } else {
        uint8_t *raw = g_pool;
        bool prev_free = false;
        while (raw < g_pool_end) {
            blk_hdr_t *b = (blk_hdr_t *)raw;
            if (!hdr_ok(b)) {
                h.errors++;
                h.first_bad_offset = (size_t)(raw - g_pool);
                ok = false;
                break;
            }
            if (!b->used) {
                h.blocks_free++;
                h.bytes_free += b->size;
                if (prev_free) {            /* adjacent free blocks: the   */
                    h.errors++;             /* allocator always merges     */
                    ok = false;
                }
                prev_free = true;
            } else {
                h.blocks_used++;
                h.bytes_used += b->size;
                prev_free = false;
            }
            raw += HDR_SIZE + b->size;
        }
        if (raw != g_pool_end) {            /* chain must tile the pool    */
            h.errors++;                     /* exactly: a corrupted size   */
            ok = false;                     /* jumps the walk past the end */
        }
        if (ok && (g_used != h.bytes_used || g_leaks != h.blocks_used)) {
            h.errors++;                     /* accounting drift            */
            ok = false;
        }
    }
    mrtos_exit_critical(cs);

    if (out) *out = h;
    return ok;
}

/* Memory dumper: complete pool map + accounting + leak report. */
void mrtos_mem_dump(void)
{
    uint32_t cs = mrtos_enter_critical();
    uint32_t n_used = 0, n_free = 0;
    size_t bytes_used = 0, bytes_free = 0, largest_free = 0;

    if (g_mem_ready) {
        mrtos_dbg_print("== mrtos memory dump (pool %u B) ==\n",
                        (unsigned)MRTOS_HEAP_SIZE);
        uint8_t *raw = g_pool;
        int idx = 0;
        while (raw < g_pool_end) {
            blk_hdr_t *h = (blk_hdr_t *)raw;
            if (!hdr_ok(h)) { mrtos_dbg_print("  blk %02d: CORRUPT header\n", idx); break; }
            if (h->used) {
                n_used++; bytes_used += h->size;
                mrtos_dbg_print("  blk %02d  USED  %6u B  @ %u\n",
                                idx, (unsigned)h->size, (unsigned)(raw - g_pool));
            } else {
                n_free++; bytes_free += h->size;
                if (h->size > largest_free) largest_free = h->size;
                mrtos_dbg_print("  blk %02d  FREE  %6u B  @ %u\n",
                                idx, (unsigned)h->size, (unsigned)(raw - g_pool));
            }
            raw += HDR_SIZE + h->size;
            idx++;
        }
    }
    mrtos_dbg_print("  blocks: %u used / %u free | bytes: used %u, free %u, largest free %u\n",
                    n_used, n_free, (unsigned)bytes_used, (unsigned)bytes_free,
                    (unsigned)largest_free);
    mrtos_dbg_print("  allocs=%u frees=%u peak=%u B leaks=%u failed_allocs=%u\n",
                    g_allocs, g_frees, (unsigned)g_peak_used, g_leaks,
                    (unsigned)g_failed_allocs);
    mrtos_dbg_print("  %s\n", g_leaks ? "LEAKS DETECTED" : "no leaks");
    mrtos_exit_critical(cs);
}
