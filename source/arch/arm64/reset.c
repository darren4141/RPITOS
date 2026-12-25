#include "reset.h"

#include "arch.h"
#include "watchdog.h"

void system_hard_reset(void)
{
  watchdog_trigger_reset();
}

// There is no 64-bit bootloader to jump to, so restart the board instead.
void enter_bootloader(void)
{
  arch_irq_fiq_disable();
  system_hard_reset();
}
