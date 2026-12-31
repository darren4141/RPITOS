#include "arch.h"
#include "companion_core.h"
#include "interrupts.h"
#include "task.h"
#include "telemetry.h"
#include "uart.h"

#include <stdbool.h>
#include <stddef.h>

// Each core gets its own TCB pool — tasks are created, joined and deleted
// only on their own core, so masking IRQs is enough to guard a pool.
// A slot is free while its stack_base is NULL.
static TaskControlBlock tcb_pool[COMPANION_CORE_MAX_CORES][MAX_NUM_TASKS];

// Frees the stacks and slots of this core's ended tasks. A task can't do this
// for itself: it is still running on that stack.
static void task_reclaim_ended(void)
{
  TaskControlBlock *pool = tcb_pool[companion_core_id()];

  for (uint32_t i = 0; i < MAX_NUM_TASKS; i++) {
    uint32_t cpsr = enter_critical();
    StackType_t *stack = NULL;
    if ((pool[i].stack_base != NULL) && (pool[i].current_state == TASK_STATE_DELETED)) {
      stack = pool[i].stack_base;
      pool[i].stack_base = NULL;
    }
    exit_critical(cpsr);

    if (heap_free(stack) != E_OK) {
      uart_printf("WARN: task %u overwrote the memory below its stack\r\n", i);
    }
  }
}

// Takes a free slot for `stack`. READY keeps task_reclaim_ended() away from it.
static TaskControlBlock *task_claim_slot(uint32_t core_id, StackType_t *stack)
{
  TaskControlBlock *tcb = NULL;

  uint32_t cpsr = enter_critical();
  for (uint16_t i = 0; i < MAX_NUM_TASKS; i++) {
    if (tcb_pool[core_id][i].stack_base == NULL) {
      tcb = &tcb_pool[core_id][i];
      tcb->stack_base = stack;
      tcb->current_state = TASK_STATE_READY;
      tcb->task_id = i;
      break;
    }
  }
  exit_critical(cpsr);
  return tcb;
}

StatusCode task_create(TaskFunction task_function, uint16_t stack_depth, TaskPriorityLevel priority, void *task_params, const char *name, TaskControlBlock **p_task_control_block)
{
  uint32_t core_id = companion_core_id();

  if (priority >= NUM_TASK_PRIORITIES) {
    priority = NUM_TASK_PRIORITIES - 1;
  }

  task_reclaim_ended();

  StackType_t *stack = heap_malloc(sizeof(StackType_t) * stack_depth);
  if (stack == NULL) {
    uart_print("Could not create task, out of stack space!");
    return E_OUT_OF_MEM;
  }

  for (int i = 0; i < stack_depth; i++) {
    stack[i] = TASK_WATERMARK;
  }

  TaskControlBlock *tcb = task_claim_slot(core_id, stack);
  if (tcb == NULL) {
    heap_free(stack);
    return E_RESOURCE_EXHAUSTED;
  }

  tcb->core_id = core_id;
  tcb->stack_depth = stack_depth;

#ifdef RTOS_TELEMETRY
  // Mask IRQs around the telemetry_lock-guarded send — see
  // md/client/device/instrumentation.md for why this call site needs it.
  uint32_t telemetry_cpsr = enter_critical();
  telemetry_report_task_created(tcb->task_id, core_id, (uint8_t)priority, name);
  exit_critical(telemetry_cpsr);
#else
  (void)name;
#endif

  tcb->priority = priority;
  tcb->base_priority = priority;
  tcb->mutexes_held = 0;
  tcb->mutexes_owned = 0;
  tcb->wait_lock = NULL;
  tcb->joiner = NULL;

  tcb->stack_high = stack + stack_depth - 1;

  tcb->wakeup_time = 0U;
  tcb->wakeup_reason = WAKEUP_REASON_NONE;

  // initialize stack
  tcb->current_sp = arch_task_stack_init(tcb->stack_high, (uintptr_t)task_function, (uintptr_t)task_exit, task_params);

  tcb->state_list_item = (ListItem) { NULL, NULL, tcb, NULL };
  tcb->event_list_item = (ListItem) { NULL, NULL, tcb, NULL };

  *p_task_control_block = tcb;

  // scheduler_lock() here guards against a concurrent cross-core wake
  // (semaphore_give()/mutex_unlock() from another core) touching this same
  // core's ready list at the same instant — see scheduler_lock()'s doc. IRQs
  // stay masked too, or this core's own tick could spin on the lock forever.
  uint32_t cpsr = enter_critical();
  scheduler_lock(core_id);
  scheduler_add_to_ready_list(&tcb);
  scheduler_unlock(core_id);
  exit_critical(cpsr);
  scheduler_yield_if_needed();

  return E_OK;
}

// Takes a task off the scheduler's lists for good, and wakes whoever is joining
// it. Caller must have IRQs masked.
static void task_retire(TaskControlBlock *task, TaskState final_state)
{
  scheduler_lock(task->core_id);
  scheduler_remove_from_ready_list(&task);
  scheduler_remove_from_blocked_list(task);
  task->current_state = final_state;

  if ((final_state == TASK_STATE_DELETED) && (task->joiner != NULL)) {
    task->joiner->wakeup_reason = WAKEUP_REASON_RESOURCE_ACQUIRED;
    scheduler_wake(task->joiner);
    task->joiner = NULL;
  }
  scheduler_unlock(task->core_id);
}

void task_exit(void)
{
  TaskControlBlock *self = scheduler_get_current_task();
  TaskState final_state = TASK_STATE_DELETED;

  if (self->mutexes_owned > 0U) {
    uart_printf("WARN: task %u ended while holding a mutex\r\n", self->task_id);
    final_state = TASK_STATE_SUSPENDED;
  }

  // IRQs stay masked until another task runs, so nothing frees this stack early.
  enter_critical();
  task_retire(self, final_state);
  arch_yield();
  for ( ; ; ) {
  }
}

// Join and delete only work on tasks from the calling core's pool.
static StatusCode task_check(const TaskControlBlock *task)
{
  const TaskControlBlock *pool = tcb_pool[companion_core_id()];

  if ((task == NULL) || (task == scheduler_get_current_task())) {
    return E_INVALID_ARGS;
  }
  if ((task < pool) || (task >= (pool + MAX_NUM_TASKS))) {
    return E_NOTSUPP;
  }
  return E_OK;
}

static bool task_has_ended(const TaskControlBlock *task)
{
  return (task->stack_base == NULL) || (task->current_state == TASK_STATE_DELETED);
}

StatusCode task_join(TaskControlBlock *task, int64_t timeout_ms)
{
  StatusCode ret = task_check(task);
  if (ret != E_OK) {
    return ret;
  }

  TaskControlBlock *self = scheduler_get_current_task();

  uint32_t cpsr = enter_critical();
  if (!task_has_ended(task)) {
    if ((timeout_ms == 0) || (task->joiner != NULL)) {
      ret = (timeout_ms == 0) ? E_TIMED_OUT : E_BUSY;
      exit_critical(cpsr);
      return ret;
    }

    task->joiner = self;
    scheduler_lock(self->core_id);
    scheduler_remove_from_ready_list(&self);
    if (timeout_ms > 0) {
      scheduler_add_to_blocked_list(self, scheduler_get_tick_count() + (uint64_t)timeout_ms);
    }
    self->current_state = TASK_STATE_BLOCKED;
#ifdef RTOS_TELEMETRY
    telemetry_report_task_blocked(self->task_id, self->core_id, SYNC_KIND_NONE, 0U);
#endif
    scheduler_unlock(self->core_id);
    exit_critical(cpsr);

    arch_yield();

    cpsr = enter_critical();
    // The slot may have been reused by now, so trust only the wake-up reason.
    if (self->wakeup_reason != WAKEUP_REASON_RESOURCE_ACQUIRED) {
      task->joiner = NULL;
      ret = E_TIMED_OUT;
    }
    self->wakeup_reason = WAKEUP_REASON_NONE;
  }
  exit_critical(cpsr);

  if (ret == E_OK) {
    task_reclaim_ended();
  }
  return ret;
}

StatusCode task_delete(TaskControlBlock *task)
{
  StatusCode ret = task_check(task);
  if (ret != E_OK) {
    return ret;
  }

  uint32_t cpsr = enter_critical();
  if (!task_has_ended(task)) {
    // Holding this lock stops another core from waking the task meanwhile.
    Spinlock *wait_lock = task->wait_lock;
    if (wait_lock != NULL) {
      spinlock_acquire(wait_lock);
    }

    if (task->mutexes_owned > 0U) {
      ret = E_BUSY;
    }
    else {
      scheduler_remove_from_wait_list(task);
      for (uint32_t i = 0; i < MAX_NUM_TASKS; i++) {
        TaskControlBlock *other = &tcb_pool[task->core_id][i];
        if (other->joiner == task) {
          other->joiner = NULL;
        }
      }
      task_retire(task, TASK_STATE_DELETED);
    }

    if (wait_lock != NULL) {
      spinlock_release(wait_lock);
    }
  }
  exit_critical(cpsr);

  if (ret == E_OK) {
    task_reclaim_ended();
    scheduler_yield_if_needed();
  }
  return ret;
}
