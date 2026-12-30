#include "command_server.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "crc.h"
#include "dfu_trigger.h"
#include "frame.h"
#include "heap.h"
#include "reset.h"
#include "scheduler.h"
#include "semaphore.h"
#include "task.h"
#include "uart.h"

#define SEND_TRIES     200U   // 1 ms apart
#define FLUSH_LIMIT_MS 500U

static const char *s_app_name;
static Semaphore s_received;
static TaskControlBlock *s_tcb;

// Filled by the receive interrupt, then left alone until the task clears s_ready.
static uint8_t s_encoded[FRAME_MAX_ENCODED];
static volatile uint32_t s_encoded_len;
static bool s_too_long;
static volatile bool s_ready;

static Frame s_request;
static Frame s_answer;
static uint8_t s_send_buffer[FRAME_MAX_SIZE];

static void command_server_on_receive(uint8_t byte)
{
  if (s_ready) {
    return;   // the host sends again if it gets no answer
  }
  if (byte != 0U) {
    if (s_encoded_len < FRAME_MAX_ENCODED) {
      s_encoded[s_encoded_len++] = byte;
    }
    else {
      s_too_long = true;
    }
    return;
  }

  if (!s_too_long && (s_encoded_len >= FRAME_MIN_ENCODED)) {
    s_ready = true;
    semaphore_give(&s_received);
  }
  else {
    s_encoded_len = 0U;
  }
  s_too_long = false;
}

static CommandStatus command_server_stats(void)
{
  HeapStats heap;
  heap_get_stats(&heap);

  const uint32_t values[] = {
    (uint32_t)scheduler_get_tick_count(),
    heap.total,
    heap.free,
    heap.lowest_free,
    heap.largest_free,
    heap.used_blocks,
  };
  const uint8_t *bytes = (const uint8_t *)values;   // already little-endian
  for (uint32_t i = 0; i < sizeof(values); i++) {
    s_answer.data[s_answer.len++] = bytes[i];
  }
  return COMMAND_OK;
}

static CommandStatus command_server_ping(void)
{
  s_answer.data[s_answer.len++] = COMMAND_PROTOCOL_VERSION;
  for (const char *c = s_app_name; (*c != '\0') && (s_answer.len < FRAME_MAX_DATA); c++) {
    s_answer.data[s_answer.len++] = (uint8_t)*c;
  }
  return COMMAND_OK;
}

static CommandStatus command_server_answer(void)
{
  uint16_t expected_len = (s_request.cmd == COMMAND_RESET) ? 1U : 0U;

  if ((s_request.cmd < COMMAND_PING) || (s_request.cmd > COMMAND_RESET)) {
    return COMMAND_ERR_UNKNOWN_CMD;
  }
  if (s_request.len != expected_len) {
    return COMMAND_ERR_LENGTH;
  }

  switch (s_request.cmd) {
  case COMMAND_PING:  return command_server_ping();
  case COMMAND_STATS: return command_server_stats();
  default:            return (s_request.data[0] <= 1U) ? COMMAND_OK : COMMAND_ERR_VALUE;
  }
}

static void command_server_task(void *params)
{
  (void)params;
  while (1) {
    semaphore_take(&s_received, SEMAPHORE_TAKE_BLOCKING);
    StatusCode ret = frame_decode(s_encoded, s_encoded_len, &s_request);
    s_encoded_len = 0U;
    s_ready = false;
    if (ret != E_OK) {
      continue;   // noise, or a damaged frame
    }

    s_answer.seq = s_request.seq;
    s_answer.cmd = s_request.cmd | COMMAND_ANSWER;
    s_answer.len = 1U;   // the status goes first
    CommandStatus status = command_server_answer();
    s_answer.data[0] = (uint8_t)status;

    uint32_t len = frame_encode(&s_answer, s_send_buffer);
    for (uint32_t i = 0; (i < SEND_TRIES) && (uart_send_bytes(s_send_buffer, len) != E_OK); i++) {
      task_delay_ms(1U);   // printed text has filled the buffer
    }

    if ((s_request.cmd == COMMAND_RESET) && (status == COMMAND_OK)) {
      uart_flush(FLUSH_LIMIT_MS);
      if (s_request.data[0] == 1U) {
        dfu_trigger_request();
      }
      else {
        system_hard_reset();
      }
    }
  }
}

StatusCode command_server_start(const char *app_name)
{
  if (app_name == NULL) {
    return E_INVALID_ARGS;
  }
  StatusCode ret = crc32_init();
  if (ret != E_OK) {
    return ret;
  }

  s_app_name = app_name;
  semaphore_init(&s_received, 1U, 0U, "command_server_sem");
  ret = task_create(command_server_task, 1024, TASK_PRIORITY_5, NULL, "command_server", &s_tcb);
  if (ret == E_OK) {
    uart_rx_irq_enable(command_server_on_receive);
  }
  return ret;
}
