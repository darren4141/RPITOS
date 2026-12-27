#include "dfu_receive.h"

#include <stdbool.h>

#include "arch.h"
#include "boot.h"
#include "boot_flags.h"
#include "crc.h"
#include "dfu_trigger.h"
#include "emmc.h"
#include "telemetry.h"
#include "uart.h"
#include "watchdog.h"

#define DFU_ACK               0x06
#define DFU_NACK              0x15

#define DFU_PACKET_TIMEOUT_MS 500U    // one whole packet; 256 bytes take 23 ms
#define DFU_IDLE_TIMEOUT_MS   3000U   // between packets

static uint32_t sectors_written;
static uint8_t current_sector[SECTOR_SIZE];
static uint32_t current_sector_counter;
static bool unwritten_sector;
static bool started;
static bool is_self_update;
static uint32_t dfu_base_sector;   // header sector of the slot being written

#ifdef RTOS_TELEMETRY
// Which image this session is writing — DFU_TARGET_UNKNOWN until CMD_START/
// _SELF_UPDATE pins it, then held for the rest of the session (including
// telemetry_report_dfu_event(DFU_EVT_ABORTED, ...) calls after that point).
static uint8_t dfu_telemetry_target;
// Last percent-of-img_length boundary a DFU_EVT_DATA_PROGRESS was sent at —
// see the throttling note on telemetry_report_dfu_event() call sites below.
static uint32_t dfu_telemetry_last_pct;
#endif

// Read one byte, or give up at `deadline` (a counter value).
static StatusCode rx_until(uint8_t *out, uint64_t deadline)
{
  while (uart_rx_nonblocking(out) != E_OK) {
    if (arch_counter_read() >= deadline) {
      return E_TIMED_OUT;
    }
  }
  return E_OK;
}

static uint64_t deadline_ms(uint32_t ms)
{
  return arch_counter_read() + ((uint64_t)arch_counter_freq() * ms / 1000U);
}

// Receive one packet. Every wait is bounded, so an abandoned transfer always
// ends and the next one can start. See docs.md.
static StatusCode dfu_packet_receive(DFU_Packet *packet)
{
  uint8_t byte = 0;
  uint8_t header[3];
  uint8_t trailer[5];

  // The limit covers the whole wait: stray bytes must not extend it.
  uint64_t deadline = deadline_ms(DFU_IDLE_TIMEOUT_MS);
  while (byte != PACKET_SOF) {
    if ((arch_counter_read() >= deadline) || (rx_until(&byte, deadline) != E_OK)) {
      return E_TIMED_OUT;
    }
  }

  deadline = deadline_ms(DFU_PACKET_TIMEOUT_MS);
  for (uint32_t i = 0; i < sizeof(header); i++) {
    if (rx_until(&header[i], deadline) != E_OK) {
      return E_TIMED_OUT;
    }
  }
  packet->CMD = header[0];
  packet->LEN = (uint16_t)(((uint32_t)header[1] << 8U) | header[2]);
  if ((packet->CMD < CMD_REQ) || (packet->CMD >= NUM_CMDS)
      || (packet->LEN == 0U) || (packet->LEN > MAX_DATA_SIZE_BYTES)) {
    return E_CORRUPTED;
  }

  for (uint32_t i = 0; i < packet->LEN; i++) {
    if (rx_until(&packet->DATA[i], deadline) != E_OK) {
      return E_TIMED_OUT;
    }
  }
  for (uint32_t i = 0; i < sizeof(trailer); i++) {
    if (rx_until(&trailer[i], deadline) != E_OK) {
      return E_TIMED_OUT;
    }
  }
  packet->CRC = ((uint32_t)trailer[0] << 24U) | ((uint32_t)trailer[1] << 16U)
                | ((uint32_t)trailer[2] << 8U) | trailer[3];
  return (trailer[4] == PACKET_EOF) ? E_OK : E_CORRUPTED;
}

StatusCode dfu_init()
{
  sectors_written = 0;
  current_sector_counter = 0;
  unwritten_sector = false;
  started = false;
  is_self_update = false;
  dfu_base_sector = 0;
#ifdef RTOS_TELEMETRY
  dfu_telemetry_target = DFU_TARGET_UNKNOWN;
  dfu_telemetry_last_pct = 0;
#endif

  return E_OK;
}

StatusCode dfu_receive()
{
  dfu_init();
  dfu_trigger_reset();

#ifdef RTOS_TELEMETRY
  telemetry_report_dfu_event(DFU_EVT_WAITING_TRIGGER, DFU_TARGET_UNKNOWN, 0);
#endif

  // Wait for the DFU trigger key
  while (1) {
    uint8_t byte = uart_rx();
    if (dfu_trigger_feed(byte)) {
      uart_tx_raw(DFU_ACK);
      dfu_trigger_reset();
#ifdef RTOS_TELEMETRY
      telemetry_report_dfu_event(DFU_EVT_TRIGGER_MATCHED, DFU_TARGET_UNKNOWN, 0);
#endif
      break;
    }
  }

  DfuState state = DFU_STATE_START;

  uint32_t img_expected_crc;
  uint32_t img_length = 0;
  uint32_t bytes_hashed = 0;
  CRC32 crc_ctx;

  while (state != DFU_STATE_DONE && state != DFU_STATE_ABORT) {
    DFU_Packet packet;
    StatusCode rx_status = dfu_packet_receive(&packet);
    if (rx_status != E_OK) {
      // Transfer abandoned or garbled. We were writing the *inactive* slot, so
      // the active slot is untouched - just abandon without committing the flip.
      uart_print((rx_status == E_TIMED_OUT) ? "DFU: session timed out\r\n" : "DFU: bad packet, session ended\r\n");
#ifdef RTOS_TELEMETRY
      telemetry_report_dfu_event(DFU_EVT_ABORTED, dfu_telemetry_target, DFU_ABORT_TIMEOUT);
#endif
      return rx_status;
    }
    switch (packet.CMD) {
    case CMD_REQ:
      // Send version, slot info
      break;

    case CMD_START:
      if (!started) {
        if (packet.LEN != sizeof(StartPacket)) {
          uart_tx_raw(DFU_NACK);
          state = DFU_STATE_ABORT;
#ifdef RTOS_TELEMETRY
          telemetry_report_dfu_event(DFU_EVT_ABORTED, DFU_TARGET_UNKNOWN, DFU_ABORT_BAD_START_LEN);
#endif
          break;
        }
        state = DFU_STATE_RECIEVE_DATA;
        for (uint32_t i = 0; i < sizeof(StartPacket); i++) {
          current_sector[i] = packet.DATA[i];
        }

        const StartPacket *start_pkt = (const StartPacket *)packet.DATA;
        img_expected_crc = start_pkt->crc;
        img_length = start_pkt->fw_length;
        crc32_start(&crc_ctx);

        // A/B: write the inactive slot. The active (running) slot is left
        // untouched and stays valid until we validate and flip at CMD_FINISH.
        dfu_base_sector = APP_SLOT_TO_SECTOR(APP_SLOT_OTHER(wdt_meta.active_app_slot));
        emmc_write_blocks(dfu_base_sector, current_sector, 1U);
        sectors_written = 1;

        is_self_update = false;
        started = true;
#ifdef RTOS_TELEMETRY
        dfu_telemetry_target = DFU_TARGET_APP;
        telemetry_report_dfu_event(DFU_EVT_START_RECEIVED, DFU_TARGET_APP, img_length);
#endif
        uart_tx_raw(DFU_ACK);
      }
      else {
        uart_tx_raw(DFU_NACK);
        state = DFU_STATE_ABORT;
#ifdef RTOS_TELEMETRY
        telemetry_report_dfu_event(DFU_EVT_ABORTED, dfu_telemetry_target, DFU_ABORT_ALREADY_STARTED);
#endif
      }
      break;

    case CMD_START_SELF_UPDATE:
      if (!started) {
        if (packet.LEN != sizeof(StartPacket)) {
          uart_tx_raw(DFU_NACK);
          state = DFU_STATE_ABORT;
#ifdef RTOS_TELEMETRY
          telemetry_report_dfu_event(DFU_EVT_ABORTED, DFU_TARGET_UNKNOWN, DFU_ABORT_BAD_START_LEN);
#endif
          break;
        }
        state = DFU_STATE_RECIEVE_DATA;
        for (uint32_t i = 0; i < sizeof(StartPacket); i++) {
          current_sector[i] = packet.DATA[i];
        }

        const StartPacket *start_pkt = (const StartPacket *)packet.DATA;
        img_expected_crc = start_pkt->crc;
        img_length = start_pkt->fw_length;
        crc32_start(&crc_ctx);

        dfu_base_sector = EMMC_SECTOR_BOOTLOADER;
        emmc_write_blocks(dfu_base_sector, current_sector, 1U);
        sectors_written = 1;

        is_self_update = true;
        started = true;
#ifdef RTOS_TELEMETRY
        dfu_telemetry_target = DFU_TARGET_BOOTLOADER;
        telemetry_report_dfu_event(DFU_EVT_START_RECEIVED, DFU_TARGET_BOOTLOADER, img_length);
#endif
        uart_tx_raw(DFU_ACK);
      }
      else {
        uart_tx_raw(DFU_NACK);
        state = DFU_STATE_ABORT;
#ifdef RTOS_TELEMETRY
        telemetry_report_dfu_event(DFU_EVT_ABORTED, dfu_telemetry_target, DFU_ABORT_ALREADY_STARTED);
#endif
      }
      break;

    case CMD_DATA:
      // our packet length must be a multiple of 4 bytes
      if (packet.LEN % 4 != 0) {
        uart_tx_raw(DFU_NACK);
        state = DFU_STATE_ABORT;
#ifdef RTOS_TELEMETRY
        telemetry_report_dfu_event(DFU_EVT_ABORTED, dfu_telemetry_target, DFU_ABORT_BAD_DATA_LEN);
#endif
        break;
      }
      if (state == DFU_STATE_RECIEVE_DATA) {
        uint32_t base_sector = dfu_base_sector;

        if (current_sector_counter + packet.LEN >= SECTOR_SIZE) {
          uint32_t diff = current_sector_counter + packet.LEN - SECTOR_SIZE;

          for (uint32_t i = 0; i < packet.LEN - diff; i++) {
            current_sector[current_sector_counter + i] = packet.DATA[i];
          }

          emmc_write_blocks(base_sector + sectors_written, current_sector, 1U);

          for (uint32_t i = 0; i < diff; i++) {
            current_sector[i] = packet.DATA[packet.LEN - diff + i];
          }

          sectors_written++;
          unwritten_sector = (diff != 0);
          current_sector_counter = diff;
        }
        else {
          if (!unwritten_sector) {
            unwritten_sector = true;
          }

          for (uint32_t i = 0; i < packet.LEN; i++) {
            current_sector[current_sector_counter + i] = packet.DATA[i];
          }

          current_sector_counter += packet.LEN;
        }

        uint32_t to_hash = packet.LEN;
        if (bytes_hashed + to_hash > img_length) {
          to_hash = (img_length > bytes_hashed) ? img_length - bytes_hashed : 0;
        }
        if (to_hash > 0) {
          crc32_update(&crc_ctx, packet.DATA, to_hash);
          bytes_hashed += to_hash;
        }

#ifdef RTOS_TELEMETRY
        // Throttled to ~1%-of-img_length steps (~100 packets/transfer
        // regardless of image size) — DFU is single-threaded and ACK-gated,
        // so an event per 256-byte CMD_DATA chunk (up to ~32k for an 8MB app)
        // would add that many blocking UART5 writes onto the flashing hot
        // path. See md/client/device/boot_init_tracking.md.
        if (img_length > 0) {
          uint32_t pct = (bytes_hashed * 100U) / img_length;
          if (pct > dfu_telemetry_last_pct) {
            dfu_telemetry_last_pct = pct;
            telemetry_report_dfu_event(DFU_EVT_DATA_PROGRESS, dfu_telemetry_target, bytes_hashed);
          }
        }
#endif

        uart_tx_raw(DFU_ACK);
      }

      break;

    case CMD_ABORT:
      uart_tx_raw(DFU_NACK);
      state = DFU_STATE_ABORT;
#ifdef RTOS_TELEMETRY
      telemetry_report_dfu_event(DFU_EVT_ABORTED, dfu_telemetry_target, DFU_ABORT_HOST_ABORT);
#endif
      break;

    case CMD_FINISH: {
      uint32_t img_actual_crc = crc32_finish(&crc_ctx);
      uart_printf("DFU CRC | Expected: 0x%08X | Actual: 0x%08X\r\n", img_expected_crc, img_actual_crc);
#ifdef RTOS_TELEMETRY
      telemetry_report_dfu_event(DFU_EVT_CRC_CHECK_RESULT, dfu_telemetry_target,
                                  (img_actual_crc == img_expected_crc) ? 1U : 0U);
#endif
      if (img_actual_crc != img_expected_crc) {
        uart_tx_raw(DFU_NACK);
        state = DFU_STATE_ABORT;
#ifdef RTOS_TELEMETRY
        telemetry_report_dfu_event(DFU_EVT_ABORTED, dfu_telemetry_target, DFU_ABORT_CRC_MISMATCH);
#endif
        break;
      }

      if (unwritten_sector) {
        for (uint32_t i = current_sector_counter; i < SECTOR_SIZE; i++) {
          current_sector[i] = 0;
        }
        emmc_write_blocks(dfu_base_sector + sectors_written, current_sector, 1U);
      }

      if (is_self_update) {
        uart_tx_raw(DFU_ACK);
        uart_print("DFU: bootloader update complete, resetting\r\n");
#ifdef RTOS_TELEMETRY
        // extra=0 — "new active_app_slot" doesn't apply to a bootloader self-update.
        telemetry_report_dfu_event(DFU_EVT_COMMITTED, DFU_TARGET_BOOTLOADER, 0);
#endif
        // This reset is deliberate: don't count it as a failure or re-enter DFU.
        wdt_meta.wdt_reset_count = 0U;
        wdt_meta_write();
        boot_flags.dfu_requested = 0U;
        uart_deinit();
        watchdog_trigger_reset();
        // never reached
      }

      // App update landed in the inactive slot. The in-flight CRC only proves
      // the transfer was intact, not that the bytes actually committed to eMMC
      // - so validate by reading the slot back before flipping to it.
      uint32_t new_slot = APP_SLOT_OTHER(wdt_meta.active_app_slot);
      bool app_valid = (boot_validate_app(APP_SLOT_TO_SECTOR(new_slot)) == E_OK);
#ifdef RTOS_TELEMETRY
      telemetry_report_dfu_event(DFU_EVT_READBACK_VALIDATE, DFU_TARGET_APP, app_valid ? 1U : 0U);
#endif
      if (!app_valid) {
        uart_print("DFU: new slot failed read-back validation, not committing\r\n");
        uart_tx_raw(DFU_NACK);
        state = DFU_STATE_ABORT;   // active slot untouched - nothing to roll back
#ifdef RTOS_TELEMETRY
        telemetry_report_dfu_event(DFU_EVT_ABORTED, DFU_TARGET_APP, DFU_ABORT_READBACK_FAILED);
#endif
        break;
      }

      // Read back from eMMC rather than trusting the in-flight stream.
      bool marker_ok = boot_app_has_marker(APP_SLOT_TO_SECTOR(new_slot));
#ifdef RTOS_TELEMETRY
      telemetry_report_dfu_event(DFU_EVT_MARKER_CHECK, DFU_TARGET_APP, marker_ok ? 1U : 0U);
#endif
      if (!marker_ok) {
        uart_print("DFU: image missing DFU-support marker, refusing to commit\r\n");
        uart_tx_raw(DFU_NACK);
        state = DFU_STATE_ABORT;   // active slot untouched — nothing to roll back
#ifdef RTOS_TELEMETRY
        telemetry_report_dfu_event(DFU_EVT_ABORTED, DFU_TARGET_APP, DFU_ABORT_MARKER_MISSING);
#endif
        break;
      }

      // Commit: make the new slot active but mark it on-trial. The app must call
      // wdt_meta_confirm_slot() once healthy, or the bootloader rolls back.
      wdt_meta.active_app_slot = new_slot;
      wdt_meta.app_slot_trial = 1U;
      wdt_meta.trial_boot_count = 0U;
      wdt_meta_write();
      boot_flags.fw_crc_ok = 1U;

      uart_tx_raw(DFU_ACK);
      uart_printf("DFU: slot %s written & validated, now active (trial)\r\n",
                  APP_SLOT_LETTER(new_slot));
#ifdef RTOS_TELEMETRY
      telemetry_report_dfu_event(DFU_EVT_COMMITTED, DFU_TARGET_APP, (new_slot == APP_SLOT_B) ? 1U : 0U);
#endif

      state = DFU_STATE_DONE;
      break;
    }

    case CMD_GET_STATUS:
      // send status
      break;

    case CMD_RECOVER:
      // recovery routine
      break;
    }
  }

  if (state == DFU_STATE_DONE) {
    return E_OK;
  }

  // Aborted while writing the inactive slot — active slot never changed.
  return E_ABORTED;
}
