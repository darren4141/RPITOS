// Runs the kernel allocator on the PC: make test
// Includes heap.c so the tests can look inside the block list.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../source/kernel/heap/heap.c"

static int checks;

#define CHECK(cond)                                                \
        do {                                                       \
          checks++;                                                \
          if (!(cond)) {                                           \
            printf("%s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            exit(1);                                               \
          }                                                        \
        } while (0)

static void reset_heap(void)
{
  memset(heap, 0xEE, sizeof(heap));
  heap_ready = false;
  used_blocks = 0;
}

// Walks every block from start to end: they must fill the heap exactly, and
// the free list must hold exactly the free ones, in order and fully merged.
static void check_heap(void)
{
  uint32_t offset = 0, free_total = 0, used = 0, largest = 0;
  const Block *expected_free = free_list;
  bool previous_free = false;

  while (offset < HEAP_SIZE_BYTES) {
    const Block *block = (const Block *)&heap[offset];
    CHECK((block->marker == BLOCK_USED) || (block->marker == BLOCK_FREE));
    CHECK((block->size >= MIN_BLOCK_SIZE) && ((block->size % HEAP_ALIGN) == 0U));
    if (block->marker == BLOCK_FREE) {
      CHECK(!previous_free);
      CHECK(block == expected_free);
      expected_free = block->next;
      free_total += block->size;
      if (block->size > largest) {
        largest = block->size;
      }
    }
    else {
      used++;
    }
    previous_free = (block->marker == BLOCK_FREE);
    offset += block->size;
  }
  CHECK(offset == HEAP_SIZE_BYTES);
  CHECK(expected_free == NULL);

  HeapStats stats;
  heap_get_stats(&stats);
  CHECK(stats.total == HEAP_SIZE_BYTES);
  CHECK(stats.free == free_total);
  CHECK(stats.used_blocks == used);
  CHECK(stats.lowest_free <= stats.free);
  CHECK(stats.largest_free == ((largest > 0) ? (largest - sizeof(Block)) : 0));
}

static void check_empty(void)
{
  HeapStats stats;
  heap_get_stats(&stats);
  CHECK(stats.free == HEAP_SIZE_BYTES);
  CHECK(stats.used_blocks == 0);
  CHECK(free_list == (Block *)heap && free_list->next == NULL);
  check_heap();
}

static void test_basic(void)
{
  reset_heap();
  check_empty();
  for (uint32_t size = 1; size < 100; size++) {
    uint8_t *p = heap_malloc(size);
    CHECK(p != NULL);
    CHECK(((uintptr_t)p % HEAP_ALIGN) == 0);
    memset(p, 0xFF, size);
    check_heap();
    CHECK(heap_free(p) == E_OK);
    check_empty();
  }
}

// Frees three neighbours in every order; they must always end up as one block.
static void test_merge(void)
{
  static const int orders[6][3] = {
    { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 },
  };
  for (int o = 0; o < 6; o++) {
    reset_heap();
    void *p[3];
    for (int i = 0; i < 3; i++) {
      p[i] = heap_malloc(1000);
    }
    for (int i = 0; i < 3; i++) {
      CHECK(heap_free(p[orders[o][i]]) == E_OK);
      check_heap();
    }
    check_empty();
  }
}

static void test_best_fit(void)
{
  reset_heap();
  void *large = heap_malloc(4096);
  void *wall1 = heap_malloc(16);
  void *small = heap_malloc(1024);
  void *wall2 = heap_malloc(16);
  CHECK(heap_free(large) == E_OK);
  CHECK(heap_free(small) == E_OK);
  CHECK(heap_malloc(1024) == small);   // not carved out of the larger gap
  CHECK(heap_malloc(4096) == large);
  check_heap();
  CHECK(heap_free(wall1) == E_OK);
  CHECK(heap_free(wall2) == E_OK);
}

static void test_limits(void)
{
  reset_heap();
  CHECK(heap_malloc(0) == NULL);
  CHECK(heap_malloc(HEAP_SIZE_BYTES) == NULL);
  CHECK(heap_malloc(HEAP_SIZE_BYTES - sizeof(Block) + 1) == NULL);
  CHECK(heap_malloc(0xFFFFFFFFU) == NULL);
  CHECK(heap_malloc(0xFFFFFFF0U) == NULL);

  void *all = heap_malloc(HEAP_SIZE_BYTES - sizeof(Block));
  CHECK(all != NULL);
  check_heap();
  CHECK(heap_malloc(1) == NULL);
  CHECK(heap_free(all) == E_OK);
  check_empty();

  // Fill it with small blocks, then empty it: every other one first
  static void *blocks[HEAP_SIZE_BYTES / MIN_BLOCK_SIZE + 1];
  uint32_t count = 0;
  while ((blocks[count] = heap_malloc(16)) != NULL) {
    count++;
  }
  CHECK(count == HEAP_SIZE_BYTES / MIN_BLOCK_SIZE);
  check_heap();
  for (uint32_t i = 0; i < count; i += 2) {
    CHECK(heap_free(blocks[i]) == E_OK);
  }
  check_heap();
  CHECK(heap_malloc(32) == NULL);      // half free, but only in small pieces
  for (uint32_t i = 1; i < count; i += 2) {
    CHECK(heap_free(blocks[i]) == E_OK);
  }
  check_empty();
}

static void test_bad_frees(void)
{
  reset_heap();
  static uint8_t outside[64] __attribute__((aligned(16)));
  CHECK(heap_free(NULL) == E_OK);
  CHECK(heap_free(outside) == E_INVALID_ARGS);
  CHECK(heap_free(heap) == E_INVALID_ARGS);
  CHECK(heap_free(heap + HEAP_SIZE_BYTES) == E_INVALID_ARGS);

  uint8_t *a = heap_malloc(100);
  uint8_t *b = heap_malloc(100);
  uint8_t *c = heap_malloc(100);
  CHECK(heap_free(a + 4) == E_INVALID_ARGS);
  CHECK(heap_free(a + 16) == E_CORRUPTED);

  CHECK(heap_free(b) == E_OK);
  CHECK(heap_free(b) == E_CORRUPTED);  // double free
  CHECK(heap_free(a) == E_OK);         // absorbs b's header
  CHECK(heap_free(b) == E_CORRUPTED);
  CHECK(heap_free(a) == E_CORRUPTED);
  check_heap();

  // Writing past the end of `a` damages the header behind it
  a = heap_malloc(100);
  b = heap_malloc(100);
  memset(a, 0x5A, 112 + 8);
  CHECK(heap_free(b) == E_CORRUPTED);
  (void)c;
}

static void test_freed_memory_is_filled(void)
{
  reset_heap();
  uint8_t *p = heap_malloc(64);
  memset(p, 0x11, 64);
  CHECK(heap_free(p) == E_OK);
  for (int i = 0; i < 64; i++) {
    CHECK(p[i] == 0xDD);
  }
}

// Random allocations and frees, with each block's contents checked before it goes.
static void test_random(uint32_t seed)
{
  enum { SLOTS = 128 };
  uint8_t *blocks[SLOTS] = { 0 };
  uint32_t sizes[SLOTS] = { 0 };
  uint32_t failed = 0;

  reset_heap();
  srand(seed);
  for (int step = 0; step < 20000; step++) {
    int i = rand() % SLOTS;
    if (blocks[i] == NULL) {
      uint32_t size = 1U + (uint32_t)rand() % ((rand() % 2 == 0) ? 32768U : 512U);
      blocks[i] = heap_malloc(size);
      if (blocks[i] == NULL) {
        HeapStats stats;
        heap_get_stats(&stats);
        CHECK(size > stats.largest_free);
        failed++;
        continue;
      }
      sizes[i] = size;
      memset(blocks[i], i + 1, size);
    }
    else {
      for (uint32_t b = 0; b < sizes[i]; b++) {
        if (blocks[i][b] != (uint8_t)(i + 1)) {
          CHECK(!"block contents changed");
        }
      }
      CHECK(heap_free(blocks[i]) == E_OK);
      blocks[i] = NULL;
    }
    check_heap();
  }
  CHECK(failed > 0);   // otherwise running out was never tested
  for (int i = 0; i < SLOTS; i++) {
    CHECK(heap_free(blocks[i]) == E_OK);
  }
  check_empty();
}

int main(void)
{
  test_basic();
  test_merge();
  test_best_fit();
  test_limits();
  test_bad_frees();
  test_freed_memory_is_filled();
  for (uint32_t seed = 1; seed <= 10; seed++) {
    test_random(seed);
  }
  printf("heap: all tests passed (%d checks)\n", checks);
  return 0;
}
