#include "arch.h"
#include "companion_core.h"
#include "dma.h"
#include "emmc.h"
#include "gentimer.h"
#include "gic.h"
#include "gpio.h"
#include "interrupts.h"
#include "jtag.h"
#include "mailbox.h"
#include "memory_map.h"
#include "mmu.h"
#include "scheduler.h"
#include "semaphore.h"
#include "software_timer.h"
#include "spinlock.h"
#include "task.h"
#include "uart.h"
#include "watchdog.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CORES            COMPANION_CORE_MAX_CORES
#define PAGE             0x1000UL
#define KERNEL_LIMIT     0x200000UL
#define LOCK_ROUNDS      50000U
#define RING_LAPS        2000U
#define CORE_LIMIT_MS    10000
#define EMMC_BLOCKS      8U
#define TIMER_MS         500U
#define GICD_ISPENDR     0xFF841200UL
#define SPARE_INTID      200U       // no device uses it; raised by software
#define OVERFLOW_DEPTH   1000U
#define SYNC_DMA_CHANNEL 5U         // not used by the firmware or any driver
#define SYNC_ROUNDS      200U
#define SYNC_BYTES       4096U
#define DCACHE_ROUNDS    100U
#define DCACHE_LIMIT_US  1500U      // measured on a CM4: 345 with the cache, 4031 without
#define CPUECTLR_SMPEN   (1UL << 6)
#define ICACHE_ROUNDS    100000U
#define ICACHE_LIMIT_US  10000U     // measured on a CM4: 1000 with the cache, 42000 without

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

static CompanionCoreContext cc_ctx;

// Multicore: a fault on any core stops the kicks, not only one on core 0.
static WatchdogConfig watchdog_config = {
  .timeout_s = 5,
  .policy = WATCHDOG_RESET_POLICY_FORCE_UPDATE,
  .tolerance = 2,
  .confirm_delay_ms = 1000,
  .max_uptime_s = 60,
  .multicore_mode = true,
  .companion_core_ctx = &cc_ctx,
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

// ── Memory map ────────────────────────────────────────────────────────────────

extern uint8_t _start[], _rodata_start[], _data_start[], _bss_end[];
extern uint8_t _boot_stack_top[], _irq_stack_top[];

static bool can_read(uintptr_t addr)
{
  uint64_t result;
  uint32_t saved = enter_critical();
  __asm__ volatile ("at s1e1r, %1; isb; mrs %0, par_el1" : "=r" (result) : "r" (addr));
  exit_critical(saved);
  return (result & 1U) == 0U;
}

static bool can_write(uintptr_t addr)
{
  uint64_t result;
  uint32_t saved = enter_critical();
  __asm__ volatile ("at s1e1w, %1; isb; mrs %0, par_el1" : "=r" (result) : "r" (addr));
  exit_critical(saved);
  return (result & 1U) == 0U;
}

// Walks the tables as the CPU does. Returns the final entry, 0 if not mapped.
static uint64_t find_entry(uintptr_t addr)
{
  const volatile uint64_t *table;
  __asm__ volatile ("mrs %0, ttbr0_el1" : "=r" (table));

  for (uint32_t shift = 30U; shift >= 12U; shift -= 9U) {
    uint64_t entry = table[(addr >> shift) & ((shift == 30U) ? 0x3U : 0x1FFU)];
    if ((entry & 1U) == 0U) {
      return 0U;
    }
    if ((shift == 12U) || ((entry & 2U) == 0U)) {
      return entry;
    }
    table = (const volatile uint64_t *)(uintptr_t)(entry & 0xFFFFF000UL);
  }
  return 0U;
}

static bool can_run(uintptr_t addr)
{
  uint64_t entry = find_entry(addr);
  return (entry != 0U) && ((entry & (1UL << 53)) == 0U);
}

static uint64_t memory_type(uintptr_t addr)
{
  return find_entry(addr) & (7UL << 2);
}

static void check_access(const char *name, uintptr_t addr, const char *expected)
{
  char got[4] = {
    can_read(addr) ? 'r' : '-', can_write(addr) ? 'w' : '-', can_run(addr) ? 'x' : '-', '\0',
  };
  for (uint32_t i = 0; i < 3U; i++) {
    if (got[i] != expected[i]) {
      uart_printf("%s 0x%08X: %s, expected %s\r\n", name, (uint32_t)addr, got, expected);
      CHECK(got[i] == expected[i]);
      return;
    }
  }
}

// First and last byte
static void check_region(const char *name, uintptr_t start, uintptr_t end, const char *expected)
{
  check_access(name, start, expected);
  check_access(name, end - 1U, expected);
}

static void check_stacks(const char *name, uintptr_t top, uintptr_t slot_size)
{
  for (uint32_t core = 0; core < CORES; core++) {
    uintptr_t slot = top - ((core + 1U) * slot_size);
    check_region("guard page", slot, slot + PAGE, "---");
    check_region(name, slot + PAGE, slot + slot_size, "rw-");
  }
}

static void test_map(void)
{
  check_region("page 0", 0x0UL, PAGE, "---");
  check_region("old bootloader", 0x10000UL, BOOT_FLAGS_START_ADDR, "---");
  check_region("boot flags", BOOT_FLAGS_START_ADDR, BOOT_FLAGS_START_ADDR + PAGE, "rw-");
  check_region("code", (uintptr_t)_start, (uintptr_t)_rodata_start, "r-x");
  check_region("constants", (uintptr_t)_rodata_start, (uintptr_t)_data_start, "r--");
  check_region("data", (uintptr_t)_data_start, (uintptr_t)_bss_end, "rw-");
  check_stacks("boot stack", (uintptr_t)_boot_stack_top, 0x4000UL);
  check_stacks("interrupt stack", (uintptr_t)_irq_stack_top, 0x2000UL);
  check_region("after the kernel", (uintptr_t)_irq_stack_top, KERNEL_LIMIT, "---");
  check_region("unused RAM", KERNEL_LIMIT, 0xFE000000UL, "---");
  check_region("peripherals", 0xFE000000UL, 0xFF000000UL, "rw-");
  check_region("below the local registers", 0xFF000000UL, 0xFF800000UL, "---");
  check_region("local registers and GIC", 0xFF800000UL, 0xFFA00000UL, "rw-");
  check_region("top of the address space", 0xFFA00000UL, 0x100000000UL, "---");
  check_access("above 4 GB", 0x100000000UL, "---");

  check_region("uncached", (uintptr_t)_uncached_start, (uintptr_t)_uncached_end, "rw-");
  CHECK((uintptr_t)_uncached_end > (uintptr_t)_uncached_start);

  CHECK(memory_type(0xFE201000UL) == ATTR_DEVICE);
  CHECK(memory_type(BOOT_FLAGS_START_ADDR) == ATTR_UNCACHED);
  CHECK(memory_type((uintptr_t)_uncached_start) == ATTR_UNCACHED);
  CHECK(memory_type((uintptr_t)_uncached_end - 1U) == ATTR_UNCACHED);
  CHECK(memory_type((uintptr_t)_data_start) == ATTR_CACHED);
  CHECK(memory_type((uintptr_t)_rodata_start) == ATTR_CACHED);
  CHECK(memory_type((uintptr_t)_irq_stack_top - 1U) == ATTR_CACHED);
  CHECK(memory_type((uintptr_t)_start) == ATTR_CACHED);
}

static void test_no_write_and_run(void)
{
  uint32_t mapped = 0U;
  for (uintptr_t addr = 0U; addr < KERNEL_LIMIT; addr += PAGE) {
    if (can_read(addr)) {
      mapped++;
    }
    CHECK(!(can_write(addr) && can_run(addr)));
  }
  uart_printf("kernel pages mapped: %u\r\n", mapped);
}

// ── All four cores ────────────────────────────────────────────────────────────

typedef struct {
  uint64_t sctlr;
  uint64_t tcr;
  uint64_t mair;
  uint64_t ttbr0;
  uint64_t cpuectlr;
} MmuSettings;

static MmuSettings settings[CORES];
static Semaphore core_start[CORES];
static Semaphore core_done;
static void (*volatile core_job)(uint32_t core_id);

static void read_settings(uint32_t core_id)
{
  MmuSettings *s = &settings[core_id];
  __asm__ volatile ("mrs %0, sctlr_el1" : "=r" (s->sctlr));
  __asm__ volatile ("mrs %0, tcr_el1" : "=r" (s->tcr));
  __asm__ volatile ("mrs %0, mair_el1" : "=r" (s->mair));
  __asm__ volatile ("mrs %0, ttbr0_el1" : "=r" (s->ttbr0));
  __asm__ volatile ("mrs %0, s3_1_c15_c2_1" : "=r" (s->cpuectlr));
}

static void worker_task(void *params)
{
  uint32_t core_id = (uint32_t)(uintptr_t)params;
  while (1) {
    semaphore_take(&core_start[core_id], SEMAPHORE_TAKE_BLOCKING);
    core_job(core_id);
    semaphore_give(&core_done);
  }
}

// Runs `job` on every core at the same time. False if one doesn't finish.
static bool run_on_all_cores(void (*job)(uint32_t core_id))
{
  core_job = job;
  for (uint32_t i = 1U; i < CORES; i++) {
    semaphore_give(&core_start[i]);
  }
  job(0U);
  for (uint32_t i = 1U; i < CORES; i++) {
    if (semaphore_take(&core_done, CORE_LIMIT_MS) != E_OK) {
      return false;
    }
  }
  return true;
}

static void test_cores(void)
{
  CHECK(run_on_all_cores(read_settings));
  for (uint32_t i = 0; i < CORES; i++) {
    CHECK((settings[i].sctlr & SCTLR_MMU_ON) != 0U);
    CHECK((settings[i].sctlr & SCTLR_ICACHE_ON) != 0U);
    CHECK((settings[i].sctlr & SCTLR_DCACHE_ON) != 0U);
    CHECK((settings[i].cpuectlr & CPUECTLR_SMPEN) != 0U);   // set by firmware: caches need it
    CHECK(settings[i].tcr == 0x803520U);
    CHECK(settings[i].mair == 0xFF4400U);
    CHECK((settings[i].ttbr0 != 0U) && (settings[i].ttbr0 == settings[0].ttbr0));
  }
}

static Spinlock lock;
static volatile uint32_t count_a, count_b;   // always equal outside the lock
static volatile uint32_t lock_errors;

static void lock_job(uint32_t core_id)
{
  (void)core_id;
  for (uint32_t i = 0; i < LOCK_ROUNDS; i++) {
    uint32_t saved = enter_critical();
    spinlock_acquire(&lock);
    if (count_a != count_b) {
      lock_errors++;
    }
    count_a++;
    count_b++;
    spinlock_release(&lock);
    exit_critical(saved);
  }
}

static void test_lock(void)
{
  CHECK(run_on_all_cores(lock_job));
  uart_printf("lock: counted %u, errors %u\r\n", count_a, lock_errors);
  CHECK((count_a == (CORES * LOCK_ROUNDS)) && (count_b == count_a) && (lock_errors == 0U));
}

static Semaphore ring[CORES];
static uint32_t ring_data[16];   // plain memory: only the semaphores keep it in order
static uint32_t ring_errors[CORES];

static void ring_job(uint32_t core_id)
{
  for (uint32_t lap = 0; lap < RING_LAPS; lap++) {
    if (semaphore_take(&ring[core_id], 1000) != E_OK) {
      ring_errors[core_id]++;
      return;
    }
    uint32_t expected = (lap * CORES) + core_id;
    for (uint32_t i = 0; i < 16U; i++) {
      if (ring_data[i] != expected) {
        ring_errors[core_id]++;
      }
      ring_data[i] = expected + 1U;
    }
    semaphore_give(&ring[(core_id + 1U) % CORES]);
  }
}

static void test_ring(void)
{
  semaphore_give(&ring[0]);
  CHECK(run_on_all_cores(ring_job));
  for (uint32_t i = 0; i < CORES; i++) {
    CHECK(ring_errors[i] == 0U);
  }
  CHECK(ring_data[0] == (RING_LAPS * CORES));
}

// ── Devices ───────────────────────────────────────────────────────────────────

static StatusCode dma_result;

static void test_dma(void)
{
  CHECK(dma_result == E_OK);   // run by kmain(), before the UART uses the channel
}

static uint32_t sync_src[SYNC_BYTES / 4U] __attribute__((aligned(ARCH_CACHE_LINE)));
static uint32_t sync_dst[SYNC_BYTES / 4U] __attribute__((aligned(ARCH_CACHE_LINE)));
static DmaControlBlock sync_block UNCACHED;

static void test_dma_sync(void)
{
  uint32_t stale = 0U;
  dma_channel_init(SYNC_DMA_CHANNEL);
  sync_block.ti = DMA_TI_SRC_INC | DMA_TI_DEST_INC | DMA_TI_WAIT_RESP;
  sync_block.source_ad = BUS_ADDRESS(sync_src);
  sync_block.dest_ad = BUS_ADDRESS(sync_dst);
  sync_block.txfr_len = SYNC_BYTES;

  for (uint32_t round = 1U; round <= SYNC_ROUNDS; round++) {
    for (uint32_t i = 0; i < (SYNC_BYTES / 4U); i++) {
      sync_src[i] = (round << 16) | i;
      sync_dst[i] = 0xFFFFFFFFU;
    }
    arch_cache_clean(sync_src, SYNC_BYTES);
    arch_cache_clean(sync_dst, SYNC_BYTES);
    CHECK(dma_start(SYNC_DMA_CHANNEL, &sync_block) == E_OK);
    CHECK(dma_wait(SYNC_DMA_CHANNEL, 1000000U) == E_OK);
    arch_cache_invalidate(sync_dst, SYNC_BYTES);
    for (uint32_t i = 0; i < (SYNC_BYTES / 4U); i++) {
      if (sync_dst[i] != ((round << 16) | i)) {
        stale++;
      }
    }
  }
  uart_printf("dma_sync: %u rounds, %u stale words\r\n", SYNC_ROUNDS, stale);
  CHECK(stale == 0U);
}

static void test_uncached(void)
{
  static DmaControlBlock cached_block;
  static volatile uint32_t cached_message[8] __attribute__((aligned(16))) = { 32U };
  uint32_t size = (uint32_t)(_uncached_end - _uncached_start);

  CHECK(dma_start(UART_DEFAULT_DMA_CHANNEL, &cached_block) == E_INVALID_ARGS);
  CHECK(mbox_property_call(cached_message) == E_INVALID_ARGS);

  CHECK(arch_is_uncached(_uncached_start, size));
  CHECK(!arch_is_uncached(_uncached_start, size + 1U));
  CHECK(!arch_is_uncached(_uncached_start - 1, 1U));
  CHECK(!arch_is_uncached(_uncached_end, 1U));
}

static uint32_t emmc_data[(EMMC_BLOCKS * SECTOR_SIZE) / 4U] __attribute__((aligned(ARCH_CACHE_LINE)));

static uint32_t count_different(const uint32_t *data)
{
  uint32_t different = 0U;
  const volatile uint32_t *code = (const volatile uint32_t *)(uintptr_t)APP_START_ADDR;
  for (uint32_t i = 0; i < ((EMMC_BLOCKS * SECTOR_SIZE) / 4U); i++) {
    if (data[i] != code[i]) {
      different++;
    }
  }
  return different;
}

static uint32_t app_sector(void)
{
  return APP_SLOT_TO_SECTOR(wdt_meta.active_app_slot) + 1U;
}

static void test_emmc(void)
{
  CHECK(wdt_meta_read() == E_OK);
  CHECK(wdt_meta.magic == WDT_META_MAGIC);
  for (uint32_t i = 0; i < (sizeof(emmc_data) / 4U); i++) {
    emmc_data[i] = 0xFFFFFFFFU;
  }
  CHECK(emmc_read_blocks(app_sector(), emmc_data, EMMC_BLOCKS) == E_OK);
  CHECK(count_different(emmc_data) == 0U);
}

static void test_emmc_unaligned(void)
{
  static struct {
    uint32_t neighbour;
    uint32_t data[(EMMC_BLOCKS * SECTOR_SIZE) / 4U];
  } unaligned __attribute__((aligned(ARCH_CACHE_LINE)));

  unaligned.neighbour = 0x600DF00DU;
  CHECK(!arch_is_cache_aligned(unaligned.data));
  CHECK(emmc_read_blocks(app_sector(), unaligned.data, EMMC_BLOCKS) == E_OK);
  CHECK(count_different(unaligned.data) == 0U);
  CHECK(unaligned.neighbour == 0x600DF00DU);
}

static void test_emmc_write(void)
{
  uint32_t sector = app_sector() - 1U + EMMC_SECTOR_SIZE_APP - EMMC_BLOCKS;
  uint32_t seed = (uint32_t)arch_counter_read();
  uint32_t different = 0U;

  for (uint32_t i = 0; i < (sizeof(emmc_data) / 4U); i++) {
    emmc_data[i] = seed + i;
  }
  CHECK(emmc_write_blocks(sector, emmc_data, EMMC_BLOCKS) == E_OK);
  for (uint32_t i = 0; i < (sizeof(emmc_data) / 4U); i++) {
    emmc_data[i] = 0xFFFFFFFFU;
  }
  CHECK(emmc_read_blocks(sector, emmc_data, EMMC_BLOCKS) == E_OK);
  for (uint32_t i = 0; i < (sizeof(emmc_data) / 4U); i++) {
    if (emmc_data[i] != (seed + i)) {
      different++;
    }
  }
  CHECK(different == 0U);
}

static void test_mailbox(void)
{
  uint32_t core_hz = 0U;
  CHECK(mbox_get_clock_rate(MBOX_CLOCK_ID_CORE, &core_hz) == E_OK);
  uart_printf("core clock: %u Hz\r\n", core_hz);
  CHECK((core_hz >= 100000000U) && (core_hz <= 1500000000U));
}

static __attribute__((noinline)) uint32_t mix(uint32_t value)
{
  return (value * 33U) ^ (value >> 7);
}

static void test_icache(void)
{
  uint32_t value = 1U;
  uint32_t saved = enter_critical();
  uint64_t count = arch_counter_read();
  for (uint32_t i = 0; i < ICACHE_ROUNDS; i++) {
    value = mix(value);
  }
  count = arch_counter_read() - count;
  exit_critical(saved);

  uint32_t us = (uint32_t)((count * 1000000U) / clk_freq[0]);
  uart_printf("icache: %u calls in %u us (%u)\r\n", ICACHE_ROUNDS, us, value);
  CHECK(us < ICACHE_LIMIT_US);
}

static void test_dcache(void)
{
  const volatile uint32_t *data = sync_src;
  uint32_t sum = 0U;
  uint32_t saved = enter_critical();
  uint64_t count = arch_counter_read();
  for (uint32_t round = 0; round < DCACHE_ROUNDS; round++) {
    for (uint32_t i = 0; i < (SYNC_BYTES / 4U); i++) {
      sum += data[i];
    }
  }
  count = arch_counter_read() - count;
  exit_critical(saved);

  uint32_t us = (uint32_t)((count * 1000000U) / clk_freq[0]);
  uart_printf("dcache: %u reads in %u us (%u)\r\n", DCACHE_ROUNDS * (SYNC_BYTES / 4U), us, sum);
  CHECK(us < DCACHE_LIMIT_US);
}

static void test_timer(void)
{
  uint64_t ticks = scheduler_get_tick_count();
  uint64_t count = arch_counter_read();
  task_delay_ms(TIMER_MS);
  ticks = scheduler_get_tick_count() - ticks;
  uint64_t ms = ((arch_counter_read() - count) * 1000U) / clk_freq[0];
  CHECK((ticks >= TIMER_MS) && (ticks <= (TIMER_MS + 2U)));
  CHECK((ms + 1U >= ticks) && (ms <= (ticks + 1U)));
}

// ── The last test: a real fault ───────────────────────────────────────────────

// Small steps, so that it can't jump over the guard page.
static __attribute__((noinline)) uint32_t use_stack(uint32_t depth)
{
  volatile uint32_t block[32];
  block[0] = depth;
  return (depth == 0U) ? 0U : (use_stack(depth - 1U) + block[0]);
}

static void overflow_handler(void)
{
  use_stack(OVERFLOW_DEPTH);
}

static void overflow_interrupt_stack(void)
{
  irq_register(SPARE_INTID, overflow_handler);
  gic_enable_spi(SPARE_INTID, 0x80);
  volatile uint32_t *pending = (volatile uint32_t *)GICD_ISPENDR;
  pending[SPARE_INTID / 32U] = 1U << (SPARE_INTID % 32U);
  arch_dsb();
}

// ── Setup ─────────────────────────────────────────────────────────────────────

static void runner_task(void *params)
{
  (void)params;
  task_delay_ms(1500U);   // after the watchdog has confirmed the slot
  uart_print("mmu: start\r\n");

  run_case("map", test_map);
  run_case("no_write_and_run", test_no_write_and_run);
  run_case("cores", test_cores);
  run_case("lock", test_lock);
  run_case("ring", test_ring);
  run_case("dma", test_dma);
  run_case("dma_sync", test_dma_sync);
  run_case("uncached", test_uncached);
  run_case("emmc", test_emmc);
  run_case("emmc_unaligned", test_emmc_unaligned);
  run_case("emmc_write", test_emmc_write);
  run_case("mailbox", test_mailbox);
  run_case("icache", test_icache);
  run_case("dcache", test_dcache);
  run_case("timer", test_timer);

  uart_printf("mmu: done, %u failed\r\n", failed_cases);
  uart_flush(1000U);

  overflow_interrupt_stack();
  task_delay_ms(100U);
  uart_print("FAIL overflow: the guard page did not stop it\r\n");
}

static void other_core_main(void)
{
  uint32_t core_id = companion_core_id();
  gic_percore_init();
  gentimer_init(&clk_freq[core_id], hz);
  scheduler_init(core_id, &clk_freq[core_id], hz, &tick_count[core_id]);
  watchdog_core_task_start();

  TaskControlBlock *tcb;
  task_create(worker_task, 1024, TASK_PRIORITY_3, (void *)(uintptr_t)core_id, "worker", &tcb);
  arch_irq_enable();
  scheduler_start();
}

void kmain(void)
{
  jtag_gpio_init();

  uart_init(&uart_config);
  uart_print("\r\n=== test/mmu ===\r\n");

  companion_core_init(&cc_ctx);
  watchdog_init(&watchdog_config);   // first, for its time limit

  dma_result = dma_selftest(UART_DEFAULT_DMA_CHANNEL);

  scheduler_init(0, &clk_freq[0], hz, &tick_count[0]);
  uart_task_start();

  TaskControlBlock *tcb;
  task_create(runner_task, 2048, TASK_PRIORITY_3, NULL, "runner", &tcb);

  software_timer_init();
  software_timer_start();
  watchdog_task_start();

  gic_distributor_init();
  gic_percore_init();
  gentimer_init(&clk_freq[0], hz);

  semaphore_init(&core_done, CORES, 0U, "test");
  for (uint32_t i = 0; i < CORES; i++) {
    semaphore_init(&core_start[i], 1U, 0U, "test");
    semaphore_init(&ring[i], 1U, 0U, "test");
  }
  for (uint32_t i = 1U; i < CORES; i++) {
    companion_core_start(i, other_core_main);
  }

  arch_irq_enable();
  scheduler_start();
}
