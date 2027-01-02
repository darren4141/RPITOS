#ifndef MMU_H
#define MMU_H

#include <stdint.h>

// ── Page tables ───────────────────────────────────────────────────────────────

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
#define ATTR_UNCACHED    (1UL << 2)
#define ATTR_CACHED      (2UL << 2)
#define ATTR_READ_ONLY   (1UL << 7)
#define ATTR_SHARED      (3UL << 8)     // inner shareable: all cores
#define ATTR_ACCESSED    (1UL << 10)    // the first access would fault without it
#define ATTR_NO_EXEC_EL1 (1UL << 53)
#define ATTR_NO_EXEC_EL0 (1UL << 54)
#define ATTR_NO_EXEC     (ATTR_NO_EXEC_EL1 | ATTR_NO_EXEC_EL0)

// Only code is cached so far. MEM_UNCACHED must stay uncached: devices and code that runs
// with its caches off use that memory too.
#define MEM_RAM          (ATTR_SHARED | ATTR_ACCESSED)
#define MEM_CODE         (MEM_RAM | ATTR_CACHED | ATTR_READ_ONLY | ATTR_NO_EXEC_EL0)
#define MEM_CONST        (MEM_RAM | ATTR_UNCACHED | ATTR_READ_ONLY | ATTR_NO_EXEC)
#define MEM_DATA         (MEM_RAM | ATTR_UNCACHED | ATTR_NO_EXEC)
#define MEM_UNCACHED     (MEM_RAM | ATTR_UNCACHED | ATTR_NO_EXEC)
#define MEM_DEVICE       (ATTR_DEVICE | ATTR_ACCESSED | ATTR_NO_EXEC)

// Type 0: device memory, strictly ordered. Type 1: normal memory, not cached.
// Type 2: normal memory, cached (write-back).
#define MAIR_VALUE       ((0x00UL << 0) | (0x44UL << 8) | (0xFFUL << 16))

// 32-bit addresses, 4 KB pages, tables read uncached, upper address range off
#define TCR_VALUE        ((32UL << 0) | (3UL << 12) | (1UL << 23))

#define SCTLR_MMU_ON     (1UL << 0)
#define SCTLR_ICACHE_ON  (1UL << 12)

#define PERIPHERALS_START 0xFE000000UL
#define PERIPHERALS_END   0xFF000000UL
#define ARM_LOCAL_START   0xFF800000UL  // also covers the GIC
#define ARM_LOCAL_END     0xFFA00000UL

// ── Fault report ──────────────────────────────────────────────────────────────

// Exception classes and fault status codes in ESR_EL1
#define ESR_CLASS(esr)        ((uint32_t)((esr) >> 26) & 0x3FU)
#define CLASS_INSTRUCTION     0x21U
#define CLASS_DATA            0x25U
#define ESR_STATUS(esr)       ((uint32_t)(esr) & 0x3CU)   // without the table level
#define STATUS_NOT_MAPPED     0x04U
#define STATUS_NOT_ALLOWED    0x0CU
#define ESR_WRITE             (1UL << 6)

// ── Functions ─────────────────────────────────────────────────────────────────

/**
 * @brief Build the page tables that all cores share. See docs.md, "MMU".
 * @note Called by startup.s on core 0, before any core turns its MMU on.
 */
void mmu_init(void);

/**
 * @brief Turn on the calling core's MMU and instruction cache. The data cache stays off.
 * @note Called by startup.s on every core, before any other C code runs there.
 */
void mmu_enable(void);

/**
 * @brief Say in words what caused the current fault, if the memory map explains it.
 * @note Called by common.s after uart_fault_report(). Prints directly, without locks.
 */
void mmu_fault_report(void);

#endif
