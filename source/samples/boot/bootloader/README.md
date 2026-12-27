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

Send the 4-byte sequence `DF 00 DF 00` over UART while an app is running, and it restarts into the bootloader to receive an update (see `source/drivers/reset/docs.md`). While the bootloader is waiting for an update, the same sequence starts the transfer. It does not listen for the trigger when it is about to start a valid app: `bootloader_recovery_window()` exists but is switched off.

## Startup messages

```
boot: rpitos bootloader, 64-bit, build 5555b57
emmc: HS52 (50MHz), 8-bit, 7456 MB
boot: active slot A, boot 1 since last healthy app (limit 3, then force update)
boot: slot A (active): OK, 31428 bytes, CRC 0xF9392249
boot: slot B: empty
boot: loading slot A, 31428 bytes
```

- `build` is the git commit, with `-dirty` if it had uncommitted changes.
- The boot count includes normal power-ons. The app resets it once it is healthy.
- Slots are only checked on a cold start or after a rollback. The inactive slot's result is for information and does not affect which app runs.

## Components used

- **Drivers**: `gpio`, `uart`, `emmc`, `crc`, `jtag`
- **Boot library**: `boot`, `dfu_receive`, `dfu_trigger`, `boot_flags`
