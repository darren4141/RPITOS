# heap

One static array (256 KB, or 512 KB on 64-bit) that `heap_malloc()` and `heap_free()`
divide into blocks. It mostly holds task stacks, plus queue buffers.

## How it works

Every block starts with a 16-byte header: its size, a used/free marker, and a link to the
next free block. Blocks fill the array with no gaps, so the next header is always at
`address + size`.

- **Allocating** takes the smallest free block that fits and splits off what is left over.
- **Freeing** puts the block back in address order and merges it with free neighbours, so
  two free blocks never touch.

Both walk the free list with IRQs masked, so the time grows with the number of free
blocks. Don't call them from an interrupt.

## Fragmentation

Blocks can't be moved, because tasks hold pointers to them. What keeps it low:

- merging on every free
- few different sizes: a deleted task leaves a gap that fits the next one like it
- allocating long-lived memory at startup, before short-lived tasks come and go

To spot it, compare `free` and `largest_free` from `heap_get_stats()`. If `largest_free`
shrinks while `free` stays level, the heap is fragmenting.

## What it catches

`heap_free()` returns an error, and changes nothing, for:

- a pointer that can't be a block (`E_INVALID_ARGS`)
- a second free, or a header that was overwritten (`E_CORRUPTED`)

A stack grows down, so an overflow hits the header of its own block. Building with
`-DHEAP_FILL_FREED` fills freed memory with `0xDD`, which makes use after free obvious. It
is off by default because it writes every freed byte with IRQs masked.

## Tests

`make test` runs `tests/heap/` on the PC. `test/memory` covers it on the board.
