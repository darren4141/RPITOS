#include "arch.h"
#include "command_server.h"
#include "companion_core.h"
#include "gentimer.h"
#include "gic.h"
#include "gpio.h"
#include "heap.h"
#include "jtag.h"
#include "mutex.h"
#include "scheduler.h"
#include "semaphore.h"
#include "software_timer.h"
#include "task.h"
#include "uart.h"
#include "watchdog.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RUNNER_PRIORITY  TASK_PRIORITY_3
#define LOWER            TASK_PRIORITY_2
#define HIGHER           TASK_PRIORITY_4

#define CHURN_TASKS      10000U
#define CHURN_BATCH      4U
#define RACE_WAITERS     4U
#define RACE_GIVES       3000U
#define RACE_LIMIT_MS    20000U
#define JOIN_LIMIT_MS    1000

static const uint32_t hz = 1000;
static uint32_t clk_freq;
static uint32_t core1_clk_freq;
static volatile uint64_t tick_count;
static volatile uint64_t core1_tick_count;

static UartConfig uart_config = {
  .tx_pin = 14,
  .rx_pin = 15,
  .alt_func = GPIO_FUNC_ALT0,
  .baudrate = UART_BAUDRATE_115200,
  .mode = UART_MODE_BUFFERED_TASK,
  .is_dma_enabled = true,
  .dma_channel = UART_DEFAULT_DMA_CHANNEL,
  .task_stack_words = 2048,
  .task_priority = TASK_PRIORITY_5,
};

static WatchdogConfig watchdog_config = {
  .timeout_s = 5,
  .policy = WATCHDOG_RESET_POLICY_FORCE_UPDATE,
  .tolerance = 2,
  .confirm_delay_ms = 1000,
};

// ── Checks ────────────────────────────────────────────────────────────────────

static const char *case_name;
static uint32_t case_failures;
static uint32_t failed_cases;

#define CHECK(cond)                                                    \
        do {                                                           \
          if (!(cond)) {                                               \
            case_failures++;                                           \
            uart_printf("FAIL %s: line %u\r\n", case_name, __LINE__);  \
          }                                                            \
        } while (0)

static void print_heap(void)
{
  HeapStats stats;
  heap_get_stats(&stats);
  uart_printf("heap: free %u, largest %u, lowest %u\r\n", stats.free, stats.largest_free, stats.lowest_free);
}

static void run_case(const char *name, void (*test)(void))
{
  case_name = name;
  case_failures = 0U;
  test();
  if (case_failures == 0U) {
    uart_printf("case %s: pass\r\n", name);
  }
  else {
    failed_cases++;
  }
  print_heap();
}

// ── Tasks the cases start ─────────────────────────────────────────────────────

static volatile uint32_t runs;
static Semaphore sem;
static Mutex mtx;
static TaskControlBlock *sleeper;

static void count_task(void *params)
{
  (void)params;
  uint32_t cpsr = arch_irq_save();
  runs++;
  arch_irq_restore(cpsr);
}

static void sleep_task(void *params)
{
  (void)params;
  while (1) {
    task_delay_ms(1000U);
  }
}

static void short_task(void *params)
{
  (void)params;
  task_delay_ms(50U);
}

static void wait_forever_task(void *params)
{
  (void)params;
  semaphore_take(&sem, SEMAPHORE_TAKE_BLOCKING);
  runs++;   // the cases delete this task before that can happen
}

static void wait_timeout_task(void *params)
{
  (void)params;
  semaphore_take(&sem, 60000);
  runs++;
}

static void wait_mutex_task(void *params)
{
  (void)params;
  mutex_lock(&mtx, -1);
  runs++;
}

static void join_task(void *params)
{
  (void)params;
  task_join(sleeper, TASK_JOIN_BLOCKING);
  runs++;
}

static void hold_mutex_task(void *params)
{
  (void)params;
  mutex_lock(&mtx, -1);
  task_delay_ms(50U);
  mutex_unlock(&mtx);
}

static TaskControlBlock *start(TaskFunction function, uint16_t stack_depth, TaskPriorityLevel priority)
{
  TaskControlBlock *tcb = NULL;
  CHECK(task_create(function, stack_depth, priority, NULL, "test", &tcb) == E_OK);
  return tcb;
}

// ── Cases ─────────────────────────────────────────────────────────────────────

static void test_heap(void)
{
  HeapStats before, after;
  heap_get_stats(&before);

  void *a = heap_malloc(1000U);
  void *b = heap_malloc(2000U);
  void *c = heap_malloc(3000U);
  CHECK((a != NULL) && (b != NULL) && (c != NULL));
  CHECK(heap_malloc(before.total) == NULL);

  CHECK(heap_free(b) == E_OK);
  CHECK(heap_free(b) == E_CORRUPTED);
  CHECK(heap_free(a) == E_OK);
  CHECK(heap_free(c) == E_OK);
  CHECK(heap_free(&before) == E_INVALID_ARGS);

  heap_get_stats(&after);
  CHECK(after.free == before.free);
  CHECK(after.largest_free == before.largest_free);
  CHECK(after.used_blocks == before.used_blocks);
}

// Batches of tasks, some ending before the runner continues and some after,
// joined in a different order each time.
static void test_churn(void)
{
  static const uint16_t stack_depths[] = { 256, 1024, 512, 2048, 384 };
  runs = 0U;

  for (uint32_t i = 0; (i < CHURN_TASKS) && (case_failures == 0U); i += CHURN_BATCH) {
    TaskControlBlock *tasks[CHURN_BATCH];
    for (uint32_t j = 0; j < CHURN_BATCH; j++) {
      tasks[j] = start(count_task, stack_depths[((i / CHURN_BATCH) + j) % 5U], ((j % 2U) == 0U) ? LOWER : HIGHER);
    }
    for (uint32_t j = 0; (j < CHURN_BATCH) && (case_failures == 0U); j++) {
      CHECK(task_join(tasks[(j + (i / CHURN_BATCH)) % CHURN_BATCH], JOIN_LIMIT_MS) == E_OK);
    }
  }
  CHECK(runs == CHURN_TASKS);
  uart_printf("churn: %u tasks ran\r\n", runs);
}

static void test_slots(void)
{
  uint32_t first_count = 0U;

  for (uint32_t round = 0; round < 2U; round++) {
    TaskControlBlock *tasks[MAX_NUM_TASKS];
    uint32_t count = 0U;
    while ((count < MAX_NUM_TASKS)
           && (task_create(sleep_task, 256, LOWER, NULL, "test", &tasks[count]) == E_OK)) {
      count++;
    }
    CHECK((count > 0U) && (count < MAX_NUM_TASKS));
    CHECK(task_create(sleep_task, 256, LOWER, NULL, "test", &tasks[count]) == E_RESOURCE_EXHAUSTED);
    task_delay_ms(5U);   // let them all fall asleep
    for (uint32_t i = 0; i < count; i++) {
      CHECK(task_delete(tasks[i]) == E_OK);
    }

    if (round == 0U) {
      first_count = count;
    }
    CHECK(count == first_count);
  }
  uart_printf("slots: %u free\r\n", first_count);
}

static void test_delete(void)
{
  runs = 0U;
  semaphore_init(&sem, 10U, 0U, "test");
  mutex_init(&mtx, "test");
  CHECK(mutex_lock(&mtx, 0) == E_OK);

  // Lower priority than this task, so it has never run
  CHECK(task_delete(start(count_task, 256, LOWER)) == E_OK);

  sleeper = start(sleep_task, 256, HIGHER);
  TaskControlBlock *forever = start(wait_forever_task, 256, HIGHER);
  TaskControlBlock *timeout = start(wait_timeout_task, 256, HIGHER);
  TaskControlBlock *locker = start(wait_mutex_task, 256, HIGHER);
  TaskControlBlock *joiner = start(join_task, 256, HIGHER);
  task_delay_ms(5U);
  CHECK(sem.semaphore_blocked_list.num_items == 2U);
  CHECK(mtx.mutex_blocked_list.num_items == 1U);

  // The new task reuses the joiner's slot, and must not be woken in its place
  CHECK(task_delete(joiner) == E_OK);
  TaskControlBlock *reused = start(wait_forever_task, 256, HIGHER);
  CHECK(reused == joiner);
  task_delay_ms(5U);
  CHECK(task_delete(sleeper) == E_OK);
  task_delay_ms(5U);
  CHECK(sem.semaphore_blocked_list.num_items == 3U);

  CHECK(task_delete(forever) == E_OK);
  CHECK(sem.semaphore_blocked_list.num_items == 2U);
  CHECK(task_delete(reused) == E_OK);
  CHECK(task_delete(timeout) == E_OK);
  CHECK(task_delete(locker) == E_OK);

  // Nothing is waiting any more, so these must not go to a deleted task
  CHECK(semaphore_give(&sem) == E_OK);
  CHECK(semaphore_take(&sem, 0) == E_OK);
  mutex_unlock(&mtx);
  CHECK(mutex_lock(&mtx, 0) == E_OK);
  mutex_unlock(&mtx);
  CHECK(runs == 0U);
}

static void test_owner(void)
{
  mutex_init(&mtx, "test");

  // First it locks a free mutex, then it is handed one it waited for
  for (uint32_t round = 0; round < 2U; round++) {
    if (round == 1U) {
      CHECK(mutex_lock(&mtx, 0) == E_OK);
    }
    TaskControlBlock *owner = start(hold_mutex_task, 256, HIGHER);
    task_delay_ms(5U);
    if (round == 1U) {
      mutex_unlock(&mtx);
      task_delay_ms(5U);
    }

    CHECK(task_delete(owner) == E_BUSY);
    CHECK(task_join(owner, JOIN_LIMIT_MS) == E_OK);
    CHECK(mutex_lock(&mtx, 0) == E_OK);
    mutex_unlock(&mtx);
  }
}

static void test_join(void)
{
  TaskControlBlock *task = start(short_task, 256, HIGHER);
  uint64_t begin = scheduler_get_tick_count();
  CHECK(task_join(task, 0) == E_TIMED_OUT);
  CHECK(task_join(task, 20) == E_TIMED_OUT);
  uint64_t waited = scheduler_get_tick_count() - begin;
  CHECK((waited >= 20U) && (waited <= 22U));

  CHECK(task_join(task, TASK_JOIN_BLOCKING) == E_OK);
  waited = scheduler_get_tick_count() - begin;
  CHECK((waited >= 50U) && (waited <= 53U));
  CHECK(task_join(task, 0) == E_OK);      // had ended already
  CHECK(task_delete(task) == E_OK);

  CHECK(task_join(scheduler_get_current_task(), 0) == E_INVALID_ARGS);
  CHECK(task_delete(scheduler_get_current_task()) == E_INVALID_ARGS);
  CHECK(task_delete(NULL) == E_INVALID_ARGS);
}

// ── Timeouts racing a wake-up from core 1 ─────────────────────────────────────

static Semaphore race_start;
static TaskControlBlock *race_giver;
static volatile uint32_t race_given;
static volatile bool race_giver_done;
static volatile bool race_stop;
static volatile uint32_t race_taken[RACE_WAITERS];
static volatile uint32_t race_timeouts[RACE_WAITERS];

// Core 1. Gives once per core 0 tick, sweeping from 30 us before it to 10 us after.
static void race_give_task(void *params)
{
  (void)params;
  uint32_t us = arch_counter_freq() / 1000000U;
  uint32_t given = 0U;
  semaphore_take(&race_start, SEMAPHORE_TAKE_BLOCKING);

  for (uint32_t i = 0; i < RACE_GIVES; i++) {
    uint64_t tick = tick_count;
    while (tick_count == tick) {
    }
    uint64_t give_at = arch_counter_read() + ((970U + (i % 40U)) * us);
    while (arch_counter_read() < give_at) {
    }
    if (semaphore_give(&sem) == E_OK) {
      given++;
    }
  }
  race_given = given;
  race_giver_done = true;

  while (1) {
    task_delay_ms(1000U);
  }
}

static void race_wait_task(void *params)
{
  uint32_t index = (uint32_t)(uintptr_t)params;
  while (!race_stop) {
    if (semaphore_take(&sem, 1) == E_OK) {
      race_taken[index]++;
    }
    else {
      race_timeouts[index]++;
    }
  }
}

static void core1_main(void)
{
  gic_percore_init();
  gentimer_init(&core1_clk_freq, hz);
  scheduler_init(1U, &core1_clk_freq, hz, &core1_tick_count);
  task_create(race_give_task, 1024, TASK_PRIORITY_1, NULL, "giver", &race_giver);
  arch_irq_enable();
  scheduler_start();
}

static void test_race(void)
{
  TaskControlBlock *waiters[RACE_WAITERS];
  semaphore_init(&sem, SEMAPHORE_MAX_COUNT_UNLIMITED, 0U, "test");

  for (uint32_t i = 0; i < RACE_WAITERS; i++) {
    CHECK(task_create(race_wait_task, 512, HIGHER, (void *)(uintptr_t)i, "waiter", &waiters[i]) == E_OK);
  }
  semaphore_give(&race_start);

  for (uint32_t ms = 0; !race_giver_done && (ms < RACE_LIMIT_MS); ms += 10U) {
    task_delay_ms(10U);
  }
  CHECK(race_giver_done);
  race_stop = true;

  uint32_t taken = 0U, timeouts = 0U;
  for (uint32_t i = 0; i < RACE_WAITERS; i++) {
    CHECK(task_join(waiters[i], JOIN_LIMIT_MS) == E_OK);
    taken += race_taken[i];
    timeouts += race_timeouts[i];
  }
  while (semaphore_take(&sem, 0) == E_OK) {
    taken++;
  }
  uart_printf("race: given %u, taken %u, timeouts %u\r\n", race_given, taken, timeouts);
  CHECK(taken == race_given);
  CHECK(sem.semaphore_blocked_list.num_items == 0U);

  // The giver is on core 1, so core 0 may not end it
  CHECK(task_delete(race_giver) == E_NOTSUPP);
  CHECK(task_join(race_giver, 0) == E_NOTSUPP);
}

// ── Setup ─────────────────────────────────────────────────────────────────────

static void runner_task(void *params)
{
  (void)params;
  task_delay_ms(1500U);   // after the watchdog has confirmed the slot
  uart_print("memory: start\r\n");
  print_heap();

  run_case("heap", test_heap);
  run_case("churn", test_churn);
  run_case("slots", test_slots);
  run_case("delete", test_delete);
  run_case("owner", test_owner);
  run_case("join", test_join);
  run_case("race", test_race);

  uart_printf("memory: done, %u failed\r\n", failed_cases);
}

void kmain(void)
{
  jtag_gpio_init();

  uart_init(&uart_config);
  uart_print("\r\n=== test/memory ===\r\n");

  scheduler_init(0, &clk_freq, hz, &tick_count);
  uart_task_start();
  command_server_start("memory");

  TaskControlBlock *tcb;
  task_create(runner_task, 2048, RUNNER_PRIORITY, NULL, "runner", &tcb);

  software_timer_init();
  software_timer_start();

  watchdog_init(&watchdog_config);
  watchdog_task_start();

  gic_distributor_init();
  gic_percore_init();
  gentimer_init(&clk_freq, hz);

  semaphore_init(&race_start, 1U, 0U, "test");
  companion_core_start(1U, core1_main);

  // A/B trial boot: confirm this app slot now that init succeeded.
  wdt_meta_confirm_slot();

  arch_irq_enable();

  scheduler_start();
}
