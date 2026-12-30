#ifndef NAVY_PTHREAD_INTERNAL_H
#define NAVY_PTHREAD_INTERNAL_H

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include "../nanos_thread_abi.h"
#include "../syscall.h"
#include "../syscall_trap.h"

/* Only libos allocates these handles. Changing the table size must not
 * change the kernel ABI or require a new Newlib and libstdc++ sysroot. */
#define NAVY_SYNC_LIMIT 4096

/* The only lock needed before malloc and Newlib are ready. State 0 is free,
 * 1 means held and 2 means that another caller may be sleeping on the word. */
typedef struct
{
    uint32_t state;
    pthread_t owner;
    unsigned depth;
} NavyLock;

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
void navy_reclaim_reent(void);
#ifdef __NAVY_CXX_RUNTIME__
void navy_cxx_thread_exit(void);
#endif

#endif
