#include "mmu.h"

#include <stdbool.h>
#include <stdint.h>

#include "arch.h"
#include "companion_core.h"
#include "memory_map.h"
#include "uart.h"

// From app.ld
extern uint8_t _start[], _rodata_start[], _data_start[], _bss_end[];
extern uint8_t _boot_stack_top[], _irq_stack_top[];

static uint64_t s_level1[4] __attribute__((aligned(64)));                 // 1 GB per entry
static uint64_t s_level2_ram[TABLE_ENTRIES] __attribute__((aligned(4096)));
static uint64_t s_level2_devices[TABLE_ENTRIES] __attribute__((aligned(4096)));
static uint64_t s_level3_kernel[TABLE_ENTRIES] __attribute__((aligned(4096)));   // first 2 MB

static uint64_t table_entry(const uint64_t *table)
{
  return arch_virt_to_phys(table) | ENTRY_TABLE;
}

static void map_pages(uintptr_t start, uintptr_t end, uint64_t attributes)
{
  for (uintptr_t addr = start; addr < end; addr += PAGE_SIZE) {
    s_level3_kernel[L3_INDEX(addr)] = addr | attributes | ENTRY_PAGE;
  }
}

static void map_devices(uintptr_t start, uintptr_t end)
{
  for (uintptr_t addr = start; addr < end; addr += BLOCK_SIZE) {
    s_level2_devices[L2_INDEX(addr)] = addr | MEM_DEVICE | ENTRY_BLOCK;
  }
}

// Maps each core's stack, but not the guard page below it.
static void map_stacks(uintptr_t top, uintptr_t slot_size)
{
  for (uint32_t core = 0; core < COMPANION_CORE_MAX_CORES; core++) {
    uintptr_t slot = top - ((core + 1U) * slot_size);
    map_pages(slot + STACK_GUARD_SIZE, slot + slot_size, MEM_DATA);
  }
}

void mmu_init(void)
{
  // .bss is zeroed, so everything not mapped here is invalid.
  s_level1[L1_INDEX(0UL)] = table_entry(s_level2_ram);
  s_level2_ram[L2_INDEX(0UL)] = table_entry(s_level3_kernel);
  s_level1[L1_INDEX(PERIPHERALS_START)] = table_entry(s_level2_devices);

  map_pages(BOOT_FLAGS_START_ADDR, BOOT_FLAGS_START_ADDR + PAGE_SIZE, MEM_UNCACHED);   // and core mailbox
  map_pages((uintptr_t)_start, (uintptr_t)_rodata_start, MEM_CODE);
  map_pages((uintptr_t)_rodata_start, (uintptr_t)_data_start, MEM_CONST);
  map_pages((uintptr_t)_data_start, (uintptr_t)_bss_end, MEM_DATA);
  map_pages((uintptr_t)_uncached_start, (uintptr_t)_uncached_end, MEM_UNCACHED);   // inside .bss
  map_stacks((uintptr_t)_boot_stack_top, BOOT_STACK_SLOT_SIZE);
  map_stacks((uintptr_t)_irq_stack_top, IRQ_STACK_SLOT_SIZE);

  map_devices(PERIPHERALS_START, PERIPHERALS_END);
  map_devices(ARM_LOCAL_START, ARM_LOCAL_END);

  // Code was loaded with the caches off. Drop anything older they may hold for it.
  arch_cache_invalidate(_start, (uint32_t)(_rodata_start - _start));

  arch_dsb();   // the tables must be in RAM before any core uses them
}

void mmu_enable(void)
{
  uint64_t sctlr;

  __asm__ volatile ("msr mair_el1, %0" :: "r" (MAIR_VALUE));
  __asm__ volatile ("msr tcr_el1, %0" :: "r" (TCR_VALUE));
  __asm__ volatile ("msr ttbr0_el1, %0" :: "r" (arch_virt_to_phys(s_level1)));
  __asm__ volatile ("isb; tlbi vmalle1; ic iallu; dsb nsh; isb" ::: "memory");   // nothing old

  __asm__ volatile ("mrs %0, sctlr_el1" : "=r" (sctlr));
  __asm__ volatile ("msr sctlr_el1, %0; isb" :: "r" (sctlr | SCTLR_MMU_ON | SCTLR_ICACHE_ON) : "memory");
}

// ── Fault report ──────────────────────────────────────────────────────────────

static void print_raw(const char *str)
{
  while (*str) {
    uart_tx_raw((uint8_t)*str++);
  }
}

static bool report_if_guard(const char *name, uintptr_t addr, uintptr_t top, uintptr_t slot_size)
{
  for (uint32_t core = 0; core < COMPANION_CORE_MAX_CORES; core++) {
    uintptr_t guard = top - ((core + 1U) * slot_size);
    if ((addr >= guard) && (addr < (guard + STACK_GUARD_SIZE))) {
      print_raw(name);
      print_raw(" stack overflow, core ");
      uart_tx_raw((uint8_t)('0' + core));
      return true;
    }
  }
  return false;
}

void mmu_fault_report(void)
{
  uint64_t esr, addr;
  __asm__ volatile ("mrs %0, esr_el1" : "=r" (esr));
  __asm__ volatile ("mrs %0, far_el1" : "=r" (addr));

  bool running_code = ESR_CLASS(esr) == CLASS_INSTRUCTION;
  if (!running_code && (ESR_CLASS(esr) != CLASS_DATA)) {
    return;
  }

  print_raw("FAULT: ");
  if (ESR_STATUS(esr) == STATUS_NOT_ALLOWED) {
    print_raw(running_code ? "tried to run data as code" : "write to read-only memory");
  }
  else if (ESR_STATUS(esr) != STATUS_NOT_MAPPED) {
    print_raw("not caused by the memory map");
  }
  else if (addr < PAGE_SIZE) {
    print_raw(running_code ? "jump to a null pointer" : "null pointer");
  }
  else if (!report_if_guard("interrupt", addr, (uintptr_t)_irq_stack_top, IRQ_STACK_SLOT_SIZE)
           && !report_if_guard("boot", addr, (uintptr_t)_boot_stack_top, BOOT_STACK_SLOT_SIZE)) {
    print_raw("no memory mapped at this address (");
    print_raw(running_code ? "jump)" : ((esr & ESR_WRITE) ? "write)" : "read)"));
  }
  print_raw("\r\n");
}
