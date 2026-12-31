# gic

## Global vs. per-core init

`gic_init()` used to do everything in one call, hardcoded to core 0. It's now
split in two, because most of what it touches is banked per-core on GIC-400
despite living at one nominal MMIO address:

- `gic_distributor_init()` — the one genuinely global piece (`GICD_CTLR`
  disable/re-enable). Call once, from any single core, before any core calls
  `gic_percore_init()`.
- `gic_percore_init()` — everything else: this core's `GICD_ISENABLER0`/
  `GICD_IPRIORITYR` bits for the PPI range, its mailbox interrupts, its
  `GICC_CTLR`/`GICC_PMR`, and its `CORE_TIMER_IRQCNTL(companion_core_id())` timer routing. **Every** core that
  wants to take IRQs — including core 0 — must call this itself; a core that
  skips it never receives an IRQ no matter what the other two did.

`gic_enable_spi()`/`gic_disable()` remain core-0-targeted / per-core
respectively — see their doc comments in `gic.h`.

## How the EL1 physical timer reaches a core

The tick arrives as GIC interrupt PPI 30 (nCNTPNSIRQ): `_irq_handler` runs it only when
`GICC_IAR` returns 30. This needs PPI 30 to be in Group 1 (non-secure) in `GICD_IGROUPR`,
which only secure firmware can set. On the CM4 it is.

`gic_percore_init()` also routes the timer through the ARM Local controller
(`CORE_TIMER_IRQCNTL`). That was added in case the firmware left PPI 30 in Group 0. It raises
PPI 31 (below) along with PPI 30, but causes no extra interrupts: none in 7294 ticks, counted
on the board.

## Signals between cores: ARM Local mailboxes

Each core has four mailboxes. Writing to one interrupts that core. They are used instead of
the GIC's own core-to-core interrupts (SGIs), which can't be delivered here: `GICD_IGROUPR` is
confirmed write-ignored from this Non-secure-only OS. See `companion_core/docs.md` and
`companion_core_soft_reset_plan.md`'s "Why mailbox, not SGI" for the full investigation.

| Mailbox | Used for |
|---|---|
| 0 | Park a core before a reboot: `gic_send_park_signal()` |
| 1 | "Check whether you should switch tasks": `gic_send_wake_signal()`, see `scheduler/docs.md` |
| 2 | Free |
| 3 | The boot ROM/bootstrap's one-time core release (see `source/arch/arm32/docs.md`) |

**They arrive as PPI 31.** While a core's GIC interface is on, its ARM Local interrupts
reach it only as GIC interrupt 31, so `gic_percore_init()` enables that. Before it did, a
mailbox signal was only noticed when the next tick ran `_irq_handler`, up to 1 ms late.
The handler reads the ARM Local source register rather than `GICC_IAR` for these, so there is
nothing to acknowledge: clearing the mailbox ends the interrupt.

Bits `[3:0]` of `CORE_MBOX_IRQCNTL` are the IRQ enables for mailboxes 0-3 respectively,
mirroring `CORE_TIMER_IRQCNTL`'s IRQ/FIQ split. The receiving core clears its mailbox in
`_irq_handler` by writing 1s to the RDCLR register. (32-bit parking only reads it, but also
turns the mailbox interrupts off.)
