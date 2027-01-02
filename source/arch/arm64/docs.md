# arch/arm64

64-bit (AArch64) version of the files in `arch/arm32`. Runs every sample,
including the boot images. On a real CM4, `bootstrap`, `bootloader`, `preemption` and
`full_demo` have run, including an app update over UART.

```bash
make ARCH=arm64                            # every sample, into build/arm64/
make ARCH=arm64 SAMPLE=rtos/preemption     # one sample
```

| File | Purpose |
|---|---|
| `arch.h` | Same CPU functions as arm32, plus the 64-bit task frame |
| `arch.mk` | Compiler, flags, output folder and which samples are supported |
| `common.s` | Included by every startup file: EL2 exit, fault handlers, `memcpy`/`memset` |
| `startup.s` | Startup for RTOS apps: vector table, IRQ handler and context switch, core parking |
| `bootstrap_startup.s`, `bootloader_startup.s` | Startup for the boot images (`wiper` reuses the bootloader's) |
| `app.ld` | Linker script for every app, and for `bootstrap` and `wiper` |
| `bootloader.ld` | Linker script for the bootloader |
| `memory_map.h` | Shared addresses, app marker and bootloader slot for this architecture |
| `mmu.c`, `mmu.h` | The optional `mmu` component: memory protection (see below) |
| `reset.c` | The `reset` component (`source/drivers/reset/`): restarts the board (see below) |

## Boot chain

Same stages as 32-bit, at different addresses:

| Image | RAM | Stored in |
|---|---|---|
| `bootstrap` | 0x80000 | boot partition |
| `bootloader` | 0x10000, below 0x7F000 | eMMC bootloader slot +512 (32-bit uses +0) |
| app | 0x80000, over the finished bootstrap | eMMC app slot A or B |

- An app's `.img` works both through the bootloader and copied to the boot
  partition, since both load it at 0x80000.
- Loading over the bootstrap means the CPU could still hold its instructions, so
  `boot_jump_to_app()` clears the instruction cache first.
- The app slots and metadata are shared with 32-bit. Each app carries a marker at
  offset 0x20 (`DFU_APP_MAGIC`), and a bootloader neither accepts nor starts an app
  with the other architecture's marker. `--self-update` has no such check: send
  the bootloader from `build/arm64/`.
- The boot images leave cores 1-3 in the firmware's spin loop for the app.
- For DFU from a running app, `enter_bootloader()` records the request in the eMMC
  metadata (`wdt_reset_reason`) and resets the board. 32-bit jumps instead; see
  `source/drivers/reset/docs.md` for the comparison.

## Installing on a CM4

This needs the boot partition mounted twice; after that, apps go over UART.

1. Copy `bootstrap64.img` and `bootloader64.img` from their folders in
   `build/arm64/boot/` to the boot partition. In `config.txt` set:

   ```
   arm_64bit=1
   kernel=bootloader64.img
   ```

2. Boot. The bootloader finds no 64-bit app and waits for DFU. Have it write
   itself to its eMMC slot:

   ```bash
   python scripts/dfu_flash.py COM3 build/arm64/boot/bootloader/bootloader64.img --self-update
   ```

3. Mount again and set `kernel=bootstrap64.img`, so later `--self-update`s take
   effect.

4. Flash apps as usual: `python scripts/dfu_flash.py COM3 build/arm64/rtos/<name>/<name>.img`

To go back to 32-bit, set `arm_64bit=0` and `kernel=bootstrap32.img`; the 32-bit
bootloader is still in its own slot. To run one app without the bootloader, copy
its `.img` over and point `kernel` at it.

Don't rely on `kernel_address`: the CM4's firmware ignored `0x10000` and loaded the
image at 0x80000. Code still ran, but it cleared the wrong `.bss`, so the eMMC driver
saw garbage in its "initialised" flag and hung. The boot images' startup therefore
checks where it is running and copies the image to its linked address if needed.

## Startup

The firmware enters core 0 at EL2. `enter_el1` turns the MMU and caches off,
gives EL1 access to the physical timer, and drops to EL1, where everything runs.

Cores 1-3 wait in the firmware's spin loop until an address appears at 0xE0,
0xE8 or 0xF0. Core 0 points them at `_secondary_boot`, and from there they poll
their slot in the core mailbox until `companion_core_start()` fills it. Core 0
clears the slots *before* releasing the cores; a core only clears its own slot
when re-parking, because at first boot core 0 may already have filled it.

## Memory layout

`app.ld` starts code, constants and data on separate 4 KB pages, and leaves an unused
page below every boot and IRQ stack. The MMU works in whole pages, so this lets it make
code read-only and catch stack overflows. Only apps with the `mmu` component do. The
padding makes an image up to about 8 KB bigger; the stack gaps only take RAM.

## MMU

An app turns the MMU on by adding `mmu` to `SAMPLE_COMPONENTS` in its `config.mk`. Nothing
in its code changes. So far only `test/mmu` does; the boot images and RTOS samples run with
it off. Both caches come on with the MMU.

Every address still means the same place in memory. What changes is what may be done there:

| Addresses | Contents | Access |
|---|---|---|
| below 0x7F000 | page 0 (null pointers), old bootloader | none |
| 0x7F000 | boot flags, core mailbox | read, write |
| from 0x80000 | code | read, run |
| | constants | read |
| | data, `.bss`, heap, task stacks | read, write |
| | boot and IRQ stacks | read, write; the page below each: none |
| up to 0xFE000000 | unused RAM | none |
| 0xFE000000-0xFEFFFFFF | peripherals | read, write |
| 0xFF800000-0xFF9FFFFF | ARM local registers, GIC | read, write |
| the rest | | none |

- All cores share one set of tables, built once by `mmu_init()` and never changed. Each core
  turns on its own MMU with `mmu_enable()`.
- `startup.s` calls both through weak symbols, which the linker removes from other apps.
- Core 0 releases cores 1-3 before turning its MMU on, because the spin table is in page 0.
- The kernel's part uses 4 KB pages from a single table, so an image must end below 2 MB.
  The linker stops the build otherwise.
- RAM is cached (write-back), except the boot flags page and `UNCACHED` variables. The
  hardware keeps the cores' caches in step, but devices need the rules in the next section.
- The CPU may access RAM out of order, so data shared between cores needs a lock or a barrier.
- `mmu_init()` empties the caches for the whole image first, since everything so far was
  written with them off. For the same reason `mmu_enable()` must not use the stack: a core
  whose cache is already on could load the old contents.
- An app must not change its own code while it runs: a core could keep running the old version.
- Task stacks have no guard page yet; the scheduler's stack check still covers them.

While developing an app with the MMU on, set `max_uptime_s` in its `WatchdogConfig`, so that
a mistake in the map can't lock you out of a board you can't reach.

## Sharing memory with devices

DMA, the eMMC controller and the GPU read and write RAM directly. With the data cache on, they
don't see what is only in the cache, and the CPU may not see what they wrote.

| Memory | Rule | Enforced by |
|---|---|---|
| Control structures: DMA control blocks, the eMMC descriptor table, mailbox messages | Declare them `UNCACHED` | `dma_start()` and `mbox_property_call()` return `E_INVALID_ARGS` otherwise |
| Data the device reads | `arch_cache_clean()` before the transfer | The eMMC driver, `dma_copy_to_device()` |
| Data the device writes | `arch_cache_invalidate()` before and after | The eMMC driver |

- `UNCACHED` variables go in `.bss.uncached`. `app.ld` gives them whole pages, which
  `mmu_init()` maps as uncached. They start as zero, so they can't have an initial value.
- A cache line is 64 bytes. Invalidating part of one would also throw away its neighbours'
  changes, so a buffer that a device writes must start and end on a line.
- Code that calls `dma_start()` itself must sync its own buffers. The control block only holds
  raw addresses, so a forgotten sync gives old data, not an error.
- The boot flags page must stay uncached too: the bootloader uses it with its caches off.
- 32-bit images never turn the data cache on, so their sync functions are only barriers.

## Context switch

An interrupt saves the task's registers in a 272-byte frame on the task's own
stack: `[x0-x30][elr][spsr][pad]`. `arch_task_stack_init()` builds the same
frame for a new task, so change them together. C handlers run on a per-core IRQ
stack. To switch, the `switch_task` macro stores the stack pointer in the current
TCB and loads the next task's.

`arch_yield()` is an `svc`, which arrives at `_sync_entry` with the faults. That
checks the exception class before touching the stack, since a bad stack may be
what caused the fault, and saves the same frame only for an `svc`.

Floating-point registers are not saved, so `-mgeneral-regs-only` stops the
compiler from using them.

## Differences from 32-bit that matter in C code

- Stack slots are 8 bytes, so a task depth of 2048 is 16 KB. The heap doubles to match.
- SP must be 16-byte aligned (`ARCH_STACK_ALIGN`), or the CPU faults.
- With the MMU off, and for device memory always, unaligned accesses fault, hence `-mstrict-align`.
- DMA and eMMC take 32-bit addresses, so their buffers must stay below 4 GB.

## Fault output

`PC= A= S= K=`: `A` is the fault address, `S` is `ESR_EL1`, and `K` is 0 undefined
instruction, 1 instruction abort, 2 data abort, 3 other synchronous exception,
4 unexpected vector.

With the `mmu` component, a second line says what the memory map knows about it, such as
`FAULT: null pointer`, `FAULT: write to read-only memory` or
`FAULT: interrupt stack overflow, core 2`.

## QEMU

`make ARCH=arm64 SAMPLE=... qemu` uses the `raspi4b` machine, which has the
CM4's UART, GIC, timers and all four cores. Its limits:

- It resets as soon as the watchdog is armed, so samples calling
  `watchdog_init()` restart in a loop. Remove the `PM_RSTC` write there to test.
  This includes DFU and trial boots.
- I2C3 and UART5 are missing; touching I2C3 is a data abort.
- With no eMMC attached, `emmc: int error` lines are expected, and `bootstrap`
  stops there.
- It does not model caches, so it cannot show cache or DMA coherency bugs.
