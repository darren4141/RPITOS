# test/timing

Tests the tick, and measures how far it drifts from the PC's clock.

| Case | What it covers |
|---|---|
| `early_tick` | Ticks that arrive before `scheduler_start()` are harmless |
| `create_switch` | A more important new task runs before `task_create()` returns, unless interrupts are off |
| `missed_ticks` | Ticks that come due while interrupts are off are still counted |

Then it prints the tick count and the 54 MHz hardware counter every 100 ms, for 10 seconds
under each load:

| Load | What else is running |
|---|---|
| `idle` | Nothing |
| `switching` | Two tasks waking each other as fast as they can |
| `masked` | Interrupts off for 2.5 ms at a time |

```
clock switching 5000 5000012
```

`hil/checks.py` notes when each line arrives, and prints how fast each clock ran compared
with the PC's:

```
Skew vs PC      Ticks    Counter
idle          +0.007%    +0.006%
switching     +0.002%    +0.002%
masked        -0.003%    -0.003%
```

The hardware counter shows how well the measurement itself works. If it is off too, the PC
or the serial link is to blame, not the kernel.
