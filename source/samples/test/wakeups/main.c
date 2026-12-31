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

#define LOW              TASK_PRIORITY_1
#define MIDDLE           TASK_PRIORITY_2
#define RUNNER_PRIORITY  TASK_PRIORITY_3
#define HIGH             TASK_PRIORITY_4
#define STACK_WORDS      512
#define CORES            COMPANION_CORE_MAX_CORES
#define WAKES            200U
#define WAIT_LIMIT_MS    1000
#define DRAIN_MS         50U      // lets the UART task finish before measuring
#define MASKED_US        300U
#define STORM_MS         2000U
#define STORM_PAIRS      2U

static const uint32_t hz = 1000;
static uint32_t clk_freq[CORES];
static volatile uint64_t tick_count[CORES];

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
static volatile uint32_t case_failures;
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

static void spin_us(uint32_t us)
{
  uint64_t counts = ((uint64_t)us * arch_counter_freq()) / 1000000U;
  uint64_t begin = arch_counter_read();
  while ((arch_counter_read() - begin) < counts) {
  }
}

static uint32_t counts_to_ns(uint64_t counts)
{
  return (uint32_t)((counts * 1000000000U) / arch_counter_freq());
}

// ── Starting tasks on any core ────────────────────────────────────────────────
// task_create() only works for the calling core, so cores 1-3 have a task that does it.

typedef struct {
  TaskFunction function;
  TaskPriorityLevel priority;
  void *params;
} Job;

static Job job;
static Semaphore job_ready[CORES];
static Semaphore job_created;
static Semaphore finished;       // every test task gives this just before it ends

static void create_job(void)
{
  TaskControlBlock *tcb;
  CHECK(task_create(job.function, STACK_WORDS, job.priority, job.params, "test", &tcb) == E_OK);
}

static void creator_task(void *params)
{
  (void)params;
  while (1) {
    semaphore_take(&job_ready[companion_core_id()], SEMAPHORE_TAKE_BLOCKING);
    create_job();
    semaphore_give(&job_created);
  }
}

static void start_on(uint32_t core_id, TaskFunction function, TaskPriorityLevel priority, void *params)
{
  job = (Job) { function, priority, params };
  if (core_id == 0U) {
    create_job();
    return;
  }
  semaphore_give(&job_ready[core_id]);
  CHECK(semaphore_take(&job_created, WAIT_LIMIT_MS) == E_OK);
}

static void wait_for_tasks(uint32_t count)
{
  for (uint32_t i = 0; i < count; i++) {
    CHECK(semaphore_take(&finished, 10 * WAIT_LIMIT_MS) == E_OK);
  }
}

// ── Measuring ─────────────────────────────────────────────────────────────────
// All cores read the same hardware counter, so their times can be compared.

static volatile uint64_t sent_at;
static uint64_t delay_total;
static uint64_t delay_min;
static uint64_t delay_max;
static uint32_t delay_count;

static void begin_measuring(void)
{
  delay_total = 0U;
  delay_min = UINT64_MAX;
  delay_max = 0U;
  delay_count = 0U;
  task_delay_ms(DRAIN_MS);
}

static void record(uint64_t delay)
{
  delay_total += delay;
  delay_min = (delay < delay_min) ? delay : delay_min;
  delay_max = (delay > delay_max) ? delay : delay_max;
  delay_count++;
}

// hil/checks.py turns these lines into a table and applies the limit.
static void report(const char *name)
{
  CHECK(delay_count == WAKES);
  uart_printf("wake %s %u %u %u\r\n", name, counts_to_ns(delay_min),
              counts_to_ns(delay_total / WAKES), counts_to_ns(delay_max));
}

// Spread the wake-ups evenly over the other core's tick period.
static void pause_before_wake(uint32_t i)
{
  task_delay_ms(1U);
  spin_us((i * 1000U) / WAKES);
}

// ── Semaphore and mutex wake-ups ──────────────────────────────────────────────

static Semaphore ready;
static Semaphore wake;
static Semaphore ack;
static Mutex mtx;
static volatile bool stop_busy;

static void busy_task(void *params)
{
  (void)params;
  while (!stop_busy) {
  }
  semaphore_give(&finished);
}

static void sem_waiter_task(void *params)
{
  (void)params;
  for (uint32_t i = 0; i < WAKES; i++) {
    semaphore_take(&wake, WAIT_LIMIT_MS);
    record(arch_counter_read() - sent_at);
    semaphore_give(&ack);
  }
  semaphore_give(&finished);
}

static void sem_giver_task(void *params)
{
  (void)params;
  for (uint32_t i = 0; i < WAKES; i++) {
    pause_before_wake(i);
    sent_at = arch_counter_read();
    semaphore_give(&wake);
    CHECK(semaphore_take(&ack, WAIT_LIMIT_MS) == E_OK);
  }
  semaphore_give(&finished);
}

static void mutex_waiter_task(void *params)
{
  (void)params;
  for (uint32_t i = 0; i < WAKES; i++) {
    semaphore_take(&ready, WAIT_LIMIT_MS);
    CHECK(mutex_lock(&mtx, WAIT_LIMIT_MS) == E_OK);
    record(arch_counter_read() - sent_at);
    mutex_unlock(&mtx);
    semaphore_give(&ack);
  }
  semaphore_give(&finished);
}

static void mutex_giver_task(void *params)
{
  (void)params;
  for (uint32_t i = 0; i < WAKES; i++) {
    mutex_lock(&mtx, WAIT_LIMIT_MS);
    semaphore_give(&ready);
    pause_before_wake(i);
    sent_at = arch_counter_read();
    mutex_unlock(&mtx);
    CHECK(semaphore_take(&ack, WAIT_LIMIT_MS) == E_OK);
  }
  semaphore_give(&finished);
}

static void measure(const char *name, uint32_t from_core, uint32_t to_core, bool busy, bool use_mutex)
{
  stop_busy = false;
  if (busy) {
    start_on(to_core, busy_task, LOW, NULL);
  }
  begin_measuring();
  start_on(to_core, use_mutex ? mutex_waiter_task : sem_waiter_task, HIGH, NULL);
  start_on(from_core, use_mutex ? mutex_giver_task : sem_giver_task, HIGH, NULL);
  wait_for_tasks(2U);
  if (busy) {
    stop_busy = true;
    wait_for_tasks(1U);
  }
  report(name);
}

static void test_semaphore(void)
{
  measure("idle_0to1", 0U, 1U, false, false);
  measure("idle_1to0", 1U, 0U, false, false);
  measure("busy_0to1", 0U, 1U, true, false);
  measure("busy_1to0", 1U, 0U, true, false);
}

// The other cases use cores 0 and 1. This checks that signals reach the rest too.
static void test_other_cores(void)
{
  measure("idle_0to2", 0U, 2U, false, false);
  measure("idle_2to0", 2U, 0U, false, false);
  measure("idle_0to3", 0U, 3U, false, false);
  measure("idle_3to0", 3U, 0U, false, false);
  measure("busy_2to3", 2U, 3U, true, false);
  measure("busy_3to2", 3U, 2U, true, false);
}

static void test_mutex(void)
{
  measure("mutex_0to1", 0U, 1U, true, true);
  measure("mutex_1to0", 1U, 0U, true, true);
}

// ── Priority changes from the other core ──────────────────────────────────────

static Semaphore middle_go;
static volatile bool middle_running;
static volatile bool middle_stop;
static volatile uint64_t middle_ran_at;

// Core 1. Owns the mutex, but can't run while middle does, until core 0 boosts it.
static void boost_low_task(void *params)
{
  (void)params;
  for (uint32_t i = 0; i < WAKES; i++) {
    mutex_lock(&mtx, WAIT_LIMIT_MS);
    sent_at = 0U;
    semaphore_give(&ready);
    while (sent_at == 0U) {
    }
    record(arch_counter_read() - sent_at);
    middle_stop = true;
    mutex_unlock(&mtx);
  }
  semaphore_give(&finished);
}

static void boost_middle_task(void *params)
{
  (void)params;
  for (uint32_t i = 0; i < WAKES; i++) {
    semaphore_take(&middle_go, WAIT_LIMIT_MS);
    middle_running = true;
    while (!middle_stop) {
    }
  }
  semaphore_give(&finished);
}

static void boost_high_task(void *params)
{
  (void)params;
  for (uint32_t i = 0; i < WAKES; i++) {
    CHECK(semaphore_take(&ready, WAIT_LIMIT_MS) == E_OK);
    middle_running = false;
    middle_stop = false;
    semaphore_give(&middle_go);
    while (!middle_running) {
    }
    pause_before_wake(i);
    sent_at = arch_counter_read();
    CHECK(mutex_lock(&mtx, WAIT_LIMIT_MS) == E_OK);
    mutex_unlock(&mtx);
  }
  semaphore_give(&finished);
}

static void test_boost(void)
{
  begin_measuring();
  start_on(1U, boost_middle_task, MIDDLE, NULL);
  start_on(1U, boost_low_task, LOW, NULL);
  start_on(0U, boost_high_task, HIGH, NULL);
  wait_for_tasks(3U);
  report("boost_0to1");
}

// Core 1. Keeps middle waiting while boosted, until core 0 gives up on the mutex.
static void drop_low_task(void *params)
{
  (void)params;
  const TaskControlBlock *self = scheduler_get_current_task();
  for (uint32_t i = 0; i < WAKES; i++) {
    mutex_lock(&mtx, WAIT_LIMIT_MS);
    semaphore_give(&ready);
    while (*(const volatile TaskPriorityLevel *)&self->priority != HIGH) {
    }
    semaphore_give(&middle_go);
    while (middle_ran_at == 0U) {
    }
    mutex_unlock(&mtx);
    semaphore_give(&ack);
  }
  semaphore_give(&finished);
}

static void drop_middle_task(void *params)
{
  (void)params;
  for (uint32_t i = 0; i < WAKES; i++) {
    semaphore_take(&middle_go, WAIT_LIMIT_MS);
    middle_ran_at = arch_counter_read();
  }
  semaphore_give(&finished);
}

static void drop_high_task(void *params)
{
  (void)params;
  for (uint32_t i = 0; i < WAKES; i++) {
    CHECK(semaphore_take(&ready, WAIT_LIMIT_MS) == E_OK);
    middle_ran_at = 0U;
    CHECK(mutex_lock(&mtx, 2) == E_TIMED_OUT);
    uint64_t dropped_at = arch_counter_read();
    CHECK(semaphore_take(&ack, WAIT_LIMIT_MS) == E_OK);
    record((middle_ran_at > dropped_at) ? (middle_ran_at - dropped_at) : 0U);
  }
  semaphore_give(&finished);
}

static void test_drop(void)
{
  begin_measuring();
  start_on(1U, drop_middle_task, MIDDLE, NULL);
  start_on(1U, drop_low_task, LOW, NULL);
  start_on(0U, drop_high_task, HIGH, NULL);
  wait_for_tasks(3U);
  report("drop_0to1");
}

// ── A wake that arrives while interrupts are off ──────────────────────────────

static volatile bool woken;
static volatile bool masked;
static volatile uint32_t ran_while_masked;

static void masked_waiter_task(void *params)
{
  (void)params;
  for (uint32_t i = 0; i < WAKES; i++) {
    semaphore_take(&wake, WAIT_LIMIT_MS);
    record(arch_counter_read() - sent_at);
    woken = true;
  }
  semaphore_give(&finished);
}

static void masked_task(void *params)
{
  (void)params;
  semaphore_take(&ready, WAIT_LIMIT_MS);   // the giver is watching
  for (uint32_t i = 0; i < WAKES; i++) {
    pause_before_wake(i);
    woken = false;
    uint32_t cpsr = arch_irq_save();
    masked = true;
    spin_us(MASKED_US);
    if (woken) {
      ran_while_masked++;
    }
    sent_at = arch_counter_read();
    arch_irq_restore(cpsr);
    while (!woken) {
    }
  }
  semaphore_give(&finished);
}

static void masked_giver_task(void *params)
{
  (void)params;
  semaphore_give(&ready);
  for (uint32_t i = 0; i < WAKES; i++) {
    while (!masked) {   // a semaphore would add a second wake-up to the delay
    }
    masked = false;
    semaphore_give(&wake);
  }
  semaphore_give(&finished);
}

static void test_masked(void)
{
  ran_while_masked = 0U;
  begin_measuring();
  start_on(1U, masked_waiter_task, HIGH, NULL);
  start_on(1U, masked_task, LOW, NULL);
  start_on(0U, masked_giver_task, HIGH, NULL);   // last, as it never lets the runner in
  wait_for_tasks(3U);
  CHECK(ran_while_masked == 0U);
  report("masked_0to1");
}

// ── Less important tasks must not interrupt ───────────────────────────────────

static void lower_waiter_task(void *params)
{
  (void)params;
  semaphore_take(&wake, WAIT_LIMIT_MS);
  woken = true;
  semaphore_give(&finished);
}

static void test_lower(void)
{
  woken = false;
  stop_busy = false;
  start_on(1U, lower_waiter_task, LOW, NULL);
  start_on(1U, busy_task, MIDDLE, NULL);
  semaphore_give(&wake);
  task_delay_ms(5U);
  CHECK(!woken);
  stop_busy = true;
  wait_for_tasks(2U);
  CHECK(woken);
}

// ── Both cores waking each other as fast as they can ──────────────────────────

typedef struct {
  Semaphore ping;
  Semaphore pong;
  uint32_t rounds;
  uint32_t answers;
  uint64_t worst;
} StormPair;

static StormPair storm[STORM_PAIRS];
static volatile bool stop_storm;

static void storm_ping_task(void *params)
{
  StormPair *pair = params;
  while (!stop_storm) {
    uint64_t begin = arch_counter_read();
    semaphore_give(&pair->ping);
    StatusCode answered = semaphore_take(&pair->pong, WAIT_LIMIT_MS);
    CHECK(answered == E_OK);
    if (answered != E_OK) {
      break;
    }
    uint64_t took = arch_counter_read() - begin;
    pair->worst = (took > pair->worst) ? took : pair->worst;
    pair->rounds++;
  }
  semaphore_give(&pair->ping);
  semaphore_give(&finished);
}

static void storm_pong_task(void *params)
{
  StormPair *pair = params;
  while (1) {
    CHECK(semaphore_take(&pair->ping, WAIT_LIMIT_MS) == E_OK);
    if (stop_storm) {
      break;
    }
    pair->answers++;
    semaphore_give(&pair->pong);
  }
  semaphore_give(&pair->pong);
  semaphore_give(&finished);
}

static void test_storm(void)
{
  stop_storm = false;
  task_delay_ms(DRAIN_MS);
  for (uint32_t i = 0; i < STORM_PAIRS; i++) {
    semaphore_init(&storm[i].ping, 2U, 0U, "ping");
    semaphore_init(&storm[i].pong, 2U, 0U, "pong");
    start_on(1U - i, storm_pong_task, MIDDLE, &storm[i]);
    start_on(i, storm_ping_task, MIDDLE, &storm[i]);
  }
  uint64_t core1_begin = tick_count[1];
  uint64_t begin = scheduler_get_tick_count();
  task_delay_ms(STORM_MS);
  uint32_t ticks = (uint32_t)(scheduler_get_tick_count() - begin);
  uint32_t core1_ticks = (uint32_t)(tick_count[1] - core1_begin);
  stop_storm = true;
  wait_for_tasks(2U * STORM_PAIRS);

  for (uint32_t i = 0; i < STORM_PAIRS; i++) {
    uart_printf("storm %u: rounds %u in %u ms, worst %u\r\n", i, storm[i].rounds, STORM_MS,
                counts_to_ns(storm[i].worst));
    CHECK((storm[i].rounds - storm[i].answers) <= 1U);
  }
  CHECK((core1_ticks + 1U >= ticks) && (core1_ticks <= ticks + 1U));   // both ticks kept going
}

// ── Setup ─────────────────────────────────────────────────────────────────────

static void other_core_main(void)
{
  uint32_t core_id = companion_core_id();

  // Tick half a period after core 0, or the drop case could always hit a tick.
  uint64_t tick = tick_count[0];
  while (tick_count[0] == tick) {
  }
  spin_us(500U);

  gic_percore_init();
  gentimer_init(&clk_freq[core_id], hz);
  scheduler_init(core_id, &clk_freq[core_id], hz, &tick_count[core_id]);
  TaskControlBlock *tcb;
  task_create(creator_task, 1024, TASK_PRIORITY_5, NULL, "creator", &tcb);
  arch_irq_enable();
  scheduler_start();
}

static void runner_task(void *params)
{
  (void)params;
  task_delay_ms(1500U);   // after the watchdog has confirmed the slot
  uart_print("wakeups: start\r\n");

  run_case("semaphore", test_semaphore);
  run_case("other_cores", test_other_cores);
  run_case("mutex", test_mutex);
  run_case("boost", test_boost);
  run_case("drop", test_drop);
  run_case("masked", test_masked);
  run_case("lower", test_lower);
  run_case("storm", test_storm);

  uart_printf("wakeups: done, %u failed\r\n", failed_cases);
}

void kmain(void)
{
  jtag_gpio_init();

  uart_init(&uart_config);
  uart_print("\r\n=== test/wakeups ===\r\n");

  scheduler_init(0, &clk_freq[0], hz, &tick_count[0]);
  uart_task_start();

  for (uint32_t i = 1; i < CORES; i++) {
    semaphore_init(&job_ready[i], 1U, 0U, "job");
  }
  semaphore_init(&job_created, 1U, 0U, "created");
  semaphore_init(&finished, 8U, 0U, "finished");
  semaphore_init(&ready, 1U, 0U, "ready");
  semaphore_init(&wake, 1U, 0U, "wake");
  semaphore_init(&ack, 1U, 0U, "ack");
  semaphore_init(&middle_go, 1U, 0U, "middle");
  mutex_init(&mtx, "test");
  mutex_set_inheritance(&mtx, 1U);

  TaskControlBlock *tcb;
  task_create(runner_task, 2048, RUNNER_PRIORITY, NULL, "runner", &tcb);

  software_timer_init();
  software_timer_start();

  watchdog_init(&watchdog_config);
  watchdog_task_start();

  gic_distributor_init();
  gic_percore_init();
  gentimer_init(&clk_freq[0], hz);

  for (uint32_t i = 1; i < CORES; i++) {
    companion_core_start(i, other_core_main);
  }

  // A/B trial boot: confirm this app slot now that init succeeded.
  wdt_meta_confirm_slot();

  arch_irq_enable();
  scheduler_start();
}
