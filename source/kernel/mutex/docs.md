# mutex

Blocking mutex with optional priority inheritance, following the FreeRTOS
approach: a task's priority is only ever restored on unlock once it holds
zero inheritance-enabled mutexes (`mutexes_held == 0`), so nested locks
don't prematurely demote a boosted task. See the `mutex_inheritance` sample
for a worked example and expected trace.

**Ownership.** Only the owner can unlock a mutex, and it can't lock it a second time. Both
return `E_INVALID_ARGS` and change nothing.

**Waking.** `mutex_unlock()` hands the mutex straight to the highest-priority waiter, the
longest-waiting one among equals.

**Timeouts.** When a waiter gives up, the owner drops to the highest priority still
waiting, or to its own. If it holds several inheritance-enabled mutexes it stays boosted
until it releases them all: nothing records which mutex a boost came from. Deleting a
waiting task doesn't drop the boost either; that lasts until the owner unlocks.

**Changing another task's priority** happens under that task's scheduler lock, and so must
the comparison before it. Otherwise a boost from one mutex could be skipped while a
timeout on another is lowering the same task.
