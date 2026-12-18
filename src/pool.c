/*
 * Micro-RTOS — fixed-block memory pool allocator.
 *
 * Deterministic O(1) allocation from a caller-owned static buffer.
 * Ideal for ISR-safe fixed-size messages, packet buffers and driver
 * buffers where the heap is too slow or non-deterministic.
 *
 * Design:
 *   - intrusive free list: the first word of each free block stores the
 *     next free pointer, so a pool costs zero extra RAM besides the
 *     caller's buffer and the small control structure
 *   - block size is rounded up to the platform word size for alignment
 *   - mrtos_pool_free() validates ownership (range + alignment) and
 *     detects double-frees by scanning the free list (pools are small)
 *   - high-water mark (min_free) exposes worst-case pool pressure
 *
 * SPDX-License-Identifier: MIT
 */
#include "micro_rtos.h"
#include <string.h>

#define MRTOS_POOL_MAGIC_FREE ((uintptr_t)0)   /* end-of-list marker  */

mrtos_err_t mrtos_pool_init(mrtos_pool_t *p, void *buf,
                            size_t buf_size, size_t block_size)
{
    if (!p || !buf || buf_size == 0 || block_size == 0)
        return MRTOS_ERR_INVALID_PARAM;

    /* round block size up to word alignment */
    const size_t word = sizeof(uintptr_t);
    block_size = (block_size + (word - 1)) & ~(size_t)(word - 1);
    if (block_size < word) block_size = word;

    const uint32_t count = (uint32_t)(buf_size / block_size);
    if (count == 0)
        return MRTOS_ERR_INVALID_PARAM;     /* buffer too small */

    p->base        = (uint8_t *)buf;
    p->block_size  = block_size;
    p->block_count = count;
    p->free_count  = count;
    p->min_free    = count;
    p->ready       = true;

    /* build the intrusive free list: blocks chained through their
     * first word, in increasing address order (cache friendly) */
    p->free_head = p->base;
    for (uint32_t i = 0; i < count - 1u; i++) {
        void **blk = (void **)(p->base + i * block_size);
        *blk = (void *)(p->base + (i + 1u) * block_size);
    }
    void **last = (void **)(p->base + (count - 1u) * block_size);
    *last = NULL;
    return MRTOS_OK;
}

void *mrtos_pool_alloc(mrtos_pool_t *p)
{
    if (!p || !p->ready || p->free_count == 0)
        return NULL;

    uint32_t state = mrtos_enter_critical();
    void *blk = p->free_head;
    if (!blk) {
        mrtos_exit_critical(state);
        return NULL;
    }
    /* pop from the intrusive free list */
    p->free_head  = *(void **)blk;
    p->free_count--;
    if (p->free_count < p->min_free)
        p->min_free = p->free_count;    /* worst-case pressure mark */
    mrtos_exit_critical(state);
    return blk;
}

mrtos_err_t mrtos_pool_free(mrtos_pool_t *p, void *blk)
{
    if (!p || !p->ready || !blk)
        return MRTOS_ERR_INVALID_PARAM;

    const uint8_t *b = (const uint8_t *)blk;
    /* ownership check: inside pool range and word aligned */
    if (b < p->base ||
        b >= p->base + p->block_count * p->block_size)
        return MRTOS_ERR_INVALID_PARAM;         /* foreign pointer   */
    if (((size_t)(b - p->base)) % p->block_size != 0)
        return MRTOS_ERR_INVALID_PARAM;         /* misaligned        */

    /* double-free detection: scan the free list (pools are small) */
    uint32_t state = mrtos_enter_critical();
    for (void *it = p->free_head; it; it = *(void **)it) {
        if (it == blk) {
            mrtos_exit_critical(state);
            return MRTOS_ERR_INVALID_PARAM;     /* already free      */
        }
    }
    *(void **)blk = p->free_head;
    p->free_head = blk;
    p->free_count++;
    mrtos_exit_critical(state);
    return MRTOS_OK;
}

size_t mrtos_pool_count(const mrtos_pool_t *p)
{
    return (p && p->ready) ? p->free_count : 0;
}

uint32_t mrtos_pool_min_free(const mrtos_pool_t *p)
{
    return (p && p->ready) ? p->min_free : 0;
}
