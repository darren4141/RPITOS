# test/wakeups

Measures how long a task on one core takes to start after the other core wakes it. Each
number comes from 200 wake-ups, spread evenly over the woken core's tick period.

| Case | What it covers |
|---|---|
| `semaphore` | `semaphore_give()` to an idle core, and to one busy with a less important task |
| `other_cores` | The same between cores 0 and 2, 0 and 3, and 2 and 3. All other cases use cores 0 and 1 |
| `mutex` | `mutex_unlock()` handing the mutex to the other core |
| `boost` | A task that starts waiting for a mutex raises its owner on the other core, which must run at once |
| `drop` | It gives up, so the owner drops back and a more important task must take over at once |
| `masked` | A wake that arrives while interrupts are off waits, then happens as soon as they are on |
| `lower` | Waking a less important task doesn't interrupt the running one |
| `storm` | Two pairs of tasks wake each other across cores for 2 seconds: none lost, and both ticks keep going |

`hil/checks.py` prints the results as a table and fails if any wake-up took over 100 us. A
missed signal shows up as a wait for the next tick, up to 1000 us.

Not covered: `_irq_handler` must clear the signal *before* it checks the ready lists. Swapping
the two still passes, because the gap in which a signal could be lost is so short.

QEMU doesn't connect these signals to its interrupt controller, so the times fail there.
Use the board.
