#ifndef NAVY_PTHREAD_CLOCK_H
#define NAVY_PTHREAD_CLOCK_H

#include <pthread.h>

#if defined(__NAVY_PTHREAD__) && !__GNU_VISIBLE && __POSIX_VISIBLE < 202405
/* Newlib exposes these in GNU and POSIX Issue 8 modes. Keep the same
 * declarations available to existing callers using the default dialect. */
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
