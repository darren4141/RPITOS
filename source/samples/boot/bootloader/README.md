# bootloader

Bare-metal DFU bootloader for the Raspberry Pi CM4.

Loaded at `0x10000` by the bootstrap. Validates the application image stored in eMMC, then jumps to it. Waits for an update over UART if the active slot has no valid app, the app asked for one, or the app failed to start too many times. The reason is printed.

## Memory layout

| Region | 32-bit | 64-bit |
|---|---|---|
| Bootloader image | `0x10000` | `0x10000` |
| Shared boot flags | `0x88000` | `0x7F000` |
| Application image (RAM) | `0x88400` | `0x80000` |

## Build

```bash
make SAMPLE=boot/bootloader
```

Output: `build/boot/bootloader/bootloader32.elf / .img / .hex`. With `ARCH=arm64`:
`build/arm64/boot/bootloader/bootloader64.*`.

## DFU trigger

Send the 4-byte sequence `DF 00 DF 00` over UART while an app is running, and it restarts into the bootloader to receive an update (see `source/drivers/reset/docs.md`). While the bootloader is waiting for an update, the same sequence starts the transfer.

## Recovering from a broken app

`dfu_flash.py` works whatever the app is doing, with no special steps:

1. The bootloader arms the watchdog for 15 s just before starting the app. An app that
   hangs before arming its own is reset too.
2. On every boot the bootloader listens for the trigger for 500 ms before starting the app.
3. `dfu_flash.py` keeps sending the trigger for 45 s, long enough to cover both.

**Every app must call `watchdog_init()` and kick the watchdog**, or it is reset after 15 s.

What this cannot recover:

- An app that keeps kicking the watchdog but no longer receives on the UART.
- A bad bootloader or bootstrap image, since the window is in the bootloader.

## Startup messages

```
boot: rpitos bootloader, 64-bit, build 5555b57
emmc: HS52 (50MHz), 8-bit, 7456 MB
boot: active slot A, boot 1 since last healthy app (limit 3, then force update)
boot: slot A (active): OK, 31428 bytes, CRC 0xF9392249
boot: slot B: empty
boot: listening 500 ms for an update
boot: loading slot A, 31428 bytes
```

- `build` is the git commit, with `-dirty` if it had uncommitted changes.
- The boot count includes normal power-ons. The app resets it once it is healthy.
- Slots are only checked on a cold start or after a rollback. The inactive slot's result is for information and does not affect which app runs.

## Components used

- **Drivers**: `gpio`, `uart`, `emmc`, `crc`, `jtag`
- **Boot library**: `boot`, `dfu_receive`, `dfu_trigger`, `boot_flags`
