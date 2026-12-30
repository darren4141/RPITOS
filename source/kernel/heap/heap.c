#include "heap.h"

#include <stdbool.h>
#include <stddef.h>

#include "arch.h"
#include "interrupts.h"
#include "spinlock.h"

#define HEAP_SIZE_BYTES (65536 * sizeof(arch_stack_t))   // 256KB, or 512KB on 64-bit
#define HEAP_ALIGN      16U

#define BLOCK_USED      0xA110CA7EU
#define BLOCK_FREE      0xF4EEB10CU

// Header in front of every block, free or used. See docs.md.
typedef struct Block {
  uint32_t size;        // whole block, header included
  uint32_t marker;      // BLOCK_USED or BLOCK_FREE
  struct Block *next;   // next free block by address; NULL while used
} __attribute__((aligned(HEAP_ALIGN))) Block;

#define MIN_BLOCK_SIZE (sizeof(Block) + HEAP_ALIGN)

static uint8_t heap[HEAP_SIZE_BYTES] __attribute__((aligned(HEAP_ALIGN)));
static Block *free_list;   // sorted by address
static uint32_t free_bytes;
static uint32_t lowest_free_bytes;
static uint32_t used_blocks;
static bool heap_ready;

// Guards everything above: tasks on any core allocate and free
static Spinlock heap_lock;

static uint32_t heap_lock_acquire(void)
{
  uint32_t cpsr = enter_critical();
  spinlock_acquire(&heap_lock);

  if (!heap_ready) {
    free_list = (Block *)heap;
    free_list->size = HEAP_SIZE_BYTES;
    free_list->marker = BLOCK_FREE;
    free_list->next = NULL;
    free_bytes = HEAP_SIZE_BYTES;
    lowest_free_bytes = HEAP_SIZE_BYTES;
    heap_ready = true;
  }
  return cpsr;
}

static void heap_lock_release(uint32_t cpsr)
{
  spinlock_release(&heap_lock);
  exit_critical(cpsr);
}

void *heap_malloc(uint32_t size)
{
  if ((size == 0U) || (size > (HEAP_SIZE_BYTES - sizeof(Block)))) {
    return NULL;
  }
  size = (size + sizeof(Block) + HEAP_ALIGN - 1U) & ~(HEAP_ALIGN - 1U);

  uint32_t cpsr = heap_lock_acquire();

  // Smallest block that fits, so large ones stay whole
  Block **best = NULL;
  for (Block **link = &free_list; *link != NULL; link = &(*link)->next) {
    if (((*link)->size >= size) && ((best == NULL) || ((*link)->size < (*best)->size))) {
      best = link;
      if ((*link)->size == size) {
        break;
      }
    }
  }
  if (best == NULL) {
    heap_lock_release(cpsr);
    return NULL;
  }

  Block *block = *best;
  if ((block->size - size) >= MIN_BLOCK_SIZE) {
    Block *rest = (Block *)((uint8_t *)block + size);
    rest->size = block->size - size;
    rest->marker = BLOCK_FREE;
    rest->next = block->next;
    *best = rest;
    block->size = size;
  }
  else {
    *best = block->next;
  }
  block->marker = BLOCK_USED;
  block->next = NULL;

  used_blocks++;
  free_bytes -= block->size;
  if (free_bytes < lowest_free_bytes) {
    lowest_free_bytes = free_bytes;
  }

  heap_lock_release(cpsr);
  return block + 1;
}

// Joins a free block with the free one after it, if they touch.
static void heap_merge_with_next(Block *block)
{
  Block *next = block->next;
  if ((next != NULL) && (((uint8_t *)block + block->size) == (uint8_t *)next)) {
    block->size += next->size;
    block->next = next->next;
  }
}

static bool heap_header_is_valid(const Block *block)
{
  uint32_t offset = (uint32_t)((const uint8_t *)block - heap);
  return (block->marker == BLOCK_USED)
         && (block->size >= MIN_BLOCK_SIZE)
         && ((block->size % HEAP_ALIGN) == 0U)
         && (block->size <= (HEAP_SIZE_BYTES - offset));
}

StatusCode heap_free(void *ptr)
{
  if (ptr == NULL) {
    return E_OK;
  }

  uintptr_t address = (uintptr_t)ptr;
  uintptr_t start = (uintptr_t)heap;
  if ((address < (start + sizeof(Block))) || (address >= (start + HEAP_SIZE_BYTES))
      || ((address % HEAP_ALIGN) != 0U)) {
    return E_INVALID_ARGS;
  }

  Block *block = (Block *)ptr - 1;
  uint32_t cpsr = heap_lock_acquire();

  if (!heap_header_is_valid(block)) {
    heap_lock_release(cpsr);
    return E_CORRUPTED;
  }

#ifdef HEAP_FILL_FREED
  for (uint8_t *p = ptr; p < ((uint8_t *)block + block->size); p++) {
    *p = 0xDD;
  }
#endif

  used_blocks--;
  free_bytes += block->size;

  Block *prev = NULL;
  Block *next = free_list;
  while ((next != NULL) && (next < block)) {
    prev = next;
    next = next->next;
  }

  block->marker = BLOCK_FREE;
  block->next = next;
  if (prev != NULL) {
    prev->next = block;
  }
  else {
    free_list = block;
  }

  heap_merge_with_next(block);
  if (prev != NULL) {
    heap_merge_with_next(prev);
  }

  heap_lock_release(cpsr);
  return E_OK;
}

void heap_get_stats(HeapStats *stats)
{
  uint32_t cpsr = heap_lock_acquire();

  uint32_t largest = 0U;
  for (const Block *block = free_list; block != NULL; block = block->next) {
    if (block->size > largest) {
      largest = block->size;
    }
  }

  stats->total = HEAP_SIZE_BYTES;
  stats->free = free_bytes;
  stats->lowest_free = lowest_free_bytes;
  stats->largest_free = (largest > 0U) ? (largest - sizeof(Block)) : 0U;
  stats->used_blocks = used_blocks;

  heap_lock_release(cpsr);
}
