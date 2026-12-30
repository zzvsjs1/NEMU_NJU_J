#include "internal.h"

#include <reent.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/lock.h>
#include <time.h>
#include <unistd.h>

extern void __sinit(struct _reent *);

/* The loader copies this template before any constructor or user entry. The
 * _REENT_GLOBAL_STDIO_STREAMS configuration points every copy at __sf[]. */
static _Thread_local struct _reent local_reent = _REENT_INIT(local_reent);

struct _reent *__getreent(void)
{
    return &local_reent;
}

void navy_reclaim_reent(void)
{
    struct _reent *context = _REENT;
#ifndef __NAVY_CXX_RUNTIME__
    /* Navy's older Newlib reclaims the multiprecision free lists but omits
     * the separate cached powers of five used by strtod. The GCC toolchain
     * Newlib already frees this chain in _reclaim_reent. */
    while (_REENT_MP_P5S(context))
    {
        struct _Bigint *power = _REENT_MP_P5S(context);
        _REENT_MP_P5S(context) = power->_next;
        free(power);
    }
#endif
    _reclaim_reent(context);
}

long sysconf(int option)
{
    switch (option)
    {
    case _SC_NPROCESSORS_CONF:
    case _SC_NPROCESSORS_ONLN:
        /* std::thread::hardware_concurrency reports hardware parallelism.
         * Every Nanos-lite kernel thread shares the one emulated CPU. */
        return 1;
    case _SC_CLK_TCK:
        return CLOCKS_PER_SEC;
    case _SC_PAGESIZE:
        return NANOS_THREAD_PAGE_SIZE;
    case _SC_THREAD_STACK_MIN:
        return PTHREAD_STACK_MIN;
    case _SC_THREAD_KEYS_MAX:
        return PTHREAD_KEYS_MAX;
    case _SC_THREAD_DESTRUCTOR_ITERATIONS:
        return PTHREAD_DESTRUCTOR_ITERATIONS;
    case _SC_THREAD_THREADS_MAX:
        /* This upper bound is shared across all processes. */
        return NANOS_THREAD_LIMIT;
    case _SC_THREADS:
        return _POSIX_THREADS;
    case _SC_BARRIERS:
        return _POSIX_BARRIERS;
    case _SC_READER_WRITER_LOCKS:
        return _POSIX_READER_WRITER_LOCKS;
    case _SC_MONOTONIC_CLOCK:
        return _POSIX_MONOTONIC_CLOCK;
    case _SC_SPIN_LOCKS:
        return _POSIX_SPIN_LOCKS;
    case _SC_TIMEOUTS:
        return _POSIX_TIMEOUTS;
    case _SC_THREAD_PROCESS_SHARED:
    case _SC_THREAD_PRIORITY_SCHEDULING:
    case _SC_TIMERS:
        return -1;
    default:
        errno = EINVAL;
        return -1;
    }
}

struct __lock
{
    NavyLock lock;

    /* Protected by Newlib's stream table lock. A blocked fflush(NULL)
     * can outlive the FILE occupying its slot. */
    pid_t process;
    unsigned waiters;
    bool retired;
};

/* Static locks, including malloc's own lock, cannot depend on allocation. */
struct __lock __lock___sinit_recursive_mutex;
struct __lock __lock___sfp_recursive_mutex;
struct __lock __lock___atexit_recursive_mutex;
struct __lock __lock___at_quick_exit_mutex;
struct __lock __lock___malloc_recursive_mutex;
struct __lock __lock___env_recursive_mutex;
struct __lock __lock___tz_mutex;
struct __lock __lock___dd_hash_mutex;
struct __lock __lock___arc4random_mutex;

/* Newlib's lock constructor has no error result. A temporary FILE on
 * vfprintf's stack may use this lock, but it must never escape the thread. */
static _Thread_local struct __lock temporary_lock;

enum FlushMode
{
    FLUSH_ALL,
    FLUSH_LINES,
    FLUSH_EXIT
};

static bool lock_stream_table(NavyLock *table, enum FlushMode mode)
{
    /* An input refill may be needed to drain a pipe whose writer holds
     * the stream lock, or even the table lock during a C++ Newlib close.
     * Only an explicit fflush(NULL) can wait for those locks. */
    if (mode != FLUSH_ALL)
    {
        return navy_try_lock(table);
    }

    navy_lock(table);
    return true;
}

static bool lock_for_flush(NavyLock *table, FILE *stream, enum FlushMode mode)
{
    /* Newlib also backs out read-ahead on seekable input. After fork
     * another process can observe the shared file offset. Never wait for
     * a reader here, as it may be blocked on our own pipe output. */
    if (mode != FLUSH_LINES && (stream->_flags & __SRD) && stream->_file >= 0)
    {
        return ftrylockfile(stream) == 0;
    }

    /* Newlib reserves a FILE slot with _flags = 1, without __SWR. A
     * descriptor of -1 is valid for open memory and callback streams. */
    int required = mode == FLUSH_LINES ? __SWR | __SLBF : __SWR;
    while ((stream->_flags & required) == required)
    {
        if (!ftrylockfile(stream))
        {
            return true;
        }

        if (mode != FLUSH_ALL)
        {
            break;
        }

        /* fclose frees the stream lock under the table lock. Pin only
         * the contended lock, ignoring waiters left behind by fork. */
        _LOCK_T lock = stream->_lock;
        pid_t process = getpid();
        if (lock->process != process)
        {
            lock->process = process;
            lock->waiters = 0;
        }

        ++lock->waiters;
        navy_unlock(table);

        /* The two Newlibs take these locks in opposite orders in fclose.
         * Never block on one while holding the other. On wake, retry
         * under the table lock only if this is still the same stream. */
        navy_lock(&lock->lock);
        navy_unlock(&lock->lock);
        navy_lock(table);
        --lock->waiters;
        if (lock->retired)
        {
            if (!lock->waiters)
            {
                free(lock);
            }

            break;
        }
    }

    return false;
}

static int flush_streams(enum FlushMode mode)
{
#ifdef __NAVY_CXX_RUNTIME__
    struct _glue *first = &__sglue;
#else
    struct _glue *first = &_GLOBAL_REENT->__sglue;
#endif

    /* Only the list is process-wide. Passing the global reent to a public
     * flush would send write errors there and restore the caller's errno. */
    struct _reent *context = mode == FLUSH_EXIT ? _GLOBAL_REENT : _REENT;
    if (mode != FLUSH_EXIT && !context->__cleanup)
    {
        /* Complete lazy stdio initialisation before taking any FILE lock.
         * The native Newlib initialisers may acquire their own locks. */
        __sinit(context);
    }

    int error = 0;
    NavyLock *table = &__lock___sfp_recursive_mutex.lock;
    if (!lock_stream_table(table, mode))
    {
        return 0;
    }

    /* Newlib only appends to this list. Drop the table lock during I/O
     * to let another thread open or close an unrelated file. */
    for (struct _glue *group = first; group; group = group->_next)
    {
        for (int i = 0; i < group->_niobs; ++i)
        {
            FILE *stream = &group->_iobs[i];
            if (!lock_for_flush(table, stream, mode))
            {
                continue;
            }

            navy_unlock(table);
            if (_fflush_r(context, stream) == EOF && !error)
            {
                error = context->_errno ? context->_errno : EIO;
            }

            funlockfile(stream);
            if (!lock_stream_table(table, mode))
            {
                return 0;
            }
        }
    }

    navy_unlock(table);
    if (error)
    {
        context->_errno = error;
        return EOF;
    }

    return 0;
}

int __wrap_fflush(FILE *stream)
{
    return stream ? _fflush_r(_REENT, stream) : flush_streams(FLUSH_ALL);
}

/* Newlib also flushes line-buffered outputs before an unbuffered or
 * line-buffered read. Its unlocked walk can select a FILE while fclose
 * is retiring the lock. Route just that implicit walk through the same
 * protected selection as fflush(NULL). */
#ifdef __NAVY_CXX_RUNTIME__
typedef int (*StreamVisitor)(struct _reent *, FILE *);

extern int __real__fwalk_sglue(struct _reent *, StreamVisitor, struct _glue *);
extern int _fflush_unlocked_r(struct _reent *, FILE *) __attribute__((weak));

int __wrap__fwalk_sglue(struct _reent *context, StreamVisitor visit, struct _glue *first)
{
    /* This sysroot shares the walker with fcloseall and both fflush
     * variants. Its lock/unlock walks pass a null context. */
    if (context != _GLOBAL_REENT || first != &__sglue || visit == _fclose_r || visit == _fflush_r || visit == _fflush_unlocked_r)
    {
        return __real__fwalk_sglue(context, visit, first);
    }

    return flush_streams(FLUSH_LINES);
}

static void flush_at_exit(void)
{
    flush_streams(FLUSH_EXIT);
}
#else
extern int __real__fwalk(struct _reent *, int (*)(FILE *));

int __wrap__fwalk(struct _reent *context, int (*visit)(FILE *))
{
    /* Only refill walks the global list in the pinned C Newlib.
     * Its lock/unlock walks pass the calling thread's reent. */
    return context == _GLOBAL_REENT ? flush_streams(FLUSH_LINES) : __real__fwalk(context, visit);
}

static void flush_at_exit(struct _reent *context)
{
    (void)context;
    flush_streams(FLUSH_EXIT);
}
#endif

void navy_init_stdio(void)
{
    __sinit(_GLOBAL_REENT);

    /* Standard streams bypass __sfp and outlive the initial thread. */
    for (size_t i = 0; i < sizeof(__sf) / sizeof(__sf[0]); ++i)
    {
        if (__sf[i]._lock == &temporary_lock)
            abort();
    }

    /* Preserve Newlib's callback ordering. Only the final process-wide
     * stream walk changes. The kernel closes descriptors after _exit. */
#ifdef __NAVY_CXX_RUNTIME__
    __stdio_exit_handler = flush_at_exit;
#else
    _GLOBAL_REENT->__cleanup = flush_at_exit;
#endif
}

#ifdef __NAVY_CXX_RUNTIME__
extern void __real___sinit(struct _reent *);

void __wrap___sinit(struct _reent *context)
{
    /* After startup the C++ Newlib's __sinit only installs cleanup_stdio
     * in each thread. Taking the stream table lock for this assignment can
     * block a pipe reader behind the writer's fclose on its first fgetc. */
    if (context != &local_reent || !_GLOBAL_REENT->__cleanup)
    {
        __real___sinit(context);
    }
    else if (!context->__cleanup)
    {
        context->__cleanup = _GLOBAL_REENT->__cleanup;
    }
}
#endif

extern FILE *__real___sfp(struct _reent *);

FILE *__wrap___sfp(struct _reent *context)
{
    FILE *stream = __real___sfp(context);
    if (!stream || stream->_lock != &temporary_lock)
        return stream;

    /* This slot is reserved but has no descriptor yet. Return it to the
     * list before reporting ENOMEM. Sharing a fallback lock between pipe
     * ends could stop the writer while the reader waits for data. */
    NavyLock *table = &__lock___sfp_recursive_mutex.lock;
    navy_lock(table);
    stream->_lock = NULL;
    stream->_flags = 0;
    navy_unlock(table);
    context->_errno = ENOMEM;
    return NULL;
}

void __retarget_lock_init(_LOCK_T *lock)
{
    *lock = calloc(1, sizeof(**lock));
    if (!*lock)
    {
        *lock = &temporary_lock;
    }
}

void __retarget_lock_init_recursive(_LOCK_T *lock)
{
    __retarget_lock_init(lock);
}

void __retarget_lock_close(_LOCK_T lock)
{
    if (lock == &temporary_lock)
    {
        return;
    }

    if (lock->waiters && lock->process == getpid())
    {
        lock->retired = true;

        /* fclose drops only its own recursive level. The caller cannot
         * funlockfile a closed FILE, so let pinned flushers finish even
         * when the caller entered fclose holding additional levels. */
        if (__atomic_load_n(&lock->lock.owner, __ATOMIC_RELAXED) == pthread_self())
        {
            lock->lock.depth = 1;
            navy_unlock(&lock->lock);
        }
    }
    else
    {
        free(lock);
    }
}

void __retarget_lock_close_recursive(_LOCK_T lock)
{
    __retarget_lock_close(lock);
}

void __retarget_lock_acquire(_LOCK_T lock)
{
    navy_lock(&lock->lock);
}

void __retarget_lock_acquire_recursive(_LOCK_T lock)
{
    navy_lock(&lock->lock);
}

void __retarget_lock_release(_LOCK_T lock)
{
    navy_unlock(&lock->lock);
}

void __retarget_lock_release_recursive(_LOCK_T lock)
{
    navy_unlock(&lock->lock);
}

int __retarget_lock_try_acquire(_LOCK_T lock)
{
    return navy_try_lock(&lock->lock);
}

int __retarget_lock_try_acquire_recursive(_LOCK_T lock)
{
    return navy_try_lock(&lock->lock);
}

void flockfile(FILE *stream)
{
    __retarget_lock_acquire_recursive(stream->_lock);
}

int ftrylockfile(FILE *stream)
{
    return __retarget_lock_try_acquire_recursive(stream->_lock) ? 0 : EBUSY;
}

void funlockfile(FILE *stream)
{
    __retarget_lock_release_recursive(stream->_lock);
}
