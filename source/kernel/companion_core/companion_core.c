#include "companion_core.h"

#include <stddef.h>

#include "arch.h"
#include "gic.h"
#include "memory_map.h"
#include "telemetry.h"

// Fixed physical address used by core 0 to signal companion cores
static volatile uintptr_t *const g_core_mailbox =
  (volatile uintptr_t *)CORE_MAILBOX_ADDR;

// Bit N set = core N released and not yet reset. Single-writer (core 0)
static volatile uint32_t g_core_alive_mask = 0;

// Set by companion_core_init(); NULL means not-yet-initialized.
static CompanionCoreContext *s_context = NULL;

// Dedicated per-core park stack
#define COMPANION_CORE_PARK_STACK_WORDS 2048
uint32_t g_companion_core_park_stack[COMPANION_CORE_MAX_CORES][COMPANION_CORE_PARK_STACK_WORDS]
__attribute__((aligned(8)));

uint32_t companion_core_id(void)
{
  return arch_core_id();
}

StatusCode companion_core_start(uint32_t core_id, void (*entry)(void))
{
  if ((core_id == 0U) || (core_id >= COMPANION_CORE_MAX_CORES)) {
    return E_INVALID_ARGS;
  }

  // Publish the entry, then wake the parked core. D-cache is off on every core,
  // so the store reaches RAM directly; dsb orders it before the sev wakeup.
  arch_dmb();   // the core must see everything written so far once it sees the entry
  g_core_mailbox[core_id] = (uintptr_t)entry;
  arch_dsb();
  arch_sev();
  g_core_alive_mask |= (1U << core_id);
  if (s_context != NULL) {
    s_context->expected_mask |= (1U << core_id);
  }
#ifdef RTOS_TELEMETRY
  telemetry_report_boot_milestone(BOOT_MS_CORE_RELEASED, BOOT_STAGE_APP, core_id);
#endif
  return E_OK;
}

StatusCode companion_core_init(CompanionCoreContext *context)
{
  if (context == NULL) {
    return E_INVALID_ARGS;
  }

  context->expected_mask = (1U << 0);   // core 0 — the only caller of this function
  for (uint32_t i = 0U; i < COMPANION_CORE_MAX_CORES; i++) {
    context->core_kicked[i] = 0U;
  }

  s_context = context;
  return E_OK;
}

void companion_core_reset_active(void)
{
  for (uint32_t core_id = 1U; core_id < COMPANION_CORE_MAX_CORES; core_id++) {
    if (g_core_alive_mask & (1U << core_id)) {
      gic_send_park_signal(core_id);
    }
  }
  g_core_alive_mask = 0;
}
