# scheduler

Preemptive, priority-based, round-robin-within-priority scheduler. Each
priority level (`TaskPriorityLevel`) has its own ready list; the scheduler
always runs the highest non-empty priority, round-robining between tasks at
that priority on each tick.

## Weak-symbol hooks

`software_timer_tick()` and `dfu_trigger_task_start()` are declared
`__attribute__((weak))` with no-op bodies in `scheduler.c`. `scheduler_init()`
calls both unconditionally, so every app gets DFU recovery for free without
opting in, and the scheduler stays linkable without forcing every sample to
pull in `software_timer.o`/`dfu_trigger.o`. If a sample links the real
`software_timer.c`/`dfu_trigger.c`, the strong definition there overrides
the weak one automatically at link time.

## Locking model

Each core has its own `Spinlock` (`SchedulerCore.lock`) guarding that core's
own ready/blocked lists — not one global lock, so routine ticking on core N
never contends core M's. A task's `core_id` never changes (no task
migration), so every scheduler operation only ever needs exactly one core's
lock.

`scheduler_lock(core_id)`/`scheduler_unlock(core_id)` take the core id
explicitly rather than always operating on the caller's own core, because
callers fall into two groups:
- same-core callers (`scheduler_switch_context`, `timer_tick_handler`,
  `task_create`, `block_until`) pass `companion_core_id()`.
- cross-core callers (`semaphore_give`, `mutex_unlock`,
  `scheduler_change_task_priority`) pass the *target* task's `tcb->core_id`
  — this is what lets a wake-up issued on one core correctly move a task
  that belongs to a different core's scheduler.

`scheduler_add_to_ready_list()`/`scheduler_remove_from_ready_list()`/
`scheduler_add_to_blocked_list()`/`scheduler_remove_from_blocked_list()`/
`scheduler_change_task_priority()` do not take the lock themselves — the
caller must already hold `scheduler_lock(tcb->core_id)` around them.

**Lock order (never reversed):** `enter_critical()` (if same-core IRQ
preemption safety is also needed) → a `Semaphore`/`Mutex`'s own lock → the
target core's `scheduler_lock()`. Taking a `scheduler_lock()` and then a
sync object's lock, on two different cores, is the classic way to deadlock
them against each other — see `spinlock/docs.md`.

**Timeouts.** A mutex's or semaphore's wait list may only change under that object's lock,
and the tick can't take it: it already holds the scheduler lock. So the tick only makes the
task ready, and the task takes itself off the wait list when it runs. Until then another
core can still hand it the resource, and the wait then succeeds. `scheduler_wake()` copes
with a task that is already ready. The tick used to edit the wait list itself, which
crashed when `semaphore_give()` on another core ran at the same moment (`test/memory`,
case `race`).

Never hold `scheduler_lock()` across a blocking wait (a spin-on-task-state
loop) — acquire/release around each short list-touching step instead.

## Tick timing

Each tick is scheduled one period after the last one was *due*. Scheduling it from the
current time would add the interrupt's delay to every tick, so the clock would run slow.

If IRQs stay masked for more than a period, the next tick adds all the missed ones to the
count at once. So a delay of 100 ticks ends 100 ms later, but code must not expect to see
every tick value: compare with `>=`. Time starts at `gentimer_init()`, so ticks due while
`kmain()` had IRQs masked are counted too.

In telemetry builds a late tick still sends one `PKT_TICK_STATE`, so the host's run times
leave out the missed ticks.

## When a switch happens

- **Tick:** ends the running task's turn, so equal-priority tasks rotate.
- **Block:** `block_until()`, `semaphore_take()` and `mutex_lock()` mark the
  task blocked, then call `arch_yield()` (`svc #0`) to switch at once.
- **Wake:** `semaphore_give()` and `mutex_unlock()` call
  `scheduler_yield_if_needed()`, which switches if a more important task on this
  core is now ready.
- **Create:** `task_create()` does the same, so a more important new task runs before it
  returns.
- **Device interrupt:** `_irq_handler` checks `scheduler_switch_needed()` after
  the handler, so a task woken by an interrupt runs as soon as it ends.

Only a tick counts as a tick. The other switches don't advance the tick count,
the round-robin order, or the telemetry tick stream, because the host counts
each `PKT_TICK_STATE` as one tick of run time.

A yield is harmless if the task was already woken before the `svc` runs: the
scheduler just picks among the ready tasks as usual.

- **Another core:** `scheduler_wake()` and `scheduler_change_task_priority()` signal the
  task's core if it should now switch, and `_irq_handler` there does so. See below.

One wake-up still waits for the next tick: a task on the same core, woken by a task that
has IRQs masked.

The idle task sleeps in `wfi` until an interrupt arrives.

## Waking a task on another core

Each core only looks at its own ready lists, so a core that changes another's must tell it.
Without that, the task waited for the other core's next tick: 520 us on average and 1000 us
at worst. With the signal it takes about 40 us, and under 70 us at worst (`test/wakeups`).

1. The waking core changes the ready list and compares it with what the other core is
   running, all under that core's `scheduler_lock()`. The other core picks its tasks under
   the same lock, so it either sees the new task or is signalled.
2. If a more important task is ready, it calls `gic_send_wake_signal()`.
3. `_irq_handler` on the other core clears the signal, *then* calls
   `scheduler_switch_needed()`. A signal that arrives in between causes a second look, so
   none is lost.

Lowering a priority counts too: when a waiter gives up on a mutex, its owner on another core
loses its boost, and a task that was ready all along may now outrank it.

A core that hasn't started its scheduler is not signalled. A core with IRQs masked gets the
signal when it unmasks them. Tasks never move between cores.

## Stack watermark check

`scheduler_switch_context()` checks `stack_base[0] == TASK_WATERMARK` for
the *outgoing* task on every switch and hangs (spins forever) if it's been
overwritten — this is deliberate, so JTAG can inspect `task_id`/`stack_base`
at the exact point of overflow rather than continuing to run on corrupted
state.

## IRQ enable timing

Apps don't need to enable IRQs before `scheduler_start()`: every task's saved state has them
on, so starting the first task enables them.

Enabling them earlier is safe. Until a core's first task starts, its
`p_task_control_block` entry is NULL, and `_irq_handler` counts the tick but doesn't
switch. Without that check, the first tick wrote to address 0 and started a task, so the
rest of `kmain()` never ran (`test/timing`, case `early_tick`).

`scheduler_start()` masks IRQs itself, for apps that enabled them. A
tick after it picks the first task but before that task runs would save the boot
stack pointer in the task's TCB, and the core would then loop in
`start_first_task()` forever.

## Telemetry hooks (`RTOS_TELEMETRY` builds only)

- Idle never goes through `task_create()`, so `scheduler_init()` sends its
  one-shot `PKT_TASK_CREATED` report directly, inline.
- `scheduler_switch_context()` reports the newly-running task/state into that
  core's telemetry tick-ring on every tick.
- `block_until()` and `timer_tick_handler()`'s timeout path report
  block/unblock transitions.

See `telemetry/docs.md` and `md/client/device/instrumentation.md` for the
full design and hook-site rationale.
