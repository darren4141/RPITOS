# reset

How a running app gets back to the bootloader. The functions are declared in
`reset.h` and implemented per architecture in `source/arch/<arch>/reset.c`.

- `system_hard_reset()` resets the whole chip through the PM watchdog. The firmware,
  bootstrap and bootloader all run again.
- `enter_bootloader()` restarts into DFU mode. **32-bit and 64-bit do this differently.**

Neither returns.

## Updating an app over UART

The steps are the same on both architectures, except for step 3:

1. `dfu_flash.py` keeps sending the trigger `DF 00 DF 00`.
2. The app's UART receive interrupt spots it and wakes the `dfu_reboot` task
   (`dfu_trigger`). The app only listens; it never receives the image itself.
3. The task calls `enter_bootloader()`, which hands over to the bootloader.
4. The bootloader sees the DFU request and receives the image into the inactive slot.
5. It checks the CRC and the architecture marker, makes that slot active on trial, and
   starts the app. The app confirms the slot once it is running; after 3 boots without
   that, the bootloader goes back to the other slot.

## What differs: `enter_bootloader()`

| | 32-bit | 64-bit |
|---|---|---|
| Handover | Jumps to the bootloader still in RAM | Resets the chip |
| DFU request kept in | RAM: `boot_flags.dfu_requested` | eMMC: `wdt_meta.wdt_reset_reason` |
| Runs next | Bootloader | Firmware, bootstrap, bootloader |
| Peripherals and cores 1-3 | Shut down and parked by the app | Cleared by the reset |
| Bootloader code | Whatever is in RAM | Reloaded from eMMC, CRC checked |
| App check on the way in | Skipped, trusts `boot_flags` | Skipped if `boot_flags` survived the reset, else CRC and marker |
| Cost | Fast | Slower, one more eMMC write, noise on the UART |

The request is stored in eMMC on 64-bit because RAM may not survive the reset: on a CM4,
`boot_flags` has been seen both lost and preserved. The bootloader clears the eMMC
request as soon as it reads it. The copy in `boot_flags` lasts until an update succeeds
or RAM loses power, so leave the board off for a few seconds to cancel a request.

### Why 64-bit resets

- After a jump, cores 1-3 would still be running code at 0x80000, where the next app
  is loaded. A reset puts them back in the firmware's spin loop.
- A jump only works if the app undoes everything it set up. That list grows with every
  driver, and again with the MMU, caches and more cores.
- A crash already restarts through the watchdog, so there is only one path to test.

32-bit keeps the jump because it works and is tested. Its order matters: it parks the
companion cores first (see "Re-parking for a DFU/software reboot" in
`companion_core/docs.md`), then stops the timer, GIC and UART. It cannot recover if the
app overwrote the bootloader in RAM; if that becomes a problem, use the 64-bit approach.

## Updating the bootloader (`--self-update`)

The same on both: the running bootloader writes the new one to its own eMMC slot, then
resets the chip. The slots are separate (32-bit at +0, 64-bit at +512), but nothing
checks the image's architecture, so send the one that matches the running bootloader.
