#include "scheduler.h"

#include <stdbool.h>
#include <stddef.h>

#include "arch.h"
#include "companion_core.h"
#include "dfu_trigger.h"
#include "gic.h"
#include "interrupts.h"
#include "spinlock.h"
#include "telemetry.h"
#include "uart.h"

#define IDLE_STACK_DEPTH 64

// Per-core scheduler state, including its own lock — see scheduler/docs.md
// "Locking model" for the core_id indexing rules.
typedef struct {
  List ready_list[NUM_TASK_PRIORITIES];
  List blocked_task_list;
  volatile uint32_t *s_clk_freq;
  volatile uint64_t *s_tick_count;
  uint32_t hz;
  bool quantum_ended;     // set by the tick, cleared by the switch that follows it
  Spinlock lock;
  TaskControlBlock idle_tcb;
  StackType_t idle_stack[IDLE_STACK_DEPTH];
} SchedulerCore;

static SchedulerCore g_cores[COMPANION_CORE_MAX_CORES];

TaskControlBlock *p_task_control_block[COMPANION_CORE_MAX_CORES];    // global — visible to assembly

// Weak no-op fallbacks so the scheduler stays linkable without forcing every
// sample to pull in software_timer.o/dfu_trigger.o — see scheduler/docs.md
// "Weak-symbol hooks".
void software_timer_tick(uint64_t now_tick);
__attribute__((weak)) void software_timer_tick(uint64_t now_tick)
{
  (void)now_tick;
}

__attribute__((weak)) StatusCode dfu_trigger_task_start(void)
{
  return E_OK;
}

static void idle_task_func(void *params)
{
  (void)params;
  while (1) {
    arch_wait_for_interrupt();
  }
}

void scheduler_lock(uint32_t core_id)
{
  spinlock_acquire(&g_cores[core_id].lock);
}

void scheduler_unlock(uint32_t core_id)
{
  spinlock_release(&g_cores[core_id].lock);
}

// Initialize the calling core's own scheduler, link clk_freq/tick_count, and initialize its ready lists
StatusCode scheduler_init(uint32_t core_id, volatile uint32_t *p_clk_freq, uint32_t new_hz, volatile uint64_t *p_tick_count)
{
  if ((p_clk_freq == NULL) || (p_tick_count == NULL) || (core_id >= COMPANION_CORE_MAX_CORES)) {
    return E_INVALID_ARGS;
  }

  SchedulerCore *core = &g_cores[core_id];

  spinlock_init(&core->lock);
  core->s_clk_freq = p_clk_freq;
  core->s_tick_count = p_tick_count;
  core->hz = new_hz;
  *core->s_tick_count = 0;
  core->quantum_ended = true;

  for (int i = 0; i < NUM_TASK_PRIORITIES; i++) {
    core->ready_list[i].head = NULL;
    core->ready_list[i].index = NULL;
    core->ready_list[i].list_end = NULL;
    core->ready_list[i].num_items = 0;
  }

  core->blocked_task_list.head = NULL;
  core->blocked_task_list.index = NULL;
  core->blocked_task_list.list_end = NULL;
  core->blocked_task_list.num_items = 0;

  // Fill idle stack with watermark so the overflow check works for the idle task too
  for (int i = 0; i < IDLE_STACK_DEPTH; i++) {
    core->idle_stack[i] = TASK_WATERMARK;
  }

  // No return address: the idle function never returns.
  StackType_t *top = arch_task_stack_init(&core->idle_stack[IDLE_STACK_DEPTH - 1],
                                          (uintptr_t)idle_task_func, 0U, NULL);

  core->idle_tcb.stack_base = core->idle_stack;
  core->idle_tcb.stack_high = &core->idle_stack[IDLE_STACK_DEPTH - 1];
  core->idle_tcb.current_sp = top;
  core->idle_tcb.stack_depth = IDLE_STACK_DEPTH;
  core->idle_tcb.task_id = 0xFFFFU;
  core->idle_tcb.core_id = core_id;
  core->idle_tcb.priority = TASK_PRIORITY_IDLE;
  core->idle_tcb.base_priority = TASK_PRIORITY_IDLE;
  core->idle_tcb.mutexes_held = 0;
  core->idle_tcb.mutexes_owned = 0;
  core->idle_tcb.current_state = TASK_STATE_READY;
  core->idle_tcb.wakeup_time = 0U;
  core->idle_tcb.wakeup_reason = WAKEUP_REASON_NONE;
  core->idle_tcb.state_list_item = (ListItem) { NULL, NULL, &core->idle_tcb, NULL };
  core->idle_tcb.event_list_item = (ListItem) { NULL, NULL, &core->idle_tcb, NULL };

  // Idle never goes through task_create(), so report its creation directly.
#ifdef RTOS_TELEMETRY
  uint32_t telemetry_cpsr = enter_critical();
  telemetry_report_task_created(core->idle_tcb.task_id, core_id, (uint8_t)TASK_PRIORITY_IDLE, "idle");
  exit_critical(telemetry_cpsr);
#endif

  TaskControlBlock *p_idle = &core->idle_tcb;
  scheduler_lock(core_id);
  scheduler_add_to_ready_list(&p_idle);
  scheduler_unlock(core_id);

  // DFU recovery is a single, system-wide service — only core 0 wires it up.
  // Apps must NOT call this themselves (it would create a second, orphaned
  // reboot task); see dfu_trigger.h.
  if (core_id == 0) {
    StatusCode dfu_ret = dfu_trigger_task_start();
    if (dfu_ret != E_OK) {
      return dfu_ret;
    }
  }

#ifdef RTOS_TELEMETRY
  telemetry_report_boot_milestone(BOOT_MS_SCHEDULER_INIT_DONE, BOOT_STAGE_APP, core_id);
#endif

  return E_OK;
}

TaskControlBlock *scheduler_get_current_task()
{
  return p_task_control_block[companion_core_id()];
}

// Adds a task to the back of the ready list of its respective priority, on
// its own core. Caller must hold scheduler_lock((*tcb)->core_id).
StatusCode scheduler_add_to_ready_list(TaskControlBlock **tcb)
{
  if ((tcb == NULL) || (*tcb == NULL) || ((*tcb)->priority >= NUM_TASK_PRIORITIES) || ((*tcb)->core_id >= COMPANION_CORE_MAX_CORES)) {
    return E_INVALID_ARGS;
  }

  List *list = &g_cores[(*tcb)->core_id].ready_list[(*tcb)->priority];
  ListItem *item = &(*tcb)->state_list_item;

  item->owner = *tcb;
  item->container = list;
  item->next = NULL;
  item->prev = list->list_end;

  if (list->list_end != NULL) {
    list->list_end->next = item;
  }
  else {
    list->head = item;       // first item — becomes head and current runner
    list->index = item;
  }

  list->list_end = item;
  list->num_items++;

  (*tcb)->current_state = TASK_STATE_READY;

  return E_OK;
}

// Removes a task from the ready list of its respective priority, on its own
// core. Caller must hold scheduler_lock((*tcb)->core_id).
StatusCode scheduler_remove_from_ready_list(TaskControlBlock **tcb)
{
  if ((tcb == NULL) || (*tcb == NULL) || ((*tcb)->priority >= NUM_TASK_PRIORITIES) || ((*tcb)->core_id >= COMPANION_CORE_MAX_CORES)) {
    return E_INVALID_ARGS;
  }

  ListItem *item = &(*tcb)->state_list_item;
  List *list = item->container;

  if ((list == NULL) || (list != &g_cores[(*tcb)->core_id].ready_list[(*tcb)->priority])) {
    return E_INVALID_ARGS;   // not in the ready list
  }

  // Stitch the linked list
  if (item->prev != NULL) {
    item->prev->next = item->next;
  }
  else {
    list->head = item->next;      // item was the head
  }

  if (item->next != NULL) {
    item->next->prev = item->prev;
  }
  else {
    list->list_end = item->prev;   // item was the tail
  }

  // Advance index if the running task is the one being removed
  if (list->index == item) {
    list->index = (item->next != NULL) ? item->next : list->head;
  }

  list->num_items--;

  item->next = NULL;
  item->prev = NULL;
  item->container = NULL;

  return E_OK;
}

// Scheduler performs a context switch on the calling core, round-robin, highest priority takes precedence
void scheduler_switch_context(void)
{
  uint32_t core_id = companion_core_id();
  SchedulerCore *core = &g_cores[core_id];
  TaskControlBlock *current = p_task_control_block[core_id];

  // Stack watermark check — see scheduler/docs.md "Stack watermark check".
  if ((current != NULL) && (current->stack_base != NULL)
      && (current->stack_base[0] != TASK_WATERMARK)) {
    for ( ; ; ) {
    }
  }

  scheduler_lock(core_id);

  bool is_tick = core->quantum_ended;
  core->quantum_ended = false;

  // Still able to run: mark READY. Only a tick ends its turn; a task preempted
  // between ticks stays at the front of its priority level.
  if ((current != NULL) && (current->current_state == TASK_STATE_RUNNING)) {
    if (current->priority < NUM_TASK_PRIORITIES) {
      current->current_state = TASK_STATE_READY;
      List *list = &core->ready_list[current->priority];
      if (is_tick && (list->index == &current->state_list_item)) {
        list->index = (list->index->next != NULL) ? list->index->next : list->head;
      }
    }
  }

  // Pick the highest-priority non-empty list and run its index task
  for (int i = NUM_TASK_PRIORITIES - 1; i >= 0; i--) {
    if (core->ready_list[i].num_items > 0) {
      current = core->ready_list[i].index->owner;
      current->current_state = TASK_STATE_RUNNING;
      p_task_control_block[core_id] = current;
#ifdef RTOS_TELEMETRY
      if (is_tick) {   // the host counts each report as one tick of run time
        telemetry_report_tick_state(core_id, current->task_id, (uint8_t)current->current_state);
      }
#endif
      scheduler_unlock(core_id);
      return;
    }
  }

  p_task_control_block[core_id] = NULL;
  scheduler_unlock(core_id);
}

static uint32_t scheduler_core_needs_switch(uint32_t core_id)
{
  const TaskControlBlock *current = p_task_control_block[core_id];

  if (current == NULL) {
    return 0U;   // scheduler not started
  }
  for (int i = NUM_TASK_PRIORITIES - 1; i > (int)current->priority; i--) {
    if (g_cores[core_id].ready_list[i].num_items > 0) {
      return 1U;
    }
  }
  return 0U;
}

uint32_t scheduler_switch_needed(void)
{
  return scheduler_core_needs_switch(companion_core_id());
}

// Call after changing core_id's ready list, with its lock still held. The calling
// core needs no signal: it checks for itself once it has released its locks.
static void scheduler_signal_core(uint32_t core_id)
{
  if ((core_id != companion_core_id()) && (scheduler_core_needs_switch(core_id) != 0U)) {
    gic_send_wake_signal(core_id);
  }
}

void scheduler_yield_if_needed(void)
{
  if (arch_irq_enabled() && (scheduler_switch_needed() != 0U)) {
    arch_yield();
  }
}

// Start the calling core's scheduler by performing a context switch and starting its first task
StatusCode scheduler_start(void)
{
  uint32_t core_id = companion_core_id();

  // A tick between picking the first task and starting it would save this boot
  // stack as the task's. The task's own frame turns IRQs back on.
  uint32_t saved = enter_critical();
  scheduler_switch_context();
  if (p_task_control_block[core_id] == NULL) {
    exit_critical(saved);
    return E_EMPTY;
  }

#ifdef RTOS_TELEMETRY
  // Must fire before start_first_task() — that call never returns (rfeia
  // into the first task), so this is the last point this function executes.
  telemetry_report_boot_milestone(BOOT_MS_SCHEDULER_START, BOOT_STAGE_APP, core_id);
#endif

  start_first_task();

  return E_OK;
}

uint64_t scheduler_get_tick_count(void)
{
  return *g_cores[companion_core_id()].s_tick_count;
}

// Caller must hold scheduler_lock(tcb->core_id).
StatusCode scheduler_add_to_blocked_list(TaskControlBlock *tcb, uint64_t wakeup_time)
{
  if ((tcb == NULL) || (tcb->core_id >= COMPANION_CORE_MAX_CORES)) {
    return E_INVALID_ARGS;
  }

  List *blocked_task_list = &g_cores[tcb->core_id].blocked_task_list;

  tcb->wakeup_time = wakeup_time;

  ListItem *item = &tcb->state_list_item;
  item->owner = tcb;
  item->container = blocked_task_list;
  item->next = NULL;
  item->prev = NULL;

  if (blocked_task_list->head == NULL) {
    blocked_task_list->head = item;
    blocked_task_list->list_end = item;
  }
  else if (wakeup_time <= blocked_task_list->head->owner->wakeup_time) {
    item->next = blocked_task_list->head;
    blocked_task_list->head->prev = item;
    blocked_task_list->head = item;
  }
  else {
    ListItem *iter = blocked_task_list->head;
    while (iter->next != NULL && iter->next->owner->wakeup_time <= wakeup_time) {
      iter = iter->next;
    }
    item->next = iter->next;
    item->prev = iter;
    if (iter->next != NULL) {
      iter->next->prev = item;
    }
    else {
      blocked_task_list->list_end = item;
    }
    iter->next = item;
  }

  blocked_task_list->num_items++;
  return E_OK;
}

// Caller must hold scheduler_lock(tcb->core_id).
StatusCode scheduler_remove_from_blocked_list(TaskControlBlock *tcb)
{
  if ((tcb == NULL) || (tcb->core_id >= COMPANION_CORE_MAX_CORES)) {
    return E_INVALID_ARGS;
  }

  List *blocked_task_list = &g_cores[tcb->core_id].blocked_task_list;
  ListItem *item = &tcb->state_list_item;

  if (item->container != blocked_task_list) {
    return E_OK;
  }

  if (item->prev != NULL) {
    item->prev->next = item->next;
  }
  else {
    blocked_task_list->head = item->next;
  }

  if (item->next != NULL) {
    item->next->prev = item->prev;
  }
  else {
    blocked_task_list->list_end = item->prev;
  }

  blocked_task_list->num_items--;
  item->next = NULL;
  item->prev = NULL;
  item->container = NULL;

  return E_OK;
}

// Caller must hold scheduler_lock(tcb->core_id).
void scheduler_wake(TaskControlBlock *tcb)
{
  // A waiter that timed out is ready already, but stays on the wait list until it runs.
  if (tcb->current_state != TASK_STATE_BLOCKED) {
    return;
  }

  scheduler_remove_from_blocked_list(tcb);
  scheduler_add_to_ready_list(&tcb);
  scheduler_signal_core(tcb->core_id);
#ifdef RTOS_TELEMETRY
  telemetry_report_task_unblocked(tcb->task_id, tcb->core_id);
#endif
}

// Caller must hold the lock of the mutex/semaphore that owns the list.
TaskControlBlock *scheduler_highest_waiter(const List *wait_list)
{
  TaskControlBlock *best = NULL;
  for (const ListItem *item = wait_list->head; item != NULL; item = item->next) {
    if ((best == NULL) || (item->owner->priority > best->priority)) {
      best = item->owner;
    }
  }
  return best;
}

// Caller must hold the lock of the mutex/semaphore that owns the list.
void scheduler_remove_from_wait_list(TaskControlBlock *tcb)
{
  ListItem *item = &tcb->event_list_item;
  List *list = item->container;

  if (list == NULL) {
    return;
  }

  if (item->prev != NULL) {
    item->prev->next = item->next;
  }
  else {
    list->head = item->next;
  }

  if (item->next != NULL) {
    item->next->prev = item->prev;
  }
  else {
    list->list_end = item->prev;
  }

  list->num_items--;
  item->next = NULL;
  item->prev = NULL;
  item->container = NULL;
}

// Moves tcb to a new priority level.  If the task is in a ready list (READY or
// RUNNING state) it is relocated to the correct priority bucket.  If blocked,
// only the priority field is updated; scheduler_add_to_ready_list will use the new value
// when the task is eventually unblocked.  Caller must hold scheduler_lock(tcb->core_id).
void scheduler_change_task_priority(TaskControlBlock *tcb, TaskPriorityLevel new_priority)
{
  TaskState saved_state = tcb->current_state;
  int in_ready = ((saved_state == TASK_STATE_READY) || (saved_state == TASK_STATE_RUNNING));

  if (in_ready) {
    ListItem *item = &tcb->state_list_item;
    List *list = item->container;
    if (list != NULL) {
      if (item->prev != NULL) {
        item->prev->next = item->next;
      }
      else {
        list->head = item->next;
      }
      if (item->next != NULL) {
        item->next->prev = item->prev;
      }
      else {
        list->list_end = item->prev;
      }
      if (list->index == item) {
        list->index = (item->next != NULL) ? item->next : list->head;
      }
      list->num_items--;
      item->next = NULL;
      item->prev = NULL;
      item->container = NULL;
    }
  }

  tcb->priority = new_priority;

  if (in_ready) {
    scheduler_add_to_ready_list(&tcb);
    tcb->current_state = saved_state;   // restore RUNNING if it was running when boosted
    scheduler_signal_core(tcb->core_id);
  }
}

static void block_until(uint64_t wakeup_time)
{
  uint32_t core_id = companion_core_id();

  uint32_t cpsr = enter_critical();
  scheduler_lock(core_id);
  scheduler_remove_from_ready_list(&p_task_control_block[core_id]);
  scheduler_add_to_blocked_list(p_task_control_block[core_id], wakeup_time);
  p_task_control_block[core_id]->current_state = TASK_STATE_BLOCKED;
#ifdef RTOS_TELEMETRY
  // block_until() backs task_delay_ms()/task_delay_until_ms() — a timed sleep, not a
  // wait on any sync object.
  telemetry_report_task_blocked(p_task_control_block[core_id]->task_id, core_id, SYNC_KIND_NONE, 0U);
#endif
  scheduler_unlock(core_id);
  exit_critical(cpsr);

  arch_yield();
}

void task_delay_ms(uint64_t ticks)
{
  block_until(scheduler_get_tick_count() + ticks);
}

void task_delay_until_ms(uint64_t *last_wake_time, uint64_t period)
{
  uint64_t next_wake = *last_wake_time + period;
  uint64_t now = scheduler_get_tick_count();
  if (now > next_wake) {
    uart_printf("WARN: task overrun by %u ticks (period %u)\r\n",
                (uint32_t)(now - next_wake), (uint32_t)period);
  }
  block_until(next_wake);
  *last_wake_time += period;
}

// Scheduler tick handler for the calling core: resets its timer, increments
// its tick_count, and checks to unblock its own tasks.
void __attribute__((noinline)) timer_tick_handler(void)
{
  uint32_t core_id = companion_core_id();
  SchedulerCore *core = &g_cores[core_id];

  // Rearm from when this tick was due, not from now, so lateness never adds up.
  // Ticks missed while IRQs were masked are counted here.
  uint64_t next_tick = arch_timer_get_compare();
  do {
    next_tick += *core->s_clk_freq / core->hz;
    (*core->s_tick_count)++;
  } while (next_tick <= arch_counter_read());
  arch_timer_set_compare(next_tick);

  core->quantum_ended = true;

  scheduler_lock(core_id);
  while (core->blocked_task_list.head != NULL && *core->s_tick_count >= core->blocked_task_list.head->owner->wakeup_time) {
    // Leaves any mutex/semaphore wait list alone: that needs the object's lock,
    // so the task removes itself once it runs. See docs.md.
    scheduler_wake(core->blocked_task_list.head->owner);
  }
  scheduler_unlock(core_id);

  // Expire software timers: move any due timers to the active list and signal
  // the software-timer service task once per expiry. Core-0-only service.
  if (core_id == 0) {
    software_timer_tick(*core->s_tick_count);
  }
}
