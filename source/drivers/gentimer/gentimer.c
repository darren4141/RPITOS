#include "gentimer.h"
#include <stdint.h>

#include "arch.h"

static uint32_t *p_freq;

static void delay(uint32_t count)
{
  while (count--) {
    arch_nop();
  }
}

uint64_t read_cntpct(void)
{
  return arch_counter_read();
}

StatusCode gentimer_init(uint32_t *clk_freq, uint32_t hz)
{
  if (clk_freq == NULL) {
    return E_INVALID_ARGS;
  }

  // Read CNTFRQ as a sanity check but override with the known value.
  p_freq = clk_freq;
  *p_freq = arch_counter_freq();
  *p_freq = 54000000;   // BCM2711: always 54 MHz regardless of CNTFRQ

  arch_timer_set_control(0);   // disable

  uint64_t current = read_cntpct();

  // Write the compare value (CVAL) (1-step ahead)
  uint64_t cval = current + (*p_freq / hz);
  arch_timer_set_compare(cval);
  arch_timer_set_control(0x1);   // enabled, interrupt unmasked

  return E_OK;
}

// Stops the timer from ever asserting its IRQ again. Counterpart to
// gentimer_init() for code that needs to hand off to something that
// doesn't expect this timer running (e.g. enter_bootloader()).
void gentimer_disable(void)
{
  arch_timer_set_control(0);
}
