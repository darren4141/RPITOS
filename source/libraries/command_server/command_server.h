#ifndef COMMAND_SERVER_H
#define COMMAND_SERVER_H

#include "status.h"

#define COMMAND_PROTOCOL_VERSION 1U
#define COMMAND_ANSWER           0x80U   // added to the command in an answer

// Keep in sync with scripts/board.py
typedef enum {
  COMMAND_PING  = 0x01,
  COMMAND_STATS = 0x02,
  COMMAND_RESET = 0x03,
} Command;

typedef enum {
  COMMAND_OK              = 0,
  COMMAND_ERR_UNKNOWN_CMD = 1,
  COMMAND_ERR_LENGTH      = 2,
  COMMAND_ERR_VALUE       = 3,
} CommandStatus;

/**
 * @brief Start answering commands from the host on the console UART.
 * @param app_name Reported by PING; must stay valid.
 * @note Call on core 0, after scheduler_init() and uart_task_start().
 */
StatusCode command_server_start(const char *app_name);

#endif
