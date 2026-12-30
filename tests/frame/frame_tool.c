// Lets frame_test.py call the C code. Reads one command per line, in hex:
//   e <seq> <cmd> <data>   prints the encoded frame
//   d <encoded>            prints <seq> <cmd> <data>, or the error number

#include <stdio.h>
#include <string.h>

#include "crc.h"
#include "frame.h"

// The real driver uses CPU instructions the PC doesn't have.
void crc32_start(CRC32 *ctx)
{
  ctx->crc = 0xFFFFFFFFU;
}

void crc32_update(CRC32 *ctx, const uint8_t *data, size_t len)
{
  for (size_t i = 0; i < len; i++) {
    ctx->crc ^= data[i];
    for (int bit = 0; bit < 8; bit++) {
      ctx->crc = (ctx->crc >> 1) ^ ((ctx->crc & 1U) ? 0xEDB88320U : 0U);
    }
  }
}

uint32_t crc32_finish(CRC32 *ctx)
{
  return ctx->crc ^ 0xFFFFFFFFU;
}

static uint32_t from_hex(const char *hex, uint8_t *out)
{
  uint32_t len = 0;
  unsigned value;
  while (sscanf(hex + (2 * len), "%2x", &value) == 1) {
    out[len++] = (uint8_t)value;
  }
  return len;
}

int main(void)
{
  static char line[4096];
  while (fgets(line, sizeof(line), stdin) != NULL) {
    uint8_t bytes[2048];
    uint32_t len = from_hex(line + 2, bytes);
    Frame frame;

    if (line[0] == 'e') {
      uint8_t out[FRAME_MAX_SIZE];
      frame.seq = bytes[0];
      frame.cmd = bytes[1];
      frame.len = (uint16_t)(len - 2U);
      if (frame.len <= FRAME_MAX_DATA) {
        memcpy(frame.data, bytes + 2, frame.len);
      }
      uint32_t size = frame_encode(&frame, out);
      for (uint32_t i = 0; i < size; i++) {
        printf("%02x", out[i]);
      }
    }
    else {
      // An exact-size copy, so reading past the end is caught
      uint8_t encoded[len + 1U];
      memcpy(encoded, bytes, len);
      StatusCode ret = frame_decode(encoded, len, &frame);
      if (ret != E_OK) {
        printf("error %d", ret);
      }
      else {
        printf("%02x%02x", frame.seq, frame.cmd);
        for (uint32_t i = 0; i < frame.len; i++) {
          printf("%02x", frame.data[i]);
        }
      }
    }
    printf("\n");
  }
  return 0;
}
