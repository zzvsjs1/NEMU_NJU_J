#ifndef NAVY_PTHREAD_INTERNAL_H
#define NAVY_PTHREAD_INTERNAL_H

#include <errno.h>
#include <limits.h>
#include <navy/mutex.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include "../nanos_thread_abi.h"
#include "../syscall.h"
#include "../syscall_trap.h"

/* Only libos allocates these handles. Changing the table size must not
 * change the kernel ABI or require a new Newlib and libstdc++ sysroot. */
#define NAVY_SYNC_LIMIT 4096

extern NavyLock navy_runtime_lock;

int navy_wait_word(void *address, uint32_t expected, uint64_t deadline_us, bool cancellable);
void navy_wake_word(void *address, int count);
void navy_lock(NavyLock *lock);
int navy_try_lock(NavyLock *lock);
void navy_unlock(NavyLock *lock);
bool navy_cancel_pending(void);
intptr_t navy_fork(void);
void navy_sync_after_fork(void);
void navy_init_stdio(void);
#ifdef __NAVY_CXX_RUNTIME__
void navy_cxx_thread_exit(void);
#endif

#endif
