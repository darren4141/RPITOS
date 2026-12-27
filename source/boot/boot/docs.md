# boot

Validates and loads an app image from eMMC into RAM, then jumps to it. Used
by the bootloader sample after it has picked an active app slot (see
`emmc/docs.md` for the slot layout).

`boot_check_slot()` is the check at startup; `boot_validate_app()` reads an image
back after an update.

All of these and `boot_load_app()` operate on `current_sector`, a single static
sector-sized scratch buffer — the component is not reentrant and expects to be driven from one task.
