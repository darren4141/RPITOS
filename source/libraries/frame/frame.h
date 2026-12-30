#ifndef FRAME_H
#define FRAME_H

#include <stdint.h>

#include "status.h"

#define FRAME_MAX_DATA    260U
#define FRAME_MIN_ENCODED 7U                      // COBS byte, SEQ, CMD, CRC
#define FRAME_MAX_ENCODED (FRAME_MAX_DATA + 6U + 2U)
#define FRAME_MAX_SIZE    (FRAME_MAX_ENCODED + 2U)   // with the zero at each end

/**
 * @brief One command or answer; see docs.md for how it looks on the wire.
 */
typedef struct {
  uint8_t seq;
  uint8_t cmd;
  uint16_t len;
  uint8_t data[FRAME_MAX_DATA];
} Frame;

/**
 * @brief Write a frame as it is sent, including the zero at each end.
 * @param out At least FRAME_MAX_SIZE bytes.
 * @return Bytes written, or 0 if frame->len is too large.
 */
uint32_t frame_encode(const Frame *frame, uint8_t *out);

/**
 * @brief Read the bytes between two zeros as a frame.
 * @return E_CORRUPTED if they are not a valid one, E_CRC if the checksum is wrong.
 */
StatusCode frame_decode(const uint8_t *encoded, uint32_t len, Frame *frame);

#endif
