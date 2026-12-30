#include "internal.h"

/* The pinned Newlib layout lacks a separate guard-size field. An initialised
 * object stores size + 1 in its integer validity tag, reserving zero for an
 * uninitialised or destroyed object. Copies remain self-contained. */
static bool valid(const pthread_attr_t *attr)
{
    return attr && attr->is_initialized > 0;
}

int pthread_attr_init(pthread_attr_t *attr)
{
    if (!attr)
    {
        return EINVAL;
    }

    *attr = (pthread_attr_t){
        .is_initialized = NANOS_THREAD_PAGE_SIZE + 1,
        .stacksize = NANOS_THREAD_STACK_DEFAULT,
        .contentionscope = PTHREAD_SCOPE_SYSTEM,
        .inheritsched = PTHREAD_INHERIT_SCHED,
        .schedpolicy = SCHED_OTHER,
        .detachstate = PTHREAD_CREATE_JOINABLE,
    };
    return 0;
}

int pthread_attr_destroy(pthread_attr_t *attr)
{
    if (!valid(attr))
    {
        return EINVAL;
    }

    attr->is_initialized = 0;
    return 0;
}

int pthread_attr_getguardsize(const pthread_attr_t *attr, size_t *size)
{
    if (!valid(attr) || !size)
    {
        return EINVAL;
    }

    *size = attr->is_initialized - 1;
    return 0;
}

int pthread_attr_setguardsize(pthread_attr_t *attr, size_t size)
{
    if (!valid(attr) || size >= INT_MAX)
    {
        return EINVAL;
    }

    attr->is_initialized = (int)size + 1;
    return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t *attr, size_t *size)
{
    if (!valid(attr) || !size)
    {
        return EINVAL;
    }

    *size = attr->stacksize;
    return 0;
}

int pthread_attr_getstackaddr(const pthread_attr_t *attr, void **address)
{
    if (!valid(attr) || !address)
    {
        return EINVAL;
    }

    *address = attr->stackaddr;
    return 0;
}

int pthread_attr_getstack(const pthread_attr_t *attr, void **address, size_t *size)
{
    if (!size)
    {
        return EINVAL;
    }

    int error = pthread_attr_getstackaddr(attr, address);
    return error ? error : pthread_attr_getstacksize(attr, size);
}

static bool stack_valid(void *address, size_t size)
{
    return size >= PTHREAD_STACK_MIN && size <= INT_MAX && !((uintptr_t)address & 15u) && size <= UINTPTR_MAX - (uintptr_t)address;
}

int pthread_attr_setstack(pthread_attr_t *attr, void *address, size_t size)
{
    if (!valid(attr) || !address || !stack_valid(address, size))
    {
        return EINVAL;
    }

    attr->stackaddr = address;
    attr->stacksize = size;
    return 0;
}

int pthread_attr_setstackaddr(pthread_attr_t *attr, void *address)
{
    return valid(attr) ? pthread_attr_setstack(attr, address, attr->stacksize) : EINVAL;
}

int pthread_attr_setstacksize(pthread_attr_t *attr, size_t size)
{
    if (!valid(attr) || !stack_valid(attr->stackaddr, size))
    {
        return EINVAL;
    }

    attr->stacksize = size;
    return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t *attr, int *state)
{
    if (!valid(attr) || !state)
    {
        return EINVAL;
    }

    *state = attr->detachstate;
    return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t *attr, int state)
{
    if (!valid(attr) || (state != PTHREAD_CREATE_JOINABLE && state != PTHREAD_CREATE_DETACHED))
    {
        return EINVAL;
    }

    attr->detachstate = state;
    return 0;
}

int pthread_attr_getscope(const pthread_attr_t *attr, int *scope)
{
    if (!valid(attr) || !scope)
    {
        return EINVAL;
    }

    *scope = attr->contentionscope;
    return 0;
}

int pthread_attr_setscope(pthread_attr_t *attr, int scope)
{
    if (!valid(attr) || (scope != PTHREAD_SCOPE_SYSTEM && scope != PTHREAD_SCOPE_PROCESS))
    {
        return EINVAL;
    }

    return scope == PTHREAD_SCOPE_SYSTEM ? 0 : ENOTSUP;
}

int pthread_attr_getinheritsched(const pthread_attr_t *attr, int *mode)
{
    if (!valid(attr) || !mode)
    {
        return EINVAL;
    }

    *mode = attr->inheritsched;
    return 0;
}

int pthread_attr_setinheritsched(pthread_attr_t *attr, int mode)
{
    if (!valid(attr) || (mode != PTHREAD_INHERIT_SCHED && mode != PTHREAD_EXPLICIT_SCHED))
    {
        return EINVAL;
    }

    attr->inheritsched = mode;
    return 0;
}

int pthread_attr_getschedpolicy(const pthread_attr_t *attr, int *policy)
{
    if (!valid(attr) || !policy)
    {
        return EINVAL;
    }

    *policy = attr->schedpolicy;
    return 0;
}

int pthread_attr_setschedpolicy(pthread_attr_t *attr, int policy)
{
    if (!valid(attr) || (policy != SCHED_OTHER && policy != SCHED_RR && policy != SCHED_FIFO))
    {
        return EINVAL;
    }

    return policy == SCHED_OTHER ? 0 : ENOTSUP;
}

int pthread_attr_getschedparam(const pthread_attr_t *attr, struct sched_param *param)
{
    if (!valid(attr) || !param)
    {
        return EINVAL;
    }

    *param = attr->schedparam;
    return 0;
}

int pthread_attr_setschedparam(pthread_attr_t *attr, const struct sched_param *param)
{
    if (!valid(attr) || !param)
    {
        return EINVAL;
    }

    return param->sched_priority == 0 ? 0 : ENOTSUP;
}

int pthread_getschedparam(pthread_t thread, int *policy, struct sched_param *param)
{
    (void)thread;
    (void)policy;
    (void)param;
    return ENOTSUP;
}

int pthread_setschedparam(pthread_t thread, int policy, const struct sched_param *param)
{
    (void)thread;
    (void)policy;
    (void)param;
    return ENOTSUP;
}

int pthread_setschedprio(pthread_t thread, int priority)
{
    (void)thread;
    (void)priority;
    return ENOTSUP;
}

int pthread_getcpuclockid(pthread_t thread, clockid_t *clock)
{
    (void)thread;
    (void)clock;
    return ENOTSUP;
}

static int concurrency_hint;

int pthread_setconcurrency(int level)
{
    if (level < 0)
    {
        return EINVAL;
    }

    __atomic_store_n(&concurrency_hint, level, __ATOMIC_RELAXED);
    return 0;
}

int pthread_getconcurrency(void)
{
    return __atomic_load_n(&concurrency_hint, __ATOMIC_RELAXED);
}

/* These four attribute types all expose is_initialized and process_shared.
 * The kernel keys waits by address space, so a shared object cannot work. */
#define DEFINE_SYNC_ATTRIBUTES(name, ...) \
    int pthread_##name##attr_init(pthread_##name##attr_t *attr) \
    { \
        if (!attr) \
        { \
            return EINVAL; \
        } \
        *attr = (pthread_##name##attr_t){.is_initialized = 1, .process_shared = PTHREAD_PROCESS_PRIVATE, __VA_ARGS__}; \
        return 0; \
    } \
    int pthread_##name##attr_destroy(pthread_##name##attr_t *attr) \
    { \
        if (!attr || !attr->is_initialized) \
        { \
            return EINVAL; \
        } \
        attr->is_initialized = 0; \
        return 0; \
    } \
    int pthread_##name##attr_setpshared(pthread_##name##attr_t *attr, int shared) \
    { \
        if (!attr || !attr->is_initialized || (shared != PTHREAD_PROCESS_PRIVATE && shared != PTHREAD_PROCESS_SHARED)) \
        { \
            return EINVAL; \
        } \
        return shared == PTHREAD_PROCESS_PRIVATE ? 0 : ENOTSUP; \
    } \
    int pthread_##name##attr_getpshared(const pthread_##name##attr_t *attr, int *shared) \
    { \
        if (!attr || !attr->is_initialized || !shared) \
        { \
            return EINVAL; \
        } \
        *shared = attr->process_shared; \
        return 0; \
    }

DEFINE_SYNC_ATTRIBUTES(mutex, .type = PTHREAD_MUTEX_DEFAULT)
DEFINE_SYNC_ATTRIBUTES(cond, .clock = CLOCK_REALTIME)
DEFINE_SYNC_ATTRIBUTES(rwlock)
DEFINE_SYNC_ATTRIBUTES(barrier)

int pthread_mutexattr_gettype(const pthread_mutexattr_t *attr, int *type)
{
    if (!attr || !attr->is_initialized || !type)
    {
        return EINVAL;
    }

    *type = attr->type;
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t *attr, int type)
{
    if (!attr || !attr->is_initialized ||
        (type != PTHREAD_MUTEX_NORMAL && type != PTHREAD_MUTEX_RECURSIVE && type != PTHREAD_MUTEX_ERRORCHECK && type != PTHREAD_MUTEX_DEFAULT))
    {
        return EINVAL;
    }

    attr->type = type;
    return 0;
}

int pthread_condattr_getclock(const pthread_condattr_t *attr, clockid_t *clock)
{
    if (!attr || !attr->is_initialized || !clock)
    {
        return EINVAL;
    }

    *clock = attr->clock;
    return 0;
}

int pthread_condattr_setclock(pthread_condattr_t *attr, clockid_t clock)
{
    if (!attr || !attr->is_initialized || (clock != CLOCK_MONOTONIC && clock != CLOCK_REALTIME))
    {
        return EINVAL;
    }

    attr->clock = clock;
    return 0;
}
