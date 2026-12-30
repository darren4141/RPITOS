#ifndef HEAP_H
#define HEAP_H

#include <stdint.h>

#include "status.h"

/**
 * @brief Snapshot of the heap, in bytes. Block headers count as used.
 */
typedef struct {
  uint32_t total;
  uint32_t free;
  uint32_t lowest_free;    // least `free` has ever been
  uint32_t largest_free;   // largest heap_malloc() that would succeed now
  uint32_t used_blocks;    // allocations not yet freed
} HeapStats;

/**
 * @brief Allocate size bytes from the kernel heap, aligned to 16 bytes.
 * @return NULL if size is 0 or no free block is large enough.
 * @note Safe from any core. Don't call from an interrupt: the search time varies.
 */
void *heap_malloc(uint32_t size);

/**
 * @brief Give back a block returned by heap_malloc(). NULL is allowed and does nothing.
 * @return E_INVALID_ARGS if ptr can't be a heap block, E_CORRUPTED if it was
 * already freed or its header was overwritten. The heap is unchanged in both cases.
 * @note Safe from any core. Don't call from an interrupt: the search time varies.
 */
StatusCode heap_free(void *ptr);

/**
 * @brief Read the current heap usage.
 */
void heap_get_stats(HeapStats *stats);

#endif
