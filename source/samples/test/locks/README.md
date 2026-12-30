# test/locks

Tests who gets a semaphore or mutex next, mutex timeouts, misuse and priority inheritance.
It runs every case by itself and prints the results; `hil/checks.py` decides whether it
passed.

```
case mutex_order: pass
...
locks: done, 0 failed
```

| Case | What it covers |
|---|---|
| `sem_order` | Five waiters wake by priority, the longest waiting first among equals, one per give |
| `mutex_order` | The same for a mutex |
| `mutex_timeout` | Waits last as long as asked, and an unlock skips waiters that gave up |
| `mutex_errors` | Unlocking a mutex you don't own, and locking one you do |
| `boost_drop` | The owner's priority drops as each waiter gives up |
| `boost_two` | An owner of two mutexes stays boosted until it releases both |
| `boost_busy` | A busy owner stops blocking other tasks once the waiter gives up |
| `mutex_race` | Core 1 unlocks just as waits on core 0 time out; two tasks never own it at once |

A failed check prints `FAIL <case>: line <n>`, with the line in `main.c`.
