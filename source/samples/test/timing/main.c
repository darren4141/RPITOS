#include "arch.h"
#include "gentimer.h"
#include "gic.h"
#include "gpio.h"
#include "jtag.h"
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
#define STACK_WORDS      512
#define JOIN_LIMIT_MS    1000

#define EARLY_TICKS      3U
#define COUNTS_PER_US    54U    // 54 MHz
#define MASKED_US        2500U
#define CLOCK_READINGS   101U
#define READING_GAP_MS   100U

static const uint32_t hz = 1000;
static uint32_t clk_freq;
static volatile uint64_t tick_count;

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

static void spin_us(uint32_t us)
{
  uint64_t begin = arch_counter_read();
  while ((arch_counter_read() - begin) < ((uint64_t)us * COUNTS_PER_US)) {
  }
}

// ── Cases ─────────────────────────────────────────────────────────────────────

static volatile bool early_ticks_survived;
static volatile bool ran;

static void test_early_tick(void)
{
  CHECK(early_ticks_survived);
}

static void mark_ran_task(void *params)
{
  (void)params;
  ran = true;
}

static void test_create_switch(void)
{
  ran = false;
  TaskControlBlock *task = start(mark_ran_task, HIGHER, NULL);
  CHECK(ran);
  join(task);

  ran = false;
  task = start(mark_ran_task, RUNNER_PRIORITY, NULL);
  CHECK(!ran);   // an equal waits for its turn
  join(task);
  CHECK(ran);

  ran = false;
  uint32_t cpsr = arch_irq_save();
  task = start(mark_ran_task, HIGHER, NULL);
  CHECK(!ran);   // no switch while interrupts are off
  arch_irq_restore(cpsr);
  join(task);
  CHECK(ran);
}

static void masked_spin(uint32_t us)
{
  uint32_t cpsr = arch_irq_save();
  spin_us(us);
  arch_irq_restore(cpsr);
}

// Ticks that come due while interrupts are off must still be counted.
static void test_missed_ticks(void)
{
  uint64_t begin_tick = scheduler_get_tick_count();
  uint64_t begin = arch_counter_read();
  for (uint32_t i = 0; i < 20U; i++) {
    masked_spin(5000U);
    spin_us(100U);
  }
  uint32_t ms = (uint32_t)(arch_counter_read() - begin) / (COUNTS_PER_US * 1000U);
  uint32_t ticks = (uint32_t)(scheduler_get_tick_count() - begin_tick);
  uart_printf("missed: %u ticks in %u ms\r\n", ticks, ms);
  CHECK((ticks >= ms) && (ticks <= (ms + 1U)));
}

// ── Clock readings for the host ───────────────────────────────────────────────
// hil/checks.py compares these with the PC's clock, under different loads.

static Semaphore ping;
static Semaphore pong;
static volatile bool stop_load;

static void ping_task(void *params)
{
  (void)params;
  while (!stop_load) {
    semaphore_give(&ping);
    semaphore_take(&pong, SEMAPHORE_TAKE_BLOCKING);
  }
  semaphore_give(&ping);
}

static void pong_task(void *params)
{
  (void)params;
  while (!stop_load) {
    semaphore_take(&ping, SEMAPHORE_TAKE_BLOCKING);
    semaphore_give(&pong);
  }
  semaphore_give(&pong);
}

static void masked_task(void *params)
{
  (void)params;
  while (!stop_load) {
    masked_spin(MASKED_US);
    spin_us(1000U);
  }
}

static void report_clock(const char *load)
{
  uint64_t begin_tick = scheduler_get_tick_count();
  uint64_t begin = arch_counter_read();
  for (uint32_t i = 0; i < CLOCK_READINGS; i++) {
    uint32_t cpsr = arch_irq_save();
    uint32_t ticks = (uint32_t)(scheduler_get_tick_count() - begin_tick);
    uint32_t us = (uint32_t)(arch_counter_read() - begin) / COUNTS_PER_US;
    arch_irq_restore(cpsr);
    uart_printf("clock %s %u %u\r\n", load, ticks, us);
    task_delay_ms(READING_GAP_MS);
  }
}

static void report_all_clocks(void)
{
  report_clock("idle");

  semaphore_init(&ping, 1U, 0U, "ping");
  semaphore_init(&pong, 1U, 0U, "pong");
  stop_load = false;
  TaskControlBlock *task_a = start(ping_task, LOWER, NULL);
  TaskControlBlock *task_b = start(pong_task, LOWER, NULL);
  report_clock("switching");
  stop_load = true;
  join(task_a);
  join(task_b);

  stop_load = false;
  task_a = start(masked_task, LOWER, NULL);
  report_clock("masked");
  stop_load = true;
  join(task_a);
}

// ── Setup ─────────────────────────────────────────────────────────────────────

static void runner_task(void *params)
{
  (void)params;
  task_delay_ms(1500U);   // after the watchdog has confirmed the slot
  uart_print("timing: start\r\n");

  run_case("early_tick", test_early_tick);
  run_case("create_switch", test_create_switch);
  run_case("missed_ticks", test_missed_ticks);
  report_all_clocks();

  uart_printf("timing: done, %u failed\r\n", failed_cases);
}

void kmain(void)
{
  jtag_gpio_init();

  uart_init(&uart_config);
  uart_print("\r\n=== test/timing ===\r\n");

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

  // A/B trial boot: confirm this app slot now that init succeeded.
  wdt_meta_confirm_slot();

  // Ticks before the scheduler starts must be counted, and otherwise ignored.
  arch_irq_enable();
  while (tick_count < EARLY_TICKS) {
  }
  early_ticks_survived = true;

  scheduler_start();
}
