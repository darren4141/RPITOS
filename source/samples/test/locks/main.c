#include "arch.h"
#include "companion_core.h"
#include "gentimer.h"
#include "gic.h"
#include "gpio.h"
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
#define STACK_WORDS      512
#define JOIN_LIMIT_MS    1000
#define NUM_WAITERS      5U
#define RACE_WAITERS     3U
#define RACE_UNLOCKS     2000U
#define RACE_LIMIT_MS    30000U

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
}

static Semaphore sem;
static Mutex mtx;
static Mutex mtx2;

static TaskControlBlock *start(TaskFunction function, TaskPriorityLevel priority, void *params)
{
  TaskControlBlock *tcb = NULL;
  CHECK(task_create(function, STACK_WORDS, priority, params, "test", &tcb) == E_OK);
  return tcb;
}

static void join(TaskControlBlock *task)
{
  CHECK(task_join(task, JOIN_LIMIT_MS) == E_OK);
}

// ── Who wakes first ───────────────────────────────────────────────────────────

// Started in this order. Highest priority first, then the longest waiting.
static const TaskPriorityLevel waiter_priorities[NUM_WAITERS] = {
  TASK_PRIORITY_2, TASK_PRIORITY_4, TASK_PRIORITY_1, TASK_PRIORITY_2, TASK_PRIORITY_4,
};
static const uint32_t expected_order[NUM_WAITERS] = { 1U, 4U, 0U, 3U, 2U };

static volatile uint32_t order[NUM_WAITERS];
static volatile uint32_t num_woken;

static void take_task(void *params)
{
  CHECK(semaphore_take(&sem, SEMAPHORE_TAKE_BLOCKING) == E_OK);
  order[num_woken++] = (uint32_t)(uintptr_t)params;
}

static void lock_task(void *params)
{
  CHECK(mutex_lock(&mtx, -1) == E_OK);
  order[num_woken++] = (uint32_t)(uintptr_t)params;
  CHECK(mutex_unlock(&mtx) == E_OK);
}

static void start_waiters(TaskFunction function, TaskControlBlock **tasks)
{
  num_woken = 0U;
  for (uint32_t i = 0; i < NUM_WAITERS; i++) {
    tasks[i] = start(function, waiter_priorities[i], (void *)(uintptr_t)i);
    task_delay_ms(3U);   // let it start waiting before the next one
  }
  CHECK(num_woken == 0U);
}

static void check_order(TaskControlBlock **tasks)
{
  CHECK(num_woken == NUM_WAITERS);
  for (uint32_t i = 0; i < NUM_WAITERS; i++) {
    CHECK(order[i] == expected_order[i]);
    join(tasks[i]);
  }
}

static void test_sem_order(void)
{
  TaskControlBlock *tasks[NUM_WAITERS];
  semaphore_init(&sem, NUM_WAITERS, 0U, "test");
  start_waiters(take_task, tasks);

  for (uint32_t i = 0; i < NUM_WAITERS; i++) {
    CHECK(semaphore_give(&sem) == E_OK);
    task_delay_ms(3U);
    CHECK(num_woken == (i + 1U));   // exactly one per give
  }
  check_order(tasks);
  CHECK(semaphore_take(&sem, 0) == E_TIMED_OUT);
}

static void test_mutex_order(void)
{
  TaskControlBlock *tasks[NUM_WAITERS];
  mutex_init(&mtx, "test");
  CHECK(mutex_lock(&mtx, 0) == E_OK);
  start_waiters(lock_task, tasks);

  CHECK(mutex_unlock(&mtx) == E_OK);
  task_delay_ms(10U);
  check_order(tasks);
  CHECK(mtx.state == MUTEX_STATE_UNLOCKED);
}

// ── Timeouts and misuse ───────────────────────────────────────────────────────

typedef struct {
  Mutex *mutex;
  int64_t timeout_ms;
  volatile StatusCode result;
  volatile uint32_t waited_ms;
} TimedLock;

static void timed_lock_task(void *params)
{
  TimedLock *lock = params;
  uint64_t begin = scheduler_get_tick_count();
  lock->result = mutex_lock(lock->mutex, lock->timeout_ms);
  lock->waited_ms = (uint32_t)(scheduler_get_tick_count() - begin);
  if (lock->result == E_OK) {
    CHECK(mutex_unlock(lock->mutex) == E_OK);
  }
}

static void test_mutex_timeout(void)
{
  mutex_init(&mtx, "test");
  CHECK(mutex_lock(&mtx, 0) == E_OK);

  TimedLock no_wait = { .mutex = &mtx, .timeout_ms = 0 };
  join(start(timed_lock_task, TASK_PRIORITY_4, &no_wait));
  CHECK((no_wait.result == E_TIMED_OUT) && (no_wait.waited_ms <= 1U));

  // The first two give up, in the opposite order to how they started waiting
  TimedLock slow = { .mutex = &mtx, .timeout_ms = 40 };
  TimedLock quick = { .mutex = &mtx, .timeout_ms = 20 };
  TimedLock lucky = { .mutex = &mtx, .timeout_ms = 500 };
  TaskControlBlock *slow_task = start(timed_lock_task, TASK_PRIORITY_4, &slow);
  TaskControlBlock *quick_task = start(timed_lock_task, TASK_PRIORITY_4, &quick);
  TaskControlBlock *lucky_task = start(timed_lock_task, TASK_PRIORITY_2, &lucky);
  task_delay_ms(5U);
  CHECK(mtx.mutex_blocked_list.num_items == 3U);
  join(quick_task);
  CHECK(mtx.mutex_blocked_list.num_items == 2U);
  join(slow_task);
  CHECK(mtx.mutex_blocked_list.num_items == 1U);
  CHECK((quick.result == E_TIMED_OUT) && (quick.waited_ms >= 20U) && (quick.waited_ms <= 22U));
  CHECK((slow.result == E_TIMED_OUT) && (slow.waited_ms >= 40U) && (slow.waited_ms <= 42U));

  // The mutex goes to the one still waiting, not to those that left
  CHECK(mutex_unlock(&mtx) == E_OK);
  join(lucky_task);
  CHECK((lucky.result == E_OK) && (lucky.waited_ms < 100U));
  CHECK(mtx.state == MUTEX_STATE_UNLOCKED);
  CHECK(mutex_lock(&mtx, 0) == E_OK);
  CHECK(mutex_unlock(&mtx) == E_OK);
}

static void unlock_task(void *params)
{
  *(volatile StatusCode *)params = mutex_unlock(&mtx);
}

static void test_mutex_errors(void)
{
  TaskControlBlock *self = scheduler_get_current_task();
  mutex_init(&mtx, "test");
  CHECK(mutex_unlock(&mtx) == E_INVALID_ARGS);   // not locked
  CHECK(mutex_lock(&mtx, -1) == E_OK);

  static const int64_t timeouts[] = { 0, 20, -1 };
  uint64_t begin = scheduler_get_tick_count();
  for (uint32_t i = 0; i < 3U; i++) {
    CHECK(mutex_lock(&mtx, timeouts[i]) == E_INVALID_ARGS);
  }
  CHECK((scheduler_get_tick_count() - begin) <= 1U);

  volatile StatusCode result = E_OK;
  join(start(unlock_task, TASK_PRIORITY_4, (void *)&result));
  CHECK(result == E_INVALID_ARGS);
  CHECK((mtx.mutex_owner == self) && (self->mutexes_owned == 1U));

  CHECK(mutex_unlock(&mtx) == E_OK);
  CHECK(mutex_unlock(&mtx) == E_INVALID_ARGS);
  CHECK(self->mutexes_owned == 0U);
}

// ── Priority inheritance after a timeout ──────────────────────────────────────

static void init_boosting(Mutex *mutex)
{
  mutex_init(mutex, "test");
  CHECK(mutex_set_inheritance(mutex, 1U) == E_OK);
}

// Holds both mutexes, or only the first, and releases one each time it is told to.
static void hold_task(void *params)
{
  bool both = (params != NULL);
  CHECK(mutex_lock(&mtx, -1) == E_OK);
  if (both) {
    CHECK(mutex_lock(&mtx2, -1) == E_OK);
    semaphore_take(&sem, SEMAPHORE_TAKE_BLOCKING);
    CHECK(mutex_unlock(&mtx2) == E_OK);
  }
  semaphore_take(&sem, SEMAPHORE_TAKE_BLOCKING);
  CHECK(mutex_unlock(&mtx) == E_OK);
  semaphore_take(&sem, SEMAPHORE_TAKE_BLOCKING);
}

static void test_boost_drop(void)
{
  semaphore_init(&sem, 1U, 0U, "test");
  init_boosting(&mtx);
  TaskControlBlock *owner = start(hold_task, TASK_PRIORITY_1, NULL);
  task_delay_ms(5U);

  TimedLock high = { .mutex = &mtx, .timeout_ms = 20 };
  TimedLock middle = { .mutex = &mtx, .timeout_ms = 40 };
  TaskControlBlock *middle_task = start(timed_lock_task, TASK_PRIORITY_2, &middle);
  task_delay_ms(3U);
  CHECK(owner->priority == TASK_PRIORITY_2);
  TaskControlBlock *high_task = start(timed_lock_task, TASK_PRIORITY_4, &high);
  task_delay_ms(3U);
  CHECK(owner->priority == TASK_PRIORITY_4);

  join(high_task);
  CHECK(high.result == E_TIMED_OUT);
  CHECK(owner->priority == TASK_PRIORITY_2);   // the other one still waits
  join(middle_task);
  CHECK(middle.result == E_TIMED_OUT);
  CHECK(owner->priority == TASK_PRIORITY_1);

  semaphore_give(&sem);
  task_delay_ms(5U);
  CHECK(mtx.state == MUTEX_STATE_UNLOCKED);
  CHECK((owner->priority == TASK_PRIORITY_1) && (owner->mutexes_held == 0U));
  semaphore_give(&sem);
  join(owner);
}

// Holding two, the boost stays until both are released: see mutex/docs.md.
static void test_boost_two(void)
{
  semaphore_init(&sem, 1U, 0U, "test");
  init_boosting(&mtx);
  init_boosting(&mtx2);
  TaskControlBlock *owner = start(hold_task, TASK_PRIORITY_1, &mtx2);
  task_delay_ms(5U);

  TimedLock high = { .mutex = &mtx, .timeout_ms = 10 };
  join(start(timed_lock_task, TASK_PRIORITY_4, &high));
  CHECK(high.result == E_TIMED_OUT);
  CHECK(owner->priority == TASK_PRIORITY_4);

  semaphore_give(&sem);
  task_delay_ms(5U);
  CHECK((owner->mutexes_held == 1U) && (owner->priority == TASK_PRIORITY_4));
  semaphore_give(&sem);
  task_delay_ms(5U);
  CHECK((owner->mutexes_held == 0U) && (owner->priority == TASK_PRIORITY_1));
  semaphore_give(&sem);
  join(owner);
}

static void busy_hold_task(void *params)
{
  (void)params;
  CHECK(mutex_lock(&mtx, -1) == E_OK);
  uint64_t begin = scheduler_get_tick_count();
  while ((scheduler_get_tick_count() - begin) < 100U) {
  }
  CHECK(mutex_unlock(&mtx) == E_OK);
}

// A busy owner boosted above this task must let it run again after the timeout.
static void test_boost_busy(void)
{
  init_boosting(&mtx);
  TaskControlBlock *owner = start(busy_hold_task, TASK_PRIORITY_1, NULL);
  task_delay_ms(5U);

  uint64_t begin = scheduler_get_tick_count();
  TimedLock high = { .mutex = &mtx, .timeout_ms = 20 };
  TaskControlBlock *high_task = start(timed_lock_task, TASK_PRIORITY_4, &high);
  task_delay_ms(1U);   // the boosted owner now runs instead of this task
  uint32_t resumed_after = (uint32_t)(scheduler_get_tick_count() - begin);
  CHECK((resumed_after >= 19U) && (resumed_after <= 24U));
  CHECK(owner->priority == TASK_PRIORITY_1);
  join(high_task);
  CHECK(high.result == E_TIMED_OUT);
  join(owner);
}

// ── Mutex timeouts racing an unlock from core 1 ───────────────────────────────

static Semaphore race_start;
static TaskControlBlock *race_unlocker;
static volatile uint32_t race_inside;      // tasks that think they own the mutex
static volatile uint32_t race_overlaps;
static volatile bool race_unlocker_done;
static volatile bool race_stop;
static volatile uint32_t race_locked[RACE_WAITERS];
static volatile uint32_t race_timeouts[RACE_WAITERS];

static void race_enter(void)
{
  if (race_inside != 0U) {
    race_overlaps++;
  }
  race_inside++;
}

static void race_leave(void)
{
  if (race_inside != 1U) {
    race_overlaps++;
  }
  race_inside--;
}

// Core 1. Unlocks from 30 us before a core 0 tick to 10 us after it.
static void race_unlock_task(void *params)
{
  (void)params;
  uint32_t us = arch_counter_freq() / 1000000U;
  semaphore_take(&race_start, SEMAPHORE_TAKE_BLOCKING);

  for (uint32_t i = 0; i < RACE_UNLOCKS; i++) {
    mutex_lock(&mtx, -1);
    race_enter();
    uint64_t tick = tick_count;
    while (tick_count == tick) {
    }
    uint64_t unlock_at = arch_counter_read() + ((970U + (i % 40U)) * us);
    while (arch_counter_read() < unlock_at) {
    }
    race_leave();
    mutex_unlock(&mtx);
  }
  race_unlocker_done = true;

  while (1) {
    task_delay_ms(1000U);
  }
}

static void race_lock_task(void *params)
{
  uint32_t index = (uint32_t)(uintptr_t)params;
  while (!race_stop) {
    if (mutex_lock(&mtx, 1) == E_OK) {
      race_enter();
      race_locked[index]++;
      race_leave();
      mutex_unlock(&mtx);
      task_delay_ms(1U);   // or core 1 would never get its turn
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
  task_create(race_unlock_task, 1024, TASK_PRIORITY_1, NULL, "unlocker", &race_unlocker);
  arch_irq_enable();
  scheduler_start();
}

static void test_mutex_race(void)
{
  TaskControlBlock *waiters[RACE_WAITERS];
  init_boosting(&mtx);
  for (uint32_t i = 0; i < RACE_WAITERS; i++) {
    waiters[i] = start(race_lock_task, TASK_PRIORITY_4, (void *)(uintptr_t)i);
  }
  semaphore_give(&race_start);

  for (uint32_t ms = 0; !race_unlocker_done && (ms < RACE_LIMIT_MS); ms += 10U) {
    task_delay_ms(10U);
  }
  CHECK(race_unlocker_done);
  race_stop = true;

  uint32_t locked = 0U, timeouts = 0U;
  for (uint32_t i = 0; i < RACE_WAITERS; i++) {
    join(waiters[i]);
    locked += race_locked[i];
    timeouts += race_timeouts[i];
  }
  uart_printf("race: locked %u, timeouts %u, overlaps %u\r\n", locked, timeouts, race_overlaps);
  CHECK((race_overlaps == 0U) && (race_inside == 0U));
  CHECK((mtx.state == MUTEX_STATE_UNLOCKED) && (mtx.mutex_blocked_list.num_items == 0U));
  CHECK((race_unlocker->mutexes_owned == 0U) && (race_unlocker->mutexes_held == 0U));
  CHECK(race_unlocker->priority == TASK_PRIORITY_1);
}

// ── Setup ─────────────────────────────────────────────────────────────────────

static void runner_task(void *params)
{
  (void)params;
  task_delay_ms(1500U);   // after the watchdog has confirmed the slot
  uart_print("locks: start\r\n");

  run_case("sem_order", test_sem_order);
  run_case("mutex_order", test_mutex_order);
  run_case("mutex_timeout", test_mutex_timeout);
  run_case("mutex_errors", test_mutex_errors);
  run_case("boost_drop", test_boost_drop);
  run_case("boost_two", test_boost_two);
  run_case("boost_busy", test_boost_busy);
  run_case("mutex_race", test_mutex_race);

  uart_printf("locks: done, %u failed\r\n", failed_cases);
}

void kmain(void)
{
  jtag_gpio_init();

  uart_init(&uart_config);
  uart_print("\r\n=== test/locks ===\r\n");

  scheduler_init(0, &clk_freq, hz, &tick_count);
  uart_task_start();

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
