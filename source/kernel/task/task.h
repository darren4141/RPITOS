#ifndef TASK_H
#define TASK_H

#include "heap.h"
#include "scheduler.h"
#include "status.h"
#include "task_types.h"
#include <stdint.h>

#define TASK_JOIN_BLOCKING -1

/**
 * @brief Allocate a TCB and stack, initialize the task's stack frame, and add it to the calling core's ready list.
 * @note If the new task is more important than the caller, it runs before this returns.
 * @note The task ends when task_function returns. Its TCB is then reused, so don't
 * keep the pointer longer than needed; see docs.md.
 * @note name is used only to send a one-shot PKT_TASK_CREATED telemetry report at creation time (RTOS_TELEMETRY builds)
 * @return E_RESOURCE_EXHAUSTED if the TCB pool is full, E_OUT_OF_MEM if the stack allocation fails.
 */
StatusCode task_create(TaskFunction task_function, uint16_t stack_depth, TaskPriorityLevel priority, void *task_params, const char *name, TaskControlBlock **p_task_control_block);

/**
 * @brief End the calling task. Returning from the task function does the same.
 * @warning Release every mutex first. A task that still holds one is stopped but
 * never cleaned up, because the data it protects may be half-written.
 */
void task_exit(void) __attribute__((noreturn));

/**
 * @brief Wait up to timeout_ms for a task on the calling core to end, then free its stack.
 * @return E_OK if it has ended, E_TIMED_OUT if not, E_BUSY if another task is already
 * joining it, E_NOTSUPP if it belongs to another core, E_INVALID_ARGS for the caller itself.
 */
StatusCode task_join(TaskControlBlock *task, int64_t timeout_ms);

/**
 * @brief End another task on the calling core, whatever it is doing, and free its stack.
 * @note Anything else it was using is not cleaned up; see docs.md. Prefer letting tasks return.
 * @return E_OK if it has ended, E_BUSY if it holds a mutex (nothing changes),
 * E_NOTSUPP if it belongs to another core, E_INVALID_ARGS for the caller itself.
 */
StatusCode task_delete(TaskControlBlock *task);

#endif
