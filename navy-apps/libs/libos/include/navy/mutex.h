#ifndef NAVY_MUTEX_H
#define NAVY_MUTEX_H

#include <pthread.h>
#include <stdint.h>

/* The runtime also uses this core before malloc and Newlib are ready.
 * State 0 is free, 1 is held and 2 means a waiter may be asleep. */
typedef struct
{
    uint32_t state;
    pthread_t owner;
    unsigned depth;
} NavyLock;

/* A zero-initialised, process-private recursive mutex. Keep its address
 * stable and exclude new callers before checking whether it can be freed.
 * The fields are private to libos. No pthread table slot is required. */
typedef struct
{
    NavyLock lock;
    unsigned users;
} NavyMutex;

#ifdef __cplusplus
extern "C"
{
#endif

    /* Operations return zero on success or an error number on failure.
     * Only the owner may unlock. Destroy checks for outstanding users
     * and returns EBUSY while any remain. The caller owns the storage. */
    int navy_mutex_lock(NavyMutex *mutex);
    int navy_mutex_unlock(NavyMutex *mutex);
    int navy_mutex_destroy(NavyMutex *mutex);

#ifdef __cplusplus
}
#endif

#endif
