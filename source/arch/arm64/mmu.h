#ifndef MMU_H
#define MMU_H

/**
 * @brief Build the page tables that all cores share. See docs.md, "MMU".
 * @note Called by startup.s on core 0, before any core turns its MMU on.
 */
void mmu_init(void);

/**
 * @brief Turn on the calling core's MMU. Caches stay off.
 * @note Called by startup.s on every core, before any other C code runs there.
 */
void mmu_enable(void);

/**
 * @brief Say in words what caused the current fault, if the memory map explains it.
 * @note Called by common.s after uart_fault_report(). Prints directly, without locks.
 */
void mmu_fault_report(void);

#endif
