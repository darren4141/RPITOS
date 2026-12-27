#include "stdint.h"
#include <stdbool.h>

#include "arch.h"
#include "boot.h"
#include "boot_flags.h"
#include "dfu_receive.h"
#include "dfu_trigger.h"
#include "emmc.h"
#include "jtag.h"
#include "status.h"
#include "telemetry.h"
#include "uart.h"
#include "watchdog.h"

#define NUM_RETRIES        10U

// dfu_flash.py sends the trigger every 100 ms, so this allows several tries.
#define RECOVERY_WINDOW_MS 500U

// An app that hangs before arming its own watchdog resets after this long.
#define APP_START_TIMEOUT_S 15U

// ARCH_BITS (32 or 64) comes from arch.mk by way of the Makefile.
#define TO_STRING_(x)  #x
#define TO_STRING(x)   TO_STRING_(x)

// DAP access control register
#define DEBUG_ROM_BASE 0xFF800000
#define DAP_BASE       0xFF820000


// Printed when waiting for an update.
static const char *s_update_reason = "requested by app";
static StatusCode s_active_check = E_CORRUPTED;

static void bootloader_init();
static StatusCode bootloader_execute();

static UartConfig uart_config = {
  .tx_pin = 14,
  .rx_pin = 15,
  .alt_func = GPIO_FUNC_ALT0,
  .baudrate = UART_BAUDRATE_115200,
  .mode = UART_MODE_BLOCKING,
};

#ifdef RTOS_TELEMETRY
static UartConfig telemetry_uart_config = {
  .tx_pin = 12,
  .rx_pin = UART_PIN_NONE,
  .alt_func = GPIO_FUNC_ALT4,
  .baudrate = UART_BAUDRATE_921600,
  .mode = UART_MODE_BLOCKING,
};
#endif

// Runs on every boot, so a board with a broken app can still be updated.
static void bootloader_recovery_window(void)
{
  if (boot_flags.dfu_requested == DFU_REQUEST) {
    return;
  }

  uart_printf("boot: listening %u ms for an update\r\n", RECOVERY_WINDOW_MS);
  dfu_trigger_reset();

  uint64_t ticks = (uint64_t)arch_counter_freq() * RECOVERY_WINDOW_MS / 1000U;
  uint64_t start = arch_counter_read();
  while (arch_counter_read() - start < ticks) {
    uint8_t byte;
    if ((uart_rx_nonblocking(&byte) == E_OK) && dfu_trigger_feed(byte)) {
      s_update_reason = "requested at startup";
      boot_flags.dfu_requested = DFU_REQUEST;
      return;
    }
  }
}

static const char *policy_text(uint32_t policy)
{
  switch (policy) {
  case WATCHDOG_RESET_POLICY_FORCE_UPDATE: return "force update";
  case WATCHDOG_RESET_POLICY_ROLLBACK:     return "roll back";
  default:                                 return "do nothing";
  }
}

static void bootloader_init()
{
  StatusCode status;
  watchdog_disable();   // still running if a 32-bit app jumped here
  uart_init(&uart_config);
  uart_print("\r\nboot: rpitos bootloader, " TO_STRING(ARCH_BITS) "-bit, build " BUILD_ID "\r\n");

#ifdef RTOS_TELEMETRY
  uart_channel_init(UART_CHANNEL_TELEMETRY, &telemetry_uart_config);
  telemetry_report_boot_stage_enter(BOOT_STAGE_BOOTLOADER);
#endif

  jtag_gpio_init();
#ifdef RTOS_TELEMETRY
  telemetry_report_boot_milestone(BOOT_MS_JTAG_INIT_DONE, BOOT_STAGE_BOOTLOADER, 0);
#endif

  boot_flags_init();

  status = emmc_init();
  if (status != E_OK) {
    uart_printf("boot: emmc init failed (%s)\r\n", status_name(status));
#ifdef RTOS_TELEMETRY
    telemetry_report_boot_milestone(BOOT_MS_EMMC_INIT_FAILED, BOOT_STAGE_BOOTLOADER, 0);
#endif
  }
  else {
#ifdef RTOS_TELEMETRY
    telemetry_report_boot_milestone(BOOT_MS_EMMC_INIT_DONE, BOOT_STAGE_BOOTLOADER, 0);
#endif
  }

  STATUS_OK_OR_WARN(boot_init());
#ifdef RTOS_TELEMETRY
  telemetry_report_boot_milestone(BOOT_MS_BOOT_MODULE_INIT_DONE, BOOT_STAGE_BOOTLOADER, 0);
#endif
  STATUS_OK_OR_WARN(dfu_init());
#ifdef RTOS_TELEMETRY
  telemetry_report_boot_milestone(BOOT_MS_DFU_MODULE_INIT_DONE, BOOT_STAGE_BOOTLOADER, 0);
#endif

  STATUS_OK_OR_WARN(wdt_meta_read());
#ifdef RTOS_TELEMETRY
  // Snapshot as read from eMMC, before this boot's trial/tolerance logic
  // below may mutate it — see md/client/device/boot_init_tracking.md.
  telemetry_report_boot_info_slot_state((wdt_meta.active_app_slot == APP_SLOT_B) ? 1U : 0U,
                                         (uint8_t)wdt_meta.app_slot_trial, wdt_meta.trial_boot_count,
                                         wdt_meta.wdt_reset_count, wdt_meta.wdt_reset_tolerance,
                                         (uint8_t)wdt_meta.wdt_reset_policy, (uint8_t)wdt_meta.wdt_reset_reason);
#endif

  if (wdt_meta.wdt_reset_reason == (uint32_t)WATCHDOG_RESET_REASON_DFU_REQUEST) {
    wdt_meta.wdt_reset_reason = (uint32_t)WATCHDOG_RESET_REASON_NONE;
    boot_flags.dfu_requested = DFU_REQUEST;
  }

  // Revalidate the active slot on a cold boot; a rollback below also forces it.
  bool revalidate = (boot_flags.reset_reason == RESET_REASON_COLD);

  // ── A/B trial resolution: judge the slot the *previous* boot left on trial ──
  // A healthy app confirms (clears the trial flag) on its first boot, so the
  // counter only climbs for an app that never reaches a good state.
  if (wdt_meta.app_slot_trial) {
    wdt_meta.trial_boot_count++;
    if (wdt_meta.trial_boot_count >= APP_SLOT_TRIAL_MAX_ATTEMPTS) {
      uint32_t prev = APP_SLOT_OTHER(wdt_meta.active_app_slot);
      uart_printf("boot: trial slot %s unconfirmed after %u boots - rolling back to %s\r\n",
                  APP_SLOT_LETTER(wdt_meta.active_app_slot),
                  wdt_meta.trial_boot_count, APP_SLOT_LETTER(prev));
#ifdef RTOS_TELEMETRY
      telemetry_report_boot_milestone(BOOT_MS_TRIAL_ROLLBACK, BOOT_STAGE_BOOTLOADER, 0);
#endif
      wdt_meta.active_app_slot = prev;
      wdt_meta.app_slot_trial = 0U;
      wdt_meta.trial_boot_count = 0U;
      revalidate = true;
    }
    else {
      uart_printf("boot: active slot %s on trial, attempt %u/%u\r\n",
                  APP_SLOT_LETTER(wdt_meta.active_app_slot),
                  wdt_meta.trial_boot_count, APP_SLOT_TRIAL_MAX_ATTEMPTS);
    }
  }

  wdt_meta.wdt_reset_count++;
  uart_printf("boot: active slot %s, boot %u since last healthy app ",
              APP_SLOT_LETTER(wdt_meta.active_app_slot), wdt_meta.wdt_reset_count);
  if (wdt_meta.wdt_reset_tolerance >= 0) {
    uart_printf("(limit %d, then %s)\r\n", wdt_meta.wdt_reset_tolerance,
                policy_text(wdt_meta.wdt_reset_policy));
  }
  else {
    uart_print("(no limit)\r\n");
  }

  // ── Reset-tolerance policy (independent of the automatic A/B trial above) ──
  if ((wdt_meta.wdt_reset_tolerance >= 0)
      && ((int32_t)wdt_meta.wdt_reset_count > wdt_meta.wdt_reset_tolerance)) {
    if (wdt_meta.wdt_reset_policy == (uint32_t)WATCHDOG_RESET_POLICY_FORCE_UPDATE) {
      uart_print("boot: limit exceeded, forcing an update\r\n");
      s_update_reason = "too many failed boots";
#ifdef RTOS_TELEMETRY
      telemetry_report_boot_milestone(BOOT_MS_TOLERANCE_EXCEEDED_FORCE_DFU, BOOT_STAGE_BOOTLOADER, 0);
#endif
      wdt_meta.wdt_reset_count = 0U;
      boot_flags.dfu_requested = DFU_REQUEST;
      boot_flags.reset_reason = RESET_REASON_SOFTWARE;
    }
    else if (wdt_meta.wdt_reset_policy == (uint32_t)WATCHDOG_RESET_POLICY_ROLLBACK) {
      uint32_t prev = APP_SLOT_OTHER(wdt_meta.active_app_slot);
      uart_printf("boot: limit exceeded, rolling back to slot %s\r\n",
                  APP_SLOT_LETTER(prev));
#ifdef RTOS_TELEMETRY
      telemetry_report_boot_milestone(BOOT_MS_TOLERANCE_EXCEEDED_ROLLBACK, BOOT_STAGE_BOOTLOADER, 0);
#endif
      wdt_meta.active_app_slot = prev;
      wdt_meta.app_slot_trial = 0U;
      wdt_meta.trial_boot_count = 0U;
      wdt_meta.wdt_reset_count = 0U;
      revalidate = true;
    }
  }

  if (revalidate) {
    s_active_check = boot_check_slot(wdt_meta.active_app_slot, true);
    boot_flags.fw_crc_ok = (s_active_check == E_OK) ? 1U : 0U;
    boot_check_slot(APP_SLOT_OTHER(wdt_meta.active_app_slot), false);   // for information only
  }
  else {
    uart_print("boot: warm restart, slots not rechecked\r\n");
  }

  STATUS_OK_OR_WARN(wdt_meta_write());
#ifdef RTOS_TELEMETRY
  // dfu_requested is DFU_REQUEST (a 32-bit magic) or 0, not already a bool — normalize.
  telemetry_report_boot_info_boot_flags((uint8_t)boot_flags.reset_reason,
                                         (boot_flags.dfu_requested == DFU_REQUEST) ? 1U : 0U,
                                         (uint8_t)boot_flags.fw_crc_ok);
#endif
}

static void start_app(void)
{
  watchdog_arm(APP_START_TIMEOUT_S);
  boot_jump_to_app();
}

static StatusCode bootloader_execute()
{
  StatusCode ret;
  bool did_dfu = false;

  if (boot_flags.dfu_requested == DFU_REQUEST) {
    uart_printf("boot: waiting for an update over UART: %s\r\n", s_update_reason);
    if (dfu_receive() != E_OK) {
      return E_ABORTED;   // failed: active slot unchanged
    }
    did_dfu = true;
  }
  else if (!boot_flags.fw_crc_ok) {
    uart_printf("boot: waiting for an update over UART: no app to run, slot %s: %s\r\n",
                APP_SLOT_LETTER(wdt_meta.active_app_slot), boot_check_text(s_active_check));
    if (dfu_receive() != E_OK) {
      return E_ABORTED;
    }
    did_dfu = true;
  }

  // On success dfu_receive() read-back-validated the new image and flipped the
  // active slot to it (now on trial), so just boot whatever slot is active.
  if (did_dfu) {
    boot_flags.dfu_requested = 0U;   // or the next warm reset would enter DFU again
    wdt_meta.wdt_reset_count = 0U;
    STATUS_OK_OR_WARN(wdt_meta_write());
  }

  ret = boot_load_app(APP_SLOT_TO_SECTOR(wdt_meta.active_app_slot));
  if (ret != E_OK) {
    return ret;
  }
  start_app();
  return E_OK;
}

void kmain(void)
{
  bootloader_init();
  bootloader_recovery_window();

  for (uint32_t retries = NUM_RETRIES; retries > 0; retries--) {
    StatusCode ret = bootloader_execute();
    uart_printf("boot: attempt failed (%s), %u retries left\r\n", status_name(ret), retries - 1);
  }

  uart_print("boot: all retries exhausted, entering DFU recovery loop\r\n");
#ifdef RTOS_TELEMETRY
  telemetry_report_boot_milestone(BOOT_MS_ALL_RETRIES_EXHAUSTED, BOOT_STAGE_BOOTLOADER, 0);
#endif
  while (1) {
    if (dfu_receive() == E_OK) {
      // dfu_receive() validated the image and flipped the active slot to it.
      wdt_meta.wdt_reset_count = 0U;
      STATUS_OK_OR_WARN(wdt_meta_write());
      if (boot_load_app(APP_SLOT_TO_SECTOR(wdt_meta.active_app_slot)) == E_OK) {
        start_app();
      }
    }
    uart_print("boot: DFU recovery failed, retrying\r\n");
  }
}
