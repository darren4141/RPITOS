#include "reset.h"

#include "arch.h"
#include "emmc.h"
#include "watchdog.h"

void system_hard_reset(void)
{
  watchdog_trigger_reset();
}

// A full reset rather than a jump, so every core and peripheral starts clean.
// RAM may not survive it, so the DFU request goes in the eMMC metadata.
void enter_bootloader(void)
{
  arch_irq_fiq_disable();

  if ((emmc_init() == E_OK) && (wdt_meta_read() == E_OK)) {
    wdt_meta.wdt_reset_reason = WATCHDOG_RESET_REASON_DFU_REQUEST;
    wdt_meta_write();
  }
  system_hard_reset();
}
