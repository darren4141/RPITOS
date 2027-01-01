#include "spinlock.h"

#include "arch.h"

void spinlock_init(Spinlock *lock)
{
  for (uint32_t i = 0; i < COMPANION_CORE_MAX_CORES; i++) {
    lock->choosing[i] = 0;
    lock->ticket[i] = 0;
  }
}

void spinlock_acquire(Spinlock *lock)
{
  uint32_t me = companion_core_id();

  // Announce "drawing a ticket" before computing it, so another core reading
  // our ticket mid-computation knows to wait rather than race ahead — the
  // classic Bakery two-step publish.
  lock->choosing[me] = 1;
  arch_dmb();

  uint32_t max_ticket = 0;
  for (uint32_t i = 0; i < COMPANION_CORE_MAX_CORES; i++) {
    uint32_t t = lock->ticket[i];
    if (t > max_ticket) {
      max_ticket = t;
    }
  }
  lock->ticket[me] = max_ticket + 1;
  arch_dmb();
  lock->choosing[me] = 0;
  arch_dmb();

  // Wait for every core that either has a smaller ticket, or tied with a
  // smaller core id (the standard Bakery tie-break) — lexicographic order
  // on (ticket, core_id) decides who goes first.
  for (uint32_t i = 0; i < COMPANION_CORE_MAX_CORES; i++) {
    if (i == me) {
      continue;
    }

    while (lock->choosing[i]) {
      arch_dmb();
    }
    arch_dmb();   // a ticket read before choosing[i] could be out of date

    while (1) {
      uint32_t their_ticket = lock->ticket[i];
      arch_dmb();

      if (their_ticket == 0) {
        break;   // core i isn't competing for the lock
      }
      if (their_ticket > lock->ticket[me]) {
        break;   // our ticket is smaller — we go first
      }
      if ((their_ticket == lock->ticket[me]) && (i > me)) {
        break;   // tie — smaller core id goes first, and that's us
      }
      // otherwise core i has priority — keep waiting on it
    }
  }

  arch_dmb();
}

void spinlock_release(Spinlock *lock)
{
  uint32_t me = companion_core_id();

  arch_dmb();   // critical-section writes visible before we step out of line
  lock->ticket[me] = 0;
  arch_dsb();   // visible to other cores before this function returns
}
