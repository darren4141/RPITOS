#include "mmu.h"

#include <stdbool.h>
#include <stdint.h>

#include "arch.h"
#include "companion_core.h"
#include "memory_map.h"
#include "uart.h"

#define PAGE_SIZE        0x1000UL
#define BLOCK_SIZE       0x200000UL     // what one entry of a level 2 table covers
#define TABLE_ENTRIES    512U

// Which entry of each level's table an address uses
#define L1_INDEX(a)      (((a) >> 30) & 0x3U)
#define L2_INDEX(a)      (((a) >> 21) & 0x1FFU)
#define L3_INDEX(a)      (((a) >> 12) & 0x1FFU)

// Entry types. An entry of 0 is invalid: any access faults.
#define ENTRY_BLOCK      0x1UL
#define ENTRY_TABLE      0x3UL
#define ENTRY_PAGE       0x3UL

// Entry attributes
#define ATTR_DEVICE      (0UL << 2)     // number of the type in MAIR_EL1
#define ATTR_NORMAL      (1UL << 2)
#define ATTR_READ_ONLY   (1UL << 7)
#define ATTR_SHARED      (3UL << 8)     // inner shareable: all cores
#define ATTR_ACCESSED    (1UL << 10)    // the first access would fault without it
#define ATTR_NO_EXEC_EL1 (1UL << 53)
#define ATTR_NO_EXEC_EL0 (1UL << 54)
#define ATTR_NO_EXEC     (ATTR_NO_EXEC_EL1 | ATTR_NO_EXEC_EL0)

#define MEM_RAM          (ATTR_NORMAL | ATTR_SHARED | ATTR_ACCESSED)
#define MEM_CODE         (MEM_RAM | ATTR_READ_ONLY | ATTR_NO_EXEC_EL0)
#define MEM_CONST        (MEM_RAM | ATTR_READ_ONLY | ATTR_NO_EXEC)
#define MEM_DATA         (MEM_RAM | ATTR_NO_EXEC)
#define MEM_DEVICE       (ATTR_DEVICE | ATTR_ACCESSED | ATTR_NO_EXEC)

// Type 0: device memory, strictly ordered. Type 1: normal memory, not cached.
#define MAIR_VALUE       ((0x00UL << 0) | (0x44UL << 8))

// 32-bit addresses, 4 KB pages, tables read uncached, upper address range off
#define TCR_VALUE        ((32UL << 0) | (3UL << 12) | (1UL << 23))

#define SCTLR_MMU_ON     (1UL << 0)

#define PERIPHERALS_START 0xFE000000UL
#define PERIPHERALS_END   0xFF000000UL
#define ARM_LOCAL_START   0xFF800000UL  // also covers the GIC
#define ARM_LOCAL_END     0xFFA00000UL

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

  map_pages(BOOT_FLAGS_START_ADDR, BOOT_FLAGS_START_ADDR + PAGE_SIZE, MEM_DATA);   // and core mailbox
  map_pages((uintptr_t)_start, (uintptr_t)_rodata_start, MEM_CODE);
  map_pages((uintptr_t)_rodata_start, (uintptr_t)_data_start, MEM_CONST);
  map_pages((uintptr_t)_data_start, (uintptr_t)_bss_end, MEM_DATA);
  map_stacks((uintptr_t)_boot_stack_top, BOOT_STACK_SLOT_SIZE);
  map_stacks((uintptr_t)_irq_stack_top, IRQ_STACK_SLOT_SIZE);

  map_devices(PERIPHERALS_START, PERIPHERALS_END);
  map_devices(ARM_LOCAL_START, ARM_LOCAL_END);

  arch_dsb();   // the tables must be in RAM before any core uses them
}

void mmu_enable(void)
{
  uint64_t sctlr;

  __asm__ volatile ("msr mair_el1, %0" :: "r" (MAIR_VALUE));
  __asm__ volatile ("msr tcr_el1, %0" :: "r" (TCR_VALUE));
  __asm__ volatile ("msr ttbr0_el1, %0" :: "r" (arch_virt_to_phys(s_level1)));
  __asm__ volatile ("isb; tlbi vmalle1; dsb nsh; isb" ::: "memory");   // no old translations

  __asm__ volatile ("mrs %0, sctlr_el1" : "=r" (sctlr));
  __asm__ volatile ("msr sctlr_el1, %0; isb" :: "r" (sctlr | SCTLR_MMU_ON) : "memory");
}

// ── Fault report ──────────────────────────────────────────────────────────────

// Exception classes and fault status codes in ESR_EL1
#define ESR_CLASS(esr)        ((uint32_t)((esr) >> 26) & 0x3FU)
#define CLASS_INSTRUCTION     0x21U
#define CLASS_DATA            0x25U
#define ESR_STATUS(esr)       ((uint32_t)(esr) & 0x3CU)   // without the table level
#define STATUS_NOT_MAPPED     0x04U
#define STATUS_NOT_ALLOWED    0x0CU
#define ESR_WRITE             (1UL << 6)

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
