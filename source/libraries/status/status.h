#ifndef STATUS_H
#define STATUS_H

typedef enum {
  E_OK                 = 0,
  E_INVALID_ARGS       = 1,
  E_OUT_OF_MEM         = 2,
  E_RESOURCE_EXHAUSTED = 3,
  E_EMPTY              = 4,
  E_TIMED_OUT          = 5,
  E_CORRUPTED          = 6,
  E_ABORTED            = 7,
  E_CMD                = 8,
  E_DATA               = 9,
  E_CRC                = 10,
  E_NOTSUPP            = 11,
  E_NOT_INITIALIZED    = 12,
  E_BUSY               = 13,
} StatusCode;

static inline const char *status_name(StatusCode status)
{
  switch (status) {
  case E_OK:                 return "E_OK";
  case E_INVALID_ARGS:       return "E_INVALID_ARGS";
  case E_OUT_OF_MEM:         return "E_OUT_OF_MEM";
  case E_RESOURCE_EXHAUSTED: return "E_RESOURCE_EXHAUSTED";
  case E_EMPTY:              return "E_EMPTY";
  case E_TIMED_OUT:          return "E_TIMED_OUT";
  case E_CORRUPTED:          return "E_CORRUPTED";
  case E_ABORTED:            return "E_ABORTED";
  case E_CMD:                return "E_CMD";
  case E_DATA:               return "E_DATA";
  case E_CRC:                return "E_CRC";
  case E_NOTSUPP:            return "E_NOTSUPP";
  case E_NOT_INITIALIZED:    return "E_NOT_INITIALIZED";
  case E_BUSY:               return "E_BUSY";
  }
  return "unknown";
}

/**
 * @brief Run expr and print a warning over UART if it doesn't return E_OK.
 * @note Requires uart.h to be included before use.
 */
#define STATUS_OK_OR_WARN(expr)                              \
        do {                                                       \
          StatusCode _sc = (expr);                                 \
          if (_sc != E_OK) {                                       \
            uart_printf("WARN: %s: %s\r\n", #expr, status_name(_sc)); \
          }                                                        \
        } while (0)

#endif
