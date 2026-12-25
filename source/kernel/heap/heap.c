#include "heap.h"

#include <stddef.h>

#include "arch.h"
#include "interrupts.h"
#include "spinlock.h"

#define HEAP_SIZE_BYTES (65536 * sizeof(arch_stack_t))   // 256KB, or 512KB on 64-bit

static uint8_t heap[HEAP_SIZE_BYTES] __attribute__((aligned(ARCH_STACK_ALIGN)));
static uint32_t heap_offset = 0;

// Guards heap_offset: task_create() on any core calls heap_malloc()
static Spinlock heap_lock;

void *heap_malloc(uint32_t size)
{
  size = (size + ARCH_STACK_ALIGN - 1) & ~(uint32_t)(ARCH_STACK_ALIGN - 1);

  // enter_critical() is required alongside the spinlock,
  uint32_t cpsr = enter_critical();
  spinlock_acquire(&heap_lock);

  if (heap_offset + size > HEAP_SIZE_BYTES) {
    spinlock_release(&heap_lock);
    exit_critical(cpsr);
    return NULL;
  }

  void *block_start = &heap[heap_offset];
  heap_offset += size;

  spinlock_release(&heap_lock);
  exit_critical(cpsr);
  return block_start;
}
