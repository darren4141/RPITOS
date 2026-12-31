# task

`task_create()` allocates from two static pools: a fixed-size `TaskControlBlock`
array (`tcb_pool`, `MAX_NUM_TASKS` entries per core) and a per-task stack from
the kernel heap
(`heap_malloc`, see `heap/docs.md`). TCBs are deliberately never adjacent to
any task's stack in memory, so a stack overflow can corrupt at most that
task's own state, never another task's TCB.

`task_init_stack()` hand-builds the initial exception-return frame
(`[R0-R12][LR][PC][SPSR]`) so that `start_first_task()`/the context-switch
path in `startup.s` can `pop`+`rfeia` a never-yet-run task exactly the same
way it resumes a previously-preempted one — see `scheduler/docs.md`.

## Starting a task

If the new task is more important than its creator, it runs before `task_create()` returns.
Set up everything it uses first. With IRQs masked, or before `scheduler_start()`, it only
becomes ready.

## Ending a task

| Call | Use |
|---|---|
| return, or `task_exit()` | The task ends itself |
| `task_join()` | Wait for another task to end |
| `task_delete()` | End another task, whatever it is doing |

A task can't free the stack it is running on, so ending only marks it
`TASK_STATE_DELETED`. The next `task_create()`, `task_join()` or `task_delete()` on that
core frees the stack and the slot. Until then the memory still counts as used.

All of this works only on the task's own core, which is why masking IRQs is enough to
guard the pool. Other cores get `E_NOTSUPP`.

**Reused slots.** After a task ends, a new one can get the same `TaskControlBlock`, and the
same `task_id`. An old pointer then refers to the new task, so don't join or delete a task
that may have ended before others were created. Joining a batch you just created is fine.

**Mutexes.** The data behind a held mutex may be half-written, so `task_delete()` refuses
with `E_BUSY`. A task that *ends* while holding one is stopped for good and prints a
warning; its slot is never reused, because the mutex still points at it.

**Anything else is not cleaned up.** Deleting a task that has taken a semaphore doesn't
give it back, and deleting one halfway through `queue_send()` or `queue_recv()` loses a
place in that queue. Prefer asking a task to return over deleting it.

## `name` param (`RTOS_TELEMETRY` builds only)

`task_create()` takes a `const char *name`, used only to send a one-shot
`PKT_TASK_CREATED` telemetry report at creation time — never stored in
`TaskControlBlock` (storing it there previously caused a hardware
crash-loop; see `md/client/device/instrumentation.md`). In non-telemetry
builds the param is unused. This is the one `telemetry_lock`-touching call
site not already guaranteed to run with IRQs masked, so it wraps the report
in its own `enter_critical()`/`exit_critical()` — see `telemetry/docs.md`.
