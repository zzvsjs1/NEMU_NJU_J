#ifndef NAVY_PTHREAD_CLOCK_H
#define NAVY_PTHREAD_CLOCK_H

#include <pthread.h>

#ifdef __NAVY_PTHREAD__
/* The pinned Navy Newlib predates POSIX Issue 8. Its newer sibling already
 * declares these entry points in <pthread.h> when GNU extensions are enabled. */
#ifdef __cplusplus
extern "C"
{
#endif

    int pthread_mutex_clocklock(pthread_mutex_t *mutex, clockid_t clock, const struct timespec *absolute);
    int pthread_cond_clockwait(pthread_cond_t *cond, pthread_mutex_t *mutex, clockid_t clock, const struct timespec *absolute);
    int pthread_rwlock_clockrdlock(pthread_rwlock_t *lock, clockid_t clock, const struct timespec *absolute);
    int pthread_rwlock_clockwrlock(pthread_rwlock_t *lock, clockid_t clock, const struct timespec *absolute);

#ifdef __cplusplus
}
#endif
#endif

#endif
