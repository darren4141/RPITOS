#ifndef SPINLOCK_H
#define SPINLOCK_H

#include <assert.h>

// Counts instead of locking, so a path that forgets to unlock fails the tests.
typedef struct {
  int held;
} Spinlock;

static inline void spinlock_acquire(Spinlock *lock)
{
  assert(lock->held == 0);
  lock->held = 1;
}

static inline void spinlock_release(Spinlock *lock)
{
  assert(lock->held == 1);
  lock->held = 0;
}

#endif
