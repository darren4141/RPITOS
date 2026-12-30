#ifndef INTERRUPTS_H
#define INTERRUPTS_H

#include <stdint.h>

static inline uint32_t enter_critical(void)
{
  return 0U;
}

static inline void exit_critical(uint32_t saved)
{
  (void)saved;
}

#endif
