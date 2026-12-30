#ifndef BOARD_SERVER_H
#define BOARD_SERVER_H

#include "status.h"

#define BOARD_PROTOCOL_VERSION 1U
#define BOARD_ANSWER           0x80U   // added to the command in an answer

// Keep in sync with scripts/board.py
typedef enum {
  BOARD_CMD_PING  = 0x01,
  BOARD_CMD_STATS = 0x02,
  BOARD_CMD_RESET = 0x03,
} BoardCommand;

typedef enum {
  BOARD_OK              = 0,
  BOARD_ERR_UNKNOWN_CMD = 1,
  BOARD_ERR_LENGTH      = 2,
  BOARD_ERR_VALUE       = 3,
} BoardStatus;

/**
 * @brief Start answering commands from the host on the console UART.
 * @param app_name Reported by PING; must stay valid.
 * @note Call on core 0, after scheduler_init() and uart_task_start().
 */
StatusCode board_server_start(const char *app_name);

#endif
