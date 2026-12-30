#include "mutex.h"

#include <stddef.h>

#include "arch.h"
#include "interrupts.h"
#include "scheduler.h"
#include "telemetry.h"

void mutex_init(Mutex *mtx, const char *name)
{
  mtx->mutex_owner                    = NULL;
  mtx->mutex_blocked_list.head        = NULL;
  mtx->mutex_blocked_list.index       = NULL;
  mtx->mutex_blocked_list.list_end    = NULL;
  mtx->mutex_blocked_list.num_items   = 0;
  mtx->state                          = MUTEX_STATE_UNLOCKED;
  mtx->inheritance_enabled            = 0;
  mtx->inherited_priority             = TASK_PRIORITY_IDLE;

  spinlock_init(&mtx->lock);

#ifdef RTOS_TELEMETRY
  mtx->sync_id = telemetry_register_sync(SYNC_KIND_MUTEX, TELEMETRY_SYNC_ID_NONE, name);
#else
  (void)name;
#endif
}

// Enable or disable priority inheritance.  Only allowed when the mutex is idle
// (unlocked with no waiters) to avoid inconsistent state mid-transfer.
StatusCode mutex_set_inheritance(Mutex *mtx, uint8_t enable)
{
  uint32_t cpsr = enter_critical();
  spinlock_acquire(&mtx->lock);
  if (mtx->state == MUTEX_STATE_LOCKED || mtx->mutex_blocked_list.num_items > 0) {
    spinlock_release(&mtx->lock);
    exit_critical(cpsr);
    return E_INVALID_ARGS;
  }
  mtx->inheritance_enabled = enable;
  spinlock_release(&mtx->lock);
  exit_critical(cpsr);
  return E_OK;
}

static void mutex_add_to_blocked_list(Mutex *mtx, TaskControlBlock *tcb)
{
  ListItem *ei = &tcb->event_list_item;
  ei->owner     = tcb;
  ei->container = &mtx->mutex_blocked_list;
  ei->next      = NULL;
  ei->prev      = mtx->mutex_blocked_list.list_end;

  if (mtx->mutex_blocked_list.list_end != NULL) {
    mtx->mutex_blocked_list.list_end->next = ei;
  } else {
    mtx->mutex_blocked_list.head = ei;
  }
  mtx->mutex_blocked_list.list_end = ei;
  mtx->mutex_blocked_list.num_items++;
}

// Sets inherited_priority to the highest priority still waiting.
static void mutex_update_inherited_priority(Mutex *mtx)
{
  const TaskControlBlock *waiter = scheduler_highest_waiter(&mtx->mutex_blocked_list);
  mtx->inherited_priority = (waiter != NULL) ? waiter->priority : TASK_PRIORITY_IDLE;
}

// Lowers the owner to what the remaining waiters justify, after one timed out.
static void mutex_drop_boost(Mutex *mtx)
{
  TaskControlBlock *owner = mtx->mutex_owner;
  mutex_update_inherited_priority(mtx);

  scheduler_lock(owner->core_id);
  // With several mutexes, the boost may come from another one. See docs.md.
  if (owner->mutexes_held == 1U) {
    TaskPriorityLevel priority = owner->base_priority;
    if (mtx->inherited_priority > priority) {
      priority = mtx->inherited_priority;
    }
    if (owner->priority != priority) {
      scheduler_change_task_priority(owner, priority);
    }
  }
  scheduler_unlock(owner->core_id);
}

StatusCode mutex_lock(Mutex *mtx, int64_t timeout_ms)
{
  uint32_t cpsr = enter_critical();
  spinlock_acquire(&mtx->lock);
  TaskControlBlock *cur_tcb = scheduler_get_current_task();

  if (mtx->state == MUTEX_STATE_UNLOCKED) {
    mtx->state       = MUTEX_STATE_LOCKED;
    mtx->mutex_owner = cur_tcb;
    cur_tcb->mutexes_owned++;
    if (mtx->inheritance_enabled) {
      cur_tcb->mutexes_held++;
    }
    spinlock_release(&mtx->lock);
#ifdef RTOS_TELEMETRY
    telemetry_report_mutex_owner_changed(mtx->sync_id, 1U, cur_tcb->task_id, cur_tcb->core_id);
#endif
    exit_critical(cpsr);
    return E_OK;
  }

  if (mtx->mutex_owner == cur_tcb) {
    spinlock_release(&mtx->lock);
    exit_critical(cpsr);
    return E_INVALID_ARGS;   // it would wait for itself
  }

  if (timeout_ms == 0) {
    spinlock_release(&mtx->lock);
    exit_critical(cpsr);
    return E_TIMED_OUT;
  }

  mutex_add_to_blocked_list(mtx, cur_tcb);
  cur_tcb->wait_lock = &mtx->lock;

  // Move the waiter onto its own core's blocked list — a self-contained
  // critical section scoped to cur_tcb->core_id only.
  scheduler_lock(cur_tcb->core_id);
  scheduler_remove_from_ready_list(&cur_tcb);
  if (timeout_ms > 0) {
    scheduler_add_to_blocked_list(cur_tcb, scheduler_get_tick_count() + (uint64_t)timeout_ms);
  }
  cur_tcb->current_state = TASK_STATE_BLOCKED;
#ifdef RTOS_TELEMETRY
  telemetry_report_task_blocked(cur_tcb->task_id, cur_tcb->core_id, SYNC_KIND_MUTEX, mtx->sync_id);
#endif
  scheduler_unlock(cur_tcb->core_id);

  // Priority inheritance: if we're higher priority than all current waiters,
  // update inherited_priority and boost the holder if needed. The holder may
  // be on a different core than cur_tcb — deliberately a second, separate
  // critical section scoped to *its* core, never held alongside cur_tcb's
  // core lock, so two different core locks are never nested here (mtx->lock,
  // held for this whole function, is what keeps this consistent against a
  // concurrent mutex_unlock() on the same mutex).
  if (mtx->inheritance_enabled) {
    if (cur_tcb->priority > mtx->inherited_priority) {
      mtx->inherited_priority = cur_tcb->priority;
    }
    // Compared under the lock, as another mutex's timeout may be lowering it.
    TaskControlBlock *owner = mtx->mutex_owner;
    scheduler_lock(owner->core_id);
    if (owner->priority < mtx->inherited_priority) {
      scheduler_change_task_priority(owner, mtx->inherited_priority);
    }
    scheduler_unlock(owner->core_id);
  }

  spinlock_release(&mtx->lock);
  exit_critical(cpsr);

  arch_yield();

  uint32_t cpsr2 = enter_critical();
  spinlock_acquire(&mtx->lock);
  cur_tcb->wait_lock = NULL;
  scheduler_remove_from_wait_list(cur_tcb);   // still on it only after a timeout
  StatusCode result = (mtx->mutex_owner == cur_tcb) ? E_OK : E_TIMED_OUT;
  if ((result == E_TIMED_OUT) && mtx->inheritance_enabled) {
    mutex_drop_boost(mtx);
  }
  spinlock_release(&mtx->lock);
  exit_critical(cpsr2);

  return result;
}

StatusCode mutex_unlock(Mutex *mtx)
{
  uint32_t cpsr = enter_critical();
  spinlock_acquire(&mtx->lock);

  TaskControlBlock *holder = scheduler_get_current_task();
  if ((mtx->state != MUTEX_STATE_LOCKED) || (mtx->mutex_owner != holder)) {
    spinlock_release(&mtx->lock);
    exit_critical(cpsr);
    return E_INVALID_ARGS;
  }

  // Restore holder priority (FreeRTOS approach: only demote when all
  // inheritance mutexes have been released). Holder's own core — separate
  // critical section from next_owner's below (may be a different core).
  holder->mutexes_owned--;
  if (mtx->inheritance_enabled) {
    holder->mutexes_held--;
    if (holder->mutexes_held == 0 && holder->priority != holder->base_priority) {
      scheduler_lock(holder->core_id);
      scheduler_change_task_priority(holder, holder->base_priority);
      scheduler_unlock(holder->core_id);
    }
  }

  TaskControlBlock *next_owner = scheduler_highest_waiter(&mtx->mutex_blocked_list);   // may be on a different core than holder
  mtx->mutex_owner = next_owner;

  if (next_owner == NULL) {
    mtx->state              = MUTEX_STATE_UNLOCKED;
    mtx->inherited_priority = TASK_PRIORITY_IDLE;
#ifdef RTOS_TELEMETRY
    telemetry_report_mutex_owner_changed(mtx->sync_id, 0U, 0U, 0U);
#endif
  } else {
    scheduler_remove_from_wait_list(next_owner);
    mutex_update_inherited_priority(mtx);

    // next_owner's own core — boost (if needed) and the blocked->ready move
    // happen together under one lock/unlock pair.
    next_owner->mutexes_owned++;
    scheduler_lock(next_owner->core_id);
    if (mtx->inheritance_enabled) {
      next_owner->mutexes_held++;
      // Boost new owner if higher-priority tasks are still waiting behind it.
      if (mtx->inherited_priority > next_owner->priority) {
        scheduler_change_task_priority(next_owner, mtx->inherited_priority);
      }
    }
    scheduler_wake(next_owner);
#ifdef RTOS_TELEMETRY
    telemetry_report_mutex_owner_changed(mtx->sync_id, 1U, next_owner->task_id, next_owner->core_id);
#endif
    scheduler_unlock(next_owner->core_id);
  }

  spinlock_release(&mtx->lock);
  exit_critical(cpsr);
  scheduler_yield_if_needed();
  return E_OK;
}
