#ifndef ARCH_H
#define ARCH_H

// Everything C code needs from the CPU itself, 64-bit ARM version. Provides the
// same functions as the arm32 arch.h. See docs.md.

#include <stdbool.h>
#include <stdint.h>

/** One stack slot; task stack depths are counted in these. */
typedef uint64_t arch_stack_t;

#define ARCH_STACK_ALIGN 16   // SP must be 16-byte aligned or accesses fault

// ── Interrupt masking ─────────────────────────────────────────────────────────

/** @brief Mask IRQs and return the previous state for arch_irq_restore(). */
static inline uint32_t arch_irq_save(void)
{
  uint64_t daif;
  __asm__ volatile ("mrs %0, daif" : "=r" (daif));
  __asm__ volatile ("msr daifset, #2" ::: "memory");
  return (uint32_t)daif;
}

/** @brief Restore a state returned by arch_irq_save(). */
static inline void arch_irq_restore(uint32_t state)
{
  __asm__ volatile ("msr daif, %0" :: "r" ((uint64_t)state) : "memory");
}

static inline void arch_irq_enable(void)
{
  __asm__ volatile ("msr daifclr, #2" ::: "memory");
}

static inline void arch_irq_disable(void)
{
  __asm__ volatile ("msr daifset, #2" ::: "memory");
}

static inline bool arch_irq_enabled(void)
{
  uint64_t daif;
  __asm__ volatile ("mrs %0, daif" : "=r" (daif));
  return (daif & (1U << 7)) == 0U;
}

/** @brief Mask IRQs and FIQs — for handing the core over to another image. */
static inline void arch_irq_fiq_disable(void)
{
  __asm__ volatile ("msr daifset, #3" ::: "memory");
}

/** @brief Save the calling task and run whichever task the scheduler picks. */
static inline void arch_yield(void)
{
  __asm__ volatile ("svc #0" ::: "memory");
}

// ── Barriers and hints ────────────────────────────────────────────────────────

static inline void arch_dmb(void)
{
  __asm__ volatile ("dmb sy" ::: "memory");
}

static inline void arch_dsb(void)
{
  __asm__ volatile ("dsb sy" ::: "memory");
}

static inline void arch_isb(void)
{
  __asm__ volatile ("isb" ::: "memory");
}

/** @brief Drop cached instructions, so code just loaded into RAM is what runs. */
static inline void arch_icache_invalidate(void)
{
  __asm__ volatile ("ic iallu; dsb sy; isb" ::: "memory");
}

/** @brief Wake cores waiting in wfe. */
static inline void arch_sev(void)
{
  __asm__ volatile ("sev");
}

/** @brief Sleep until an interrupt is pending. */
static inline void arch_wait_for_interrupt(void)
{
  __asm__ volatile ("dsb sy; wfi" ::: "memory");
}

static inline void arch_nop(void)
{
  __asm__ volatile ("nop");
}

/**
 * @brief Address of `ptr` in physical memory, for hardware that reads RAM itself (DMA).
 * @note The two are the same today. Use this anyway: the kernel will move later.
 */
static inline uintptr_t arch_virt_to_phys(const volatile void *ptr)
{
  return (uintptr_t)ptr;
}

// ── Memory shared with devices ────────────────────────────────────────────────
// DMA and the GPU read and write RAM directly, past the CPU's cache. See docs.md.

#define ARCH_CACHE_LINE 64U

/** @brief Puts a zero-initialised variable in memory that is never cached. */
#define UNCACHED __attribute__((section(".bss.uncached")))

extern uint8_t _uncached_start[], _uncached_end[];   // from the linker script

/** @brief Whether all of `ptr`..`ptr + size` is in the memory UNCACHED uses. */
static inline bool arch_is_uncached(const volatile void *ptr, uint32_t size)
{
  uintptr_t start = (uintptr_t)ptr;
  uintptr_t end = (uintptr_t)_uncached_end;
  return (start >= (uintptr_t)_uncached_start) && (start <= end) && (size <= (end - start));
}

/** @brief Whether `ptr` starts a cache line, as buffers that a device writes to must. */
static inline bool arch_is_cache_aligned(const volatile void *ptr)
{
  return ((uintptr_t)ptr % ARCH_CACHE_LINE) == 0U;
}

/** @brief Write cached data out to RAM. Call before a device reads the buffer. */
static inline void arch_cache_clean(const volatile void *ptr, uint32_t size)
{
  uintptr_t end = (uintptr_t)ptr + size;
  for (uintptr_t line = (uintptr_t)ptr & ~(uintptr_t)(ARCH_CACHE_LINE - 1U); line < end; line += ARCH_CACHE_LINE) {
    __asm__ volatile ("dc cvac, %0" :: "r" (line) : "memory");
  }
  arch_dsb();
}

/**
 * @brief Drop cached data, so that the next read comes from RAM. Call before and after a
 * device writes the buffer.
 * @note The buffer must start and end on a cache line: anything else in its lines is lost.
 */
static inline void arch_cache_invalidate(volatile void *ptr, uint32_t size)
{
  uintptr_t end = (uintptr_t)ptr + size;
  for (uintptr_t line = (uintptr_t)ptr & ~(uintptr_t)(ARCH_CACHE_LINE - 1U); line < end; line += ARCH_CACHE_LINE) {
    __asm__ volatile ("dc ivac, %0" :: "r" (line) : "memory");
  }
  arch_dsb();
}

// ── Core identity ─────────────────────────────────────────────────────────────

/** @brief Number of the calling core, 0-3 (MPIDR). */
static inline uint32_t arch_core_id(void)
{
  uint64_t mpidr;
  __asm__ volatile ("mrs %0, mpidr_el1" : "=r" (mpidr));
  return (uint32_t)mpidr & 0x3U;
}

// ── Generic timer (non-secure physical timer, CNTP) ───────────────────────────

/** @brief Free-running counter (CNTPCT). */
static inline uint64_t arch_counter_read(void)
{
  uint64_t count;
  __asm__ volatile ("mrs %0, cntpct_el0" : "=r" (count));
  return count;
}

/** @brief Counter frequency in Hz as set by firmware (CNTFRQ). */
static inline uint32_t arch_counter_freq(void)
{
  uint64_t frq;
  __asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (frq));
  return (uint32_t)frq;
}

/** @brief Read back the value set by arch_timer_set_compare(). */
static inline uint64_t arch_timer_get_compare(void)
{
  uint64_t cval;
  __asm__ volatile ("mrs %0, cntp_cval_el0" : "=r" (cval));
  return cval;
}

/** @brief Counter value at which the timer interrupt fires (CNTP_CVAL). */
static inline void arch_timer_set_compare(uint64_t cval)
{
  __asm__ volatile ("msr cntp_cval_el0, %0" : : "r" (cval));
}

/** @brief CNTP_CTL: bit0=ENABLE, bit1=IMASK (0=unmasked), bit2=ISTATUS (RO). */
static inline void arch_timer_set_control(uint32_t ctl)
{
  __asm__ volatile ("msr cntp_ctl_el0, %0" : : "r" ((uint64_t)ctl));
}

// ── CRC32 instructions ────────────────────────────────────────────────────────

/** @brief Nonzero if this CPU has the CRC32 instructions (ID_AA64ISAR0). */
static inline uint32_t arch_crc32_supported(void)
{
  uint64_t isar0;
  __asm__ volatile ("mrs %0, id_aa64isar0_el1" : "=r" (isar0));
  return (uint32_t)(isar0 >> 16) & 0xF;
}

static inline uint32_t arch_crc32_word(uint32_t crc, uint32_t val)
{
  __asm__ volatile ("crc32w %w0, %w1, %w2" : "=r" (crc) : "r" (crc), "r" (val));
  return crc;
}

static inline uint32_t arch_crc32_half(uint32_t crc, uint16_t val)
{
  __asm__ volatile ("crc32h %w0, %w1, %w2" : "=r" (crc) : "r" (crc), "r" ((uint32_t)val));
  return crc;
}

static inline uint32_t arch_crc32_byte(uint32_t crc, uint8_t val)
{
  __asm__ volatile ("crc32b %w0, %w1, %w2" : "=r" (crc) : "r" (crc), "r" ((uint32_t)val));
  return crc;
}

// ── Initial task stack ────────────────────────────────────────────────────────

/**
 * @brief Build the frame a never-yet-run task is first resumed from.
 * @param top Highest slot of the task's stack.
 * @param return_addr Where the task lands if its entry function returns.
 * @return The stack pointer to store in the task's TCB.
 * @note Layout [x0-x30][elr][spsr][pad] must match what _irq_handler in
 * startup.s saves and restores.
 */
static inline arch_stack_t *arch_task_stack_init(arch_stack_t *top, uintptr_t entry, uintptr_t return_addr, void *param)
{
  uintptr_t end = (uintptr_t)(top + 1) & ~(uintptr_t)(ARCH_STACK_ALIGN - 1);
  arch_stack_t *frame = (arch_stack_t *)end - 34;

  for (int i = 1; i < 30; i++) {
    frame[i] = 0U;                 // x1-x29
  }
  frame[0] = (uintptr_t)param;     // x0
  frame[30] = return_addr;         // x30 (LR)
  frame[31] = entry;               // ELR: where eret resumes
  frame[32] = 0x5U;                // SPSR: EL1 with its own SP, interrupts enabled
  frame[33] = 0U;
  return frame;
}

#endif
