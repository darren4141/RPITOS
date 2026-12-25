# arch/arm64

64-bit (AArch64) version of the files in `arch/arm32`. Runs the RTOS samples;
the boot images are 32-bit only.

```bash
make ARCH=arm64                            # every RTOS sample, into build/arm64/
make ARCH=arm64 SAMPLE=rtos/preemption     # one sample
```

| File | Purpose |
|---|---|
| `arch.h` | Same CPU functions as arm32, plus the 64-bit task frame |
| `arch.mk` | Compiler, flags, output folder and which samples are supported |
| `startup.s` | Startup, vector table, IRQ handler and context switch, core parking, `memcpy`/`memset` |
| `app.ld` | One linker script for every app |
| `memory_map.h` | Shared addresses for this architecture |
| `reset.c` | The `reset` component (`source/drivers/reset/`): restarts the board (see below) |

## Running on a CM4

Copy the sample's `.img` to the boot partition as `kernel8.img` and set
`arm_64bit=1` in `config.txt`. The firmware loads it at 0x80000 and starts it
directly: there is no bootloader, so no DFU, A/B slots or trial boots. Where a
32-bit app would jump to the bootloader for DFU, `reset.c` restarts the board.

## Startup

The firmware enters core 0 at EL2. `enter_el1` turns the MMU and caches off,
gives EL1 access to the physical timer, and drops to EL1, where everything runs.

Cores 1-3 wait in the firmware's spin loop until an address appears at 0xE0,
0xE8 or 0xF0. Core 0 points them at `_secondary_boot`, and from there they poll
their slot in the core mailbox until `companion_core_start()` fills it. Core 0
clears the slots *before* releasing the cores; a core only clears its own slot
when re-parking, because at first boot core 0 may already have filled it.

## Context switch

An interrupt saves the task's registers in a 272-byte frame on the task's own
stack: `[x0-x30][elr][spsr][pad]`. `arch_task_stack_init()` builds the same
frame for a new task, so change them together. C handlers run on a per-core IRQ
stack. A timer tick stores the stack pointer in the current TCB and loads the
next task's.

Floating-point registers are not saved, so `-mgeneral-regs-only` stops the
compiler from using them.

## Differences from 32-bit that matter in C code

- Stack slots are 8 bytes, so a task depth of 2048 is 16 KB. The heap doubles to match.
- SP must be 16-byte aligned (`ARCH_STACK_ALIGN`), or the CPU faults.
- With the MMU off, unaligned accesses fault, hence `-mstrict-align`.
- DMA and eMMC take 32-bit addresses, so their buffers must stay below 4 GB.

## Fault output

`PC= A= S= K=`: `A` is the fault address, `S` is `ESR_EL1`, and `K` is 0 undefined
instruction, 1 instruction abort, 2 data abort, 3 other synchronous exception,
4 unexpected vector.

## QEMU

`make ARCH=arm64 SAMPLE=... qemu` uses the `raspi4b` machine, which has the
CM4's UART, GIC, timers and all four cores. Its limits:

- It resets as soon as the watchdog is armed, so samples calling
  `watchdog_init()` restart in a loop. Remove the `PM_RSTC` write there to test.
- I2C3 and UART5 are missing; touching I2C3 is a data abort.
- With no eMMC attached, `emmc: int error` lines are expected.
- It does not model caches, so it cannot show cache or DMA coherency bugs.
