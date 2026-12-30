# test/memory

Tests `heap_malloc()`/`heap_free()` and `task_exit()`/`task_join()`/`task_delete()` on the board.
The HIL host runs it; the rules are in `hil/checks.py`.

After each case it prints the heap usage, which must be back at the starting level:

```
case churn: pass
heap: free 466848, largest 466832, lowest 435040
...
memory: done, 0 failed
```

| Case | Tests |
|---|---|
| `heap` | Neighbours merge, running out, double free |
| `churn` | 10,000 tasks of mixed stack sizes created, ended and joined |
| `slots` | Every task slot used, then all deleted, twice |
| `delete` | Deleting a task that is ready, sleeping, or waiting on a semaphore, mutex or join |
| `owner` | A task holding a mutex can't be deleted until it unlocks |
| `join` | Join timeouts, joining ended tasks, invalid arguments |
| `race` | Core 1 gives a semaphore just as waits on core 0 time out; no count may be lost |

Afterwards the host asks for the heap usage through `command_server`, compares it with the
last printed line, and resets the board.

A failed check prints `FAIL <case>: line <n>`, with the line in `main.c`.
