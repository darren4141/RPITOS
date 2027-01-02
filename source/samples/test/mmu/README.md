# test/mmu

Tests the MMU on all four cores. 64-bit only, and the only app that turns the MMU on. It runs
every case by itself and prints the results; `hil/checks.py` decides whether it passed.

```
case map: pass
...
mmu: done, 0 failed

PC=... A=... S=... K=...
FAULT: interrupt stack overflow, core 0
```

| Case | What it covers |
|---|---|
| `map` | What can be read, written and run in each region, and that guard pages are closed |
| `no_write_and_run` | No page of the kernel is both writable and runnable |
| `cores` | Every core has its MMU and both caches on, and the same settings |
| `lock` | Four cores compete for one spinlock, and no update is lost |
| `ring` | Data passed from core to core with semaphores always arrives |
| `dma` | A DMA copy matches its source, checked at startup |
| `dma_sync` | DMA copies of cached data are never out of date, with new data each time |
| `uncached` | The DMA and mailbox drivers refuse control structures in normal memory |
| `emmc` | The app's own code, read from eMMC by DMA, matches the code in RAM |
| `emmc_unaligned` | The same into a buffer that isn't on a cache line, without changing its neighbour |
| `emmc_write` | Data written to eMMC by DMA, in the unused end of the app's slot, reads back the same |
| `mailbox` | The GPU answers a question about the core clock |
| `icache` | A fixed loop of code runs at the speed only the instruction cache allows |
| `dcache` | Reading memory repeatedly runs at the speed only the data cache allows |
| `timer` | Ticks match the hardware counter |

**The app ends by crashing on purpose:** it overflows core 0's interrupt stack. That must
give the report above, and then the watchdog resets the board.

`map` asks the CPU itself (the `AT` instruction) whether an address can be read or written, and
reads the page tables to see whether it can be run. Neither causes a fault.

`max_uptime_s` is 60, so a broken MMU build that no longer accepts updates still gets back to
the bootloader. Left alone, the app resets and repeats.

A failed check prints `FAIL <case>: line <n>`, with the line in `main.c`.
