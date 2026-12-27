# Makefile

## Header-dependency tracking (`-MMD -MP`)

`CFLAGS` includes `-MMD -MP` so each object gets a `.d` file listing the
headers it `#include`s; `-include $(SAMPLE_OBJECTS:.o=.d)` pulls those back
into `make`'s dependency graph. Without this, the compile rules only depend
on the `.c` file, so a header-only change (no `.c` touched) does not trigger
a rebuild and a stale `.o` can silently keep old header values (enum sizes,
struct layouts, ...) baked in indefinitely.

This is exactly what happened to `telemetry_frame.o`: `telemetry.h` grew
`PKT_SYNC_CREATED`/`PKT_MUTEX_OWNER_CHANGED` (`NUM_TELEMETRY_PACKET_TYPES`
9 → 11) two days after `telemetry_frame.c` was last touched, so `make` never
rebuilt it and its bounds check (`type >= NUM_TELEMETRY_PACKET_TYPES`) kept
silently dropping both new packet types — no compile error, no warning, just
bytes that never reached the wire. See `md/client/device/sync_view.md`'s
postmortem.

## Component dependencies (`deps.mk`)

`config.mk` lists only what `main.c` uses directly. The Makefile then follows
the `DEPS_<name>` lines in `deps.mk` to build the full component list.

- **Adding a component:** create `source/<category>/<name>/<name>.c` and add a
  `DEPS_<name>` line with what it calls directly (no line needed if nothing).
  Names must be unique across categories.
- **A missing entry** shows up as an undefined reference at link time. An
  unknown name stops the build with `unknown component '<name>'`.
- **Circular dependencies are fine** (`scheduler`, `uart` and `semaphore` need
  each other); each component is only visited once.
- **Weak hooks are not listed.** `scheduler` falls back to no-op stubs without
  `dfu_trigger` or `software_timer`, so leaving `dfu_trigger` out of a sample
  silently removes its running-app DFU trigger — there is no link error.
- `UART_MINIMAL` and `WATCHDOG_MINIMAL` shrink the dependencies of the
  components they affect, which keeps the RTOS out of the boot images.

## Rebuilding on config changes

Every object depends on `Makefile`, `deps.mk` and the sample's `config.mk`, so
changing a flag or removing a component takes effect without `make clean`.

## Per-sample limits

These headers only set a default, so a sample can override them in `config.mk`:

```make
SAMPLE_EXTRA_CFLAGS += -DMAX_NUM_TASKS=32 -DUART_BUFFER_SIZE=1024
```

| Limit | Default | Notes |
|---|---|---|
| `MAX_NUM_TASKS` | 16 | per core |
| `UART_BUFFER_SIZE` | 2056 | entries, 4 bytes each; indices are `uint16_t` |
| `TELEMETRY_TICK_RING_DEPTH` | 8 | per core; indices are `uint8_t` |

## Architecture (`ARCH`)

`ARCH` selects a folder under `source/arch/`: `arm32` (default) or `arm64`.
Its `arch.h` is on the include path for all C code, and its
`arch.mk` sets:

| Variable | Meaning |
|---|---|
| `ARCH_BITS` | 32 or 64; also a C macro, and the suffix on boot image file names (`bootloader64.img`) |
| `ARMGNU`, `ARCH_CFLAGS`, `ARCH_LDFLAGS` | toolchain prefix and flags |
| `BUILD_DIR` | output folder: `build` or `build/arm64` |
| `ARCH_SAMPLES` | pattern of samples this architecture can build |
| `QEMU_CMD` | emulator command for `make ... qemu` |

A component that differs per architecture has its `<component>.c` in each arch
folder, with the header and docs staying in the shared tree (`reset` does this).

The linker script is the arch folder's `<sample>.ld` if it exists (boot images),
otherwise its `app.ld`.

Startup code comes from the same folder: `<sample>_startup.s` if it exists,
otherwise `startup.s`. A sample can name another file from that folder with
`SAMPLE_STARTUP` in its `config.mk`, as `boot/wiper` does.

## Build ID

`SAMPLE_BUILD_ID := 1` in a `config.mk` defines `BUILD_ID` for that sample's
`main.c`: the short commit hash, plus `-dirty` if `source/`, `Makefile` or `deps.mk`
has uncommitted changes, or `unknown` without git. Only the bootloader uses it, so
its image differs from one commit to the next even when its code does not.
