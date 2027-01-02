# dma

BCM2711 legacy DMA controller (channels 0–14).

Channels 0–6 are full "normal" engines, 7–10 are "DMA Lite" (subset, 16-bit
`TXFR_LEN`, no 2D stride), 11–14 are DMA4 (40-bit, different register
layout — not covered here). This driver targets the legacy 32-bit engines.

## Starting a transfer

- **To a device register:** `dma_copy_to_device()` fills in the control block, syncs the buffer
  with the cache and starts. UART TX uses it.
- **Anything else:** fill in the control block, sync the buffers, then call `dma_start()`. See
  `dma_selftest()` for a memory-to-memory example.

Control blocks must be declared `UNCACHED`; both functions refuse any other. The reasons are in
`source/arch/arm64/docs.md`, "Sharing memory with devices".

## Bus addresses

The DMA controller uses VideoCore *bus* addresses, not ARM physical
addresses. RAM buffers and control blocks must be translated with
`BUS_ADDRESS()`; peripheral registers use their `0x7Exxxxxx` bus alias.

`DMA_BUS_ALIAS` is `0xC0000000` — the L2-coherent alias, standard for the
legacy DMA controller. If the mem→mem self-test (`dma_selftest()`) fails to
move data, try `0x40000000` (L2-disabled/direct) instead — that's the one
knob to turn.
