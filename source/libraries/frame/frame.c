#include "frame.h"

#include "crc.h"

#define MAX_RAW (FRAME_MAX_DATA + 6U)   // SEQ, CMD, data, CRC

static uint32_t frame_checksum(const uint8_t *data, uint32_t len)
{
  CRC32 crc;
  crc32_start(&crc);
  crc32_update(&crc, data, len);
  return crc32_finish(&crc);
}

uint32_t frame_encode(const Frame *frame, uint8_t *out)
{
  uint8_t raw[MAX_RAW];
  uint32_t len = 0;

  if (frame->len > FRAME_MAX_DATA) {
    return 0U;
  }
  raw[len++] = frame->seq;
  raw[len++] = frame->cmd;
  for (uint32_t i = 0; i < frame->len; i++) {
    raw[len++] = frame->data[i];
  }
  uint32_t crc = frame_checksum(raw, len);
  for (uint32_t i = 0; i < 4U; i++) {
    raw[len++] = (uint8_t)(crc >> (8U * i));
  }

  // COBS: each zero becomes the distance to the next one
  uint32_t pos = 0;
  out[pos++] = 0U;
  uint32_t code_pos = pos++;
  uint8_t code = 1U;
  for (uint32_t i = 0; i < len; i++) {
    if (raw[i] != 0U) {
      out[pos++] = raw[i];
      code++;
    }
    if ((raw[i] == 0U) || ((code == 0xFFU) && (i + 1U < len))) {
      out[code_pos] = code;
      code_pos = pos++;
      code = 1U;
    }
  }
  out[code_pos] = code;
  out[pos++] = 0U;
  return pos;
}

StatusCode frame_decode(const uint8_t *encoded, uint32_t len, Frame *frame)
{
  uint8_t raw[MAX_RAW];
  uint32_t raw_len = 0;
  uint32_t pos = 0;

  while (pos < len) {
    uint32_t code = encoded[pos++];
    if ((code == 0U) || ((code - 1U) > (len - pos)) || ((code - 1U) > (MAX_RAW - raw_len))) {
      return E_CORRUPTED;
    }
    for (uint32_t i = 1; i < code; i++) {
      raw[raw_len++] = encoded[pos++];
    }
    if ((code != 0xFFU) && (pos < len)) {
      if (raw_len == MAX_RAW) {
        return E_CORRUPTED;
      }
      raw[raw_len++] = 0U;
    }
  }
  if (raw_len < 6U) {
    return E_CORRUPTED;
  }

  uint32_t body = raw_len - 4U;
  uint32_t crc = (uint32_t)raw[body] | ((uint32_t)raw[body + 1U] << 8)
                 | ((uint32_t)raw[body + 2U] << 16) | ((uint32_t)raw[body + 3U] << 24);
  if (crc != frame_checksum(raw, body)) {
    return E_CRC;
  }

  frame->seq = raw[0];
  frame->cmd = raw[1];
  frame->len = (uint16_t)(body - 2U);
  for (uint32_t i = 0; i < frame->len; i++) {
    frame->data[i] = raw[i + 2U];
  }
  return E_OK;
}
