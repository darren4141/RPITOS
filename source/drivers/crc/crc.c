#include "crc.h"

#include "arch.h"

StatusCode crc32_init()
{
  return (arch_crc32_supported() != 0) ? E_OK : E_NOTSUPP;
}

static void crc32_hw_update(uint32_t *crc, const uint8_t *data, size_t len)
{
  while (len >= 4) {
    uint32_t val = (uint32_t)data[0] | ((uint32_t)data[1] << 8)
                 | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
    *crc = arch_crc32_word(*crc, val);
    data += 4;
    len -= 4;
  }
  if (len >= 2) {
    uint16_t val = (uint16_t)data[0] | ((uint16_t)data[1] << 8);
    *crc = arch_crc32_half(*crc, val);
    data += 2;
    len -= 2;
  }
  if (len >= 1) {
    *crc = arch_crc32_byte(*crc, *data);
  }
}

void crc32_start(CRC32 *ctx)
{
  ctx->crc = 0xFFFFFFFF;
}

void crc32_update(CRC32 *ctx, const uint8_t *data, size_t len)
{
  crc32_hw_update(&ctx->crc, data, len);
}

void crc32_update_byte(CRC32 *ctx, uint8_t byte)
{
  crc32_update(ctx, &byte, 1);
}

uint32_t crc32_finish(CRC32 *ctx)
{
  return ctx->crc ^ 0xFFFFFFFF;
}

int crc32_verify(CRC32 *ctx, uint32_t expected)
{
  return crc32_finish(ctx) == expected;
}