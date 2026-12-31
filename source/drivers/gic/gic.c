#include "gic.h"

#include "arch.h"
#include "companion_core.h"

#define GICD_BASE      0xFF841000UL
#define GICC_BASE      0xFF842000UL
#define ARM_LOCAL_BASE 0xFF800000UL

#define GICD_CTLR      (0x000 / 4)
#define GICD_ISENABLER(n)     ((0x100 + (n) * 4) / 4)
#define GICD_IPRIORITYR(n)    ((0x400 + (n) * 4) / 4)
#define GICD_ITARGETSR(n)     ((0x800 + (n) * 4) / 4)
#define GICD_ICFGR(n)         ((0xC00 + (n) * 4) / 4)

#define GICC_CTLR      (0x000 / 4)
#define GICC_PMR       (0x004 / 4)

#define CORE_TIMER_IRQCNTL(n) (*(volatile uint32_t *)(ARM_LOCAL_BASE + 0x40 + (n) * 4))

// ARM Local per-core mailboxes — signals between cores, delivered as PPI 31 (see docs.md)
#define CORE_MBOX_IRQCNTL(n)  (*(volatile uint32_t *)(ARM_LOCAL_BASE + 0x50 + (n) * 4))
#define CORE_MBOX0_SET(n)     (*(volatile uint32_t *)(ARM_LOCAL_BASE + 0x80 + (n) * 0x10))
#define CORE_MBOX1_SET(n)     (*(volatile uint32_t *)(ARM_LOCAL_BASE + 0x84 + (n) * 0x10))
#define CORE_MBOX_IRQS        ((1U << 0) | (1U << 1))   // park and wake signals

void gic_distributor_init(void)
{
  volatile uint32_t *gicd = (volatile uint32_t *)GICD_BASE;

  // Disable then re-enable — the only genuinely global (non-banked) register
  // this driver touches. Everything PPI/CPU-interface/timer-routing related
  // is per-core and lives in gic_percore_init() instead.
  gicd[GICD_CTLR] = 0;
  arch_dsb();
  gicd[GICD_CTLR] = 1;
  arch_dsb();
}

void gic_percore_init(void)
{
  volatile uint32_t *gicd = (volatile uint32_t *)GICD_BASE;
  volatile uint32_t *gicc = (volatile uint32_t *)GICC_BASE;

  // 1. Enable this core's timer (PPI 30, nCNTPNSIRQ) and its ARM Local interrupts
  // (PPI 31), which carry the mailbox signals — see docs.md.
  gicd[GICD_ISENABLER(0)] = (1U << 30) | (1U << 31);

  // 2. Give both the same priority. IDs 30 and 31 are neighbouring bytes of one register.
  uint32_t pri_reg = 30 / 4;
  uint32_t pri_shift = (30 % 4) * 8;
  gicd[GICD_IPRIORITYR(pri_reg)] =
    (gicd[GICD_IPRIORITYR(pri_reg)] & ~(0xFFFFU << pri_shift)) | (0x8080U << pri_shift);

  // 3. Set this core's CPU interface priority mask — allow all priorities
  gicc[GICC_PMR] = 0xFF;

  // 4. Enable this core's CPU interface
  gicc[GICC_CTLR] = 1;

  // 5. Also route nCNTPNSIRQ via the ARM Local controller (one distinct MMIO
  // address per core) — see docs.md.
  CORE_TIMER_IRQCNTL(companion_core_id()) |= (1 << 1);   // nCNTPNSIRQ → this core's IRQ

  // 6. Enable this core's ARM Local mailbox IRQs — signals from other cores (see docs.md)
  CORE_MBOX_IRQCNTL(companion_core_id()) |= CORE_MBOX_IRQS;

  arch_dsb();
}

void gic_enable_spi(uint32_t intid, uint8_t priority)
{
  volatile uint32_t *gicd = (volatile uint32_t *)GICD_BASE;

  // Priority — one byte per INTID.
  uint32_t pri_reg = intid / 4;
  uint32_t pri_shift = (intid % 4) * 8;
  gicd[GICD_IPRIORITYR(pri_reg)] =
    (gicd[GICD_IPRIORITYR(pri_reg)] & ~(0xFFU << pri_shift)) | ((uint32_t)priority << pri_shift);

  // Target — one byte per INTID; route to core 0 (bit 0). RW for SPIs only.
  uint32_t tgt_reg = intid / 4;
  uint32_t tgt_shift = (intid % 4) * 8;
  gicd[GICD_ITARGETSR(tgt_reg)] =
    (gicd[GICD_ITARGETSR(tgt_reg)] & ~(0xFFU << tgt_shift)) | (0x01U << tgt_shift);

  // Trigger — two bits per INTID; 0b00 = level-sensitive (DMA INT is level high).
  uint32_t cfg_reg = intid / 16;
  uint32_t cfg_shift = (intid % 16) * 2;
  gicd[GICD_ICFGR(cfg_reg)] &= ~(0x3U << cfg_shift);

  // Enable — one bit per INTID.
  gicd[GICD_ISENABLER(intid / 32)] = (1U << (intid % 32));

  arch_dsb();
}

void gic_send_park_signal(uint32_t target_core)
{
  // Any nonzero value raises the target core's mailbox IRQ; it carries no meaning.
  CORE_MBOX0_SET(target_core) = 1U;

  arch_dsb();
}

void gic_send_wake_signal(uint32_t target_core)
{
  arch_dsb();   // the target must see the ready list change before the signal
  CORE_MBOX1_SET(target_core) = 1U;
  arch_dsb();
}

void gic_disable(void)
{
  volatile uint32_t *gicc = (volatile uint32_t *)GICC_BASE;

  gicc[GICC_CTLR] = 0;                                   // this core's CPU interface only — GICD_CTLR is left alone (shared by every other core)

  CORE_TIMER_IRQCNTL(companion_core_id()) &= ~(1U << 1); // undo nCNTPNSIRQ → this core's IRQ routing
  CORE_MBOX_IRQCNTL(companion_core_id()) &= ~CORE_MBOX_IRQS;       // undo mailbox IRQ routing

  arch_dsb();
}