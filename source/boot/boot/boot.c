#include "boot.h"

#include "arch.h"
#include "boot_flags.h"
#include "crc.h"
#include "dfu_receive.h"
#include "emmc.h"
#include "memory_map.h"
#include "telemetry.h"
#include "uart.h"

static uint8_t current_sector[SECTOR_SIZE] __attribute__((aligned(4)));
static uint32_t current_sector_counter;
static uint32_t app_ram_offset;

StatusCode boot_init()
{
  current_sector_counter = 0;
  app_ram_offset = 0;

  return E_OK;
}

// Check an image's header and CRC. E_EMPTY: no usable header.
static StatusCode check_image(uint32_t app_sector, StartPacket *hdr, uint32_t *actual_crc)
{
  *actual_crc = 0U;
  hdr->version_num = 0U;
  hdr->fw_length = 0U;
  hdr->crc = 0U;

  if (emmc_read_blocks(app_sector, current_sector, 1U) != E_OK) {
    return E_DATA;
  }
  *hdr = *(const StartPacket *)current_sector;

  // The length limit stops a junk header from causing a very long read.
  if ((hdr->version_num != 1) || (hdr->fw_length == 0)
      || (hdr->fw_length > (EMMC_SECTOR_SIZE_APP - 1U) * SECTOR_SIZE)) {
    return E_EMPTY;
  }

  uint32_t remaining = hdr->fw_length;
  uint32_t sector = app_sector + 1U;
  CRC32 ctx;
  crc32_start(&ctx);

  while (remaining > 0) {
    if (emmc_read_blocks(sector, current_sector, 1U) != E_OK) {
      return E_DATA;
    }
    uint32_t chunk = (remaining < SECTOR_SIZE) ? remaining : SECTOR_SIZE;
    crc32_update(&ctx, current_sector, chunk);
    remaining -= chunk;
    sector++;
  }

  *actual_crc = crc32_finish(&ctx);
  return (*actual_crc == hdr->crc) ? E_OK : E_CRC;
}

static void report_image(const StartPacket *hdr, uint32_t actual_crc, StatusCode status)
{
#ifdef RTOS_TELEMETRY
  telemetry_report_boot_info_image_header(BOOT_STAGE_BOOTLOADER, hdr->version_num, hdr->fw_length,
                                           hdr->crc, actual_crc, (status == E_OK) ? 1U : 0U);
#else
  (void)hdr;
  (void)actual_crc;
  (void)status;
#endif
}

StatusCode boot_validate_app(uint32_t app_sector)
{
  StartPacket hdr;
  uint32_t actual_crc;
  StatusCode ret = check_image(app_sector, &hdr, &actual_crc);

  uart_printf("boot: read back from eMMC: %s, CRC 0x%08X, expected 0x%08X\r\n",
              boot_check_text(ret), actual_crc, hdr.crc);
  report_image(&hdr, actual_crc, ret);
  return ret;
}

const char *boot_check_text(StatusCode status)
{
  switch (status) {
  case E_OK:      return "OK";
  case E_EMPTY:   return "empty";
  case E_CRC:     return "CRC mismatch";
  case E_NOTSUPP: return "wrong architecture";
  case E_DATA:    return "eMMC read failed";
  default:        return "not valid";
  }
}

StatusCode boot_check_slot(uint32_t slot, bool is_active)
{
  uint32_t sector = APP_SLOT_TO_SECTOR(slot);
  StartPacket hdr;
  uint32_t actual_crc;
  StatusCode ret = check_image(sector, &hdr, &actual_crc);

  // The host shows this as the app being booted, so only report the active slot.
  if (is_active) {
    report_image(&hdr, actual_crc, ret);
  }
  if ((ret == E_OK) && !boot_app_has_marker(sector)) {
    ret = E_NOTSUPP;
  }

  uart_printf("boot: slot %s%s: %s", APP_SLOT_LETTER(slot), is_active ? " (active)" : "",
              boot_check_text(ret));
  if ((ret == E_OK) || (ret == E_NOTSUPP)) {
    uart_printf(", %u bytes, CRC 0x%08X", hdr.fw_length, actual_crc);
  }
  else if (ret == E_CRC) {
    uart_printf(", %u bytes, CRC 0x%08X, expected 0x%08X", hdr.fw_length, actual_crc, hdr.crc);
  }
  uart_print("\r\n");
  return ret;
}

bool boot_app_has_marker(uint32_t app_sector)
{
  if (emmc_read_blocks(app_sector + 1U, current_sector, 1U) != E_OK) {
    return false;
  }
  uint32_t marker = *(const uint32_t *)&current_sector[DFU_APP_MARKER_OFFSET];
  if (marker != DFU_APP_MAGIC) {
    uart_printf("boot: wrong app marker 0x%08X, expected 0x%08X - built for another architecture?\r\n",
                marker, DFU_APP_MAGIC);
    return false;
  }
  return true;
}

StatusCode boot_load_app(uint32_t app_sector)
{
  // Read the first sector to get our metadata
  emmc_read_blocks(app_sector, current_sector, 1U);

  StartPacket *start_pkt = (StartPacket *)current_sector;

  uart_printf("boot: loading slot %s, %u bytes\r\n",
              (app_sector == EMMC_SECTOR_APP_B) ? "B" : "A", start_pkt->fw_length);

  uint32_t sectors = BYTES_TO_SECTORS(start_pkt->fw_length);

  // Time the bulk read to see how much time ADMA2 saves
  uint32_t frq = arch_counter_freq();
  uint64_t t_start = arch_counter_read();

  emmc_read_blocks(app_sector + 1, (void *)APP_START_ADDR, sectors);

  uint64_t t_end = arch_counter_read();

  uint64_t bytes = (uint64_t)sectors * SECTOR_SIZE;
  uint32_t us = (frq != 0) ? (uint32_t)((t_end - t_start) * 1000000ULL / frq) : 0;
  uint32_t kbps = (us != 0) ? (uint32_t)(bytes * 1000000ULL / ((uint64_t)us * 1024)) : 0;
  uart_printf("boot: loaded %u sectors (%uB) in %u us (%u KB/s)\r\n",
              sectors, (uint32_t)bytes, us, kbps);

#ifdef RTOS_TELEMETRY
  telemetry_report_boot_milestone(BOOT_MS_APP_LOAD_DONE, BOOT_STAGE_BOOTLOADER, 0);
#endif

  return E_OK;
}

void boot_jump_to_app()
{
  uart_print("boot: jumping to app\r\n");
#ifdef RTOS_TELEMETRY
  telemetry_report_boot_milestone(BOOT_MS_JUMPING_TO_APP, BOOT_STAGE_BOOTLOADER, 0);
#endif

  // Wait for UART PL011 TX FIFO to drain before jumping
  uart_drain();

  // disable interrupts so bootloader IRQs do not fire in the app
  arch_irq_fiq_disable();

  // memory barrier - ensure all memory writes are visible
  arch_dsb();
  arch_icache_invalidate();   // on arm64 the app loads over the bootstrap
  arch_isb();

  // jump
  void (*app_entry)(void) = (void (*)(void)) APP_START_ADDR;
  app_entry();
}
