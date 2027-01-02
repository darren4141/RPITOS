#ifndef ARCH_H
#define ARCH_H

// Everything C code needs from the CPU itself, 32-bit ARM version. Another
// architecture provides the same functions in its own arch.h, and the build
// picks one folder. See docs.md.

#include <stdbool.h>
#include <stdint.h>

/** One stack slot; task stack depths are counted in these. */
typedef uint32_t arch_stack_t;

#define ARCH_STACK_ALIGN 4

// ── Interrupt masking ─────────────────────────────────────────────────────────

/** @brief Mask IRQs and return the previous state for arch_irq_restore(). */
static inline uint32_t arch_irq_save(void)
{
  uint32_t cpsr;
  __asm__ volatile ("mrs %0, cpsr" : "=r" (cpsr));
  __asm__ volatile ("cpsid i"      ::: "memory");
  return cpsr;
}

/** @brief Restore a state returned by arch_irq_save(). */
static inline void arch_irq_restore(uint32_t state)
{
  __asm__ volatile ("msr cpsr_c, %0" :: "r" (state) : "memory");
}

static inline void arch_irq_enable(void)
{
  __asm__ volatile ("cpsie i" ::: "memory");
}

static inline void arch_irq_disable(void)
{
  __asm__ volatile ("cpsid i" ::: "memory");
}

static inline bool arch_irq_enabled(void)
{
  uint32_t cpsr;
  __asm__ volatile ("mrs %0, cpsr" : "=r" (cpsr));
  return (cpsr & (1U << 7)) == 0U;
}

/** @brief Mask IRQs and FIQs — for handing the core over to another image. */
static inline void arch_irq_fiq_disable(void)
{
  __asm__ volatile ("cpsid if" ::: "memory");
}

/** @brief Save the calling task and run whichever task the scheduler picks. */
static inline void arch_yield(void)
{
  __asm__ volatile ("svc #0" ::: "lr", "cc", "memory");   // svc overwrites lr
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
  __asm__ volatile ("mcr p15, 0, %0, c7, c5, 0\n dsb\n isb" :: "r" (0U) : "memory");   // ICIALLU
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

// 32-bit images never turn the data cache on, so these only keep the access order.

static inline void arch_cache_clean(const volatile void *ptr, uint32_t size)
{
  (void)ptr;
  (void)size;
  arch_dsb();
}

static inline void arch_cache_invalidate(volatile void *ptr, uint32_t size)
{
  (void)ptr;
  (void)size;
  arch_dsb();
}

// ── Core identity ─────────────────────────────────────────────────────────────

/** @brief Number of the calling core, 0-3 (MPIDR). */
static inline uint32_t arch_core_id(void)
{
  uint32_t mpidr;
  __asm__ volatile ("mrc p15, 0, %0, c0, c0, 5" : "=r" (mpidr));
  return mpidr & 0x3U;
}

// ── Generic timer (non-secure physical timer, CNTP) ───────────────────────────

/** @brief Free-running counter (CNTPCT). */
static inline uint64_t arch_counter_read(void)
{
  uint32_t lo, hi;
  __asm__ volatile ("mrrc p15, 0, %0, %1, c14" : "=r" (lo), "=r" (hi));
  return ((uint64_t)hi << 32) | lo;
}

/** @brief Counter frequency in Hz as set by firmware (CNTFRQ). */
static inline uint32_t arch_counter_freq(void)
{
  uint32_t frq;
  __asm__ volatile ("mrc p15, 0, %0, c14, c0, 0" : "=r" (frq));
  return frq;
}

/** @brief Read back the value set by arch_timer_set_compare(). */
static inline uint64_t arch_timer_get_compare(void)
{
  uint32_t lo, hi;
  __asm__ volatile ("mrrc p15, 2, %0, %1, c14" : "=r" (lo), "=r" (hi));
  return ((uint64_t)hi << 32) | lo;
}

/** @brief Counter value at which the timer interrupt fires (CNTP_CVAL). */
static inline void arch_timer_set_compare(uint64_t cval)
{
  uint32_t lo = (uint32_t)(cval & 0xFFFFFFFF);
  uint32_t hi = (uint32_t)(cval >> 32);
  __asm__ volatile ("mcrr p15, 2, %0, %1, c14" : : "r" (lo), "r" (hi));
}

/** @brief CNTP_CTL: bit0=ENABLE, bit1=IMASK (0=unmasked), bit2=ISTATUS (RO). */
static inline void arch_timer_set_control(uint32_t ctl)
{
  __asm__ volatile ("mcr p15, 0, %0, c14, c2, 1" : : "r" (ctl));
}

// ── CRC32 instructions ────────────────────────────────────────────────────────

/** @brief Nonzero if this CPU has the CRC32 instructions (ID_ISAR5). */
static inline uint32_t arch_crc32_supported(void)
{
  uint32_t isar5;
  __asm__ volatile ("mrc p15, 0, %0, c0, c2, 5" : "=r" (isar5));
  return (isar5 >> 16) & 0xF;
}

static inline uint32_t arch_crc32_word(uint32_t crc, uint32_t val)
{
  __asm__ volatile ("crc32w %0, %1, %2" : "=r" (crc) : "r" (crc), "r" (val));
  return crc;
}

static inline uint32_t arch_crc32_half(uint32_t crc, uint16_t val)
{
  __asm__ volatile ("crc32h %0, %1, %2" : "=r" (crc) : "r" (crc), "r" ((uint32_t)val));
  return crc;
}

static inline uint32_t arch_crc32_byte(uint32_t crc, uint8_t val)
{
  __asm__ volatile ("crc32b %0, %1, %2" : "=r" (crc) : "r" (crc), "r" ((uint32_t)val));
  return crc;
}

// ── Initial task stack ────────────────────────────────────────────────────────

/**
 * @brief Build the frame a never-yet-run task is first resumed from.
 * @param top Highest word of the task's stack.
 * @param return_addr Where the task lands if its entry function returns.
 * @return The stack pointer to store in the task's TCB.
 * @note Layout [r0-r12][lr][pc][spsr] must match what _irq_handler in
 * startup.s saves and restores.
 */
static inline arch_stack_t *arch_task_stack_init(arch_stack_t *top, uintptr_t entry, uintptr_t return_addr, void *param)
{
  *top-- = 0x00000013U;       // SPSR: SVC mode, ARM state, IRQs enabled
  *top-- = entry;             // PC
  *top-- = return_addr;       // LR
  for (int i = 12; i >= 1; i--) {
    *top-- = 0U;              // R12-R1
  }
  *top = (uintptr_t)param;    // R0
  return top;
}

#endif
