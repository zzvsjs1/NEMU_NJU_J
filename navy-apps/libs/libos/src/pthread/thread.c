#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "internal.h"

#include <malloc.h>
#include <reent.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    void *(*entry)(void *);
    void *argument;
} Start;

typedef struct
{
    void (*destructor)(void *);
    pthread_key_t key;
    bool allocated;
} Key;

typedef struct
{
    pthread_key_t key;
    void *value;
} Value;

static Key keys[PTHREAD_KEYS_MAX];
static _Thread_local Value values[PTHREAD_KEYS_MAX];
static _Thread_local struct _pthread_cleanup_context *cleanup;
static _Thread_local pthread_t tid;

pthread_t pthread_self(void)
{
    // Safe even from __malloc_lock. Newlib's errno path must never be used
    // here. The kernel retains the caller's TID in the child of fork().
    if (tid == 0)
    {
        tid = nanos_trap(SYS_thread_self, 0, 0, 0);
    }

    return tid;
}

int pthread_equal(pthread_t a, pthread_t b)
{
    return a == b;
}

/** @brief Consume the heap-owned start record and route a returning worker through pthread_exit(). */
static void thread_start(void *argument)
{
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    Start start = *(Start *)argument;
    free(argument);
    pthread_exit(start.entry(start.argument));
}

/**
 * @brief Start a worker with independent stack and TLS state in the caller's process.
 * @param[out] thread Receives the new TID on success.
 * @param attr Optional attributes, or NULL for the default stack and join policy.
 * @param entry Worker function invoked by the runtime trampoline.
 * @param argument Value passed to the worker function.
 * @return Zero or a positive pthread error number.
 */
int pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*entry)(void *), void *argument)
{
    pthread_attr_t defaults;
    if (!attr)
    {
        pthread_attr_init(&defaults);
        attr = &defaults;
    }

    size_t guard;
    if (!thread || !entry || pthread_attr_getguardsize(attr, &guard))
    {
        return EINVAL;
    }

    // The caller may leave its stack frame before thread_start runs. On
    // success only the worker owns the record, even if it exits immediately.
    int saved_errno = errno;
    Start *start = malloc(sizeof(*start));
    if (!start)
    {
        errno = saved_errno;
        return EAGAIN;
    }

    *start = (Start){entry, argument};
    const NanosThreadCreate request = {
        .version = NANOS_THREAD_VERSION,
        .size = sizeof(request),
        .entry = (uintptr_t)thread_start,
        .argument = (uintptr_t)start,
        .stack = (uintptr_t)attr->stackaddr,
        .stack_size = attr->stacksize,
        .guard_size = attr->stackaddr ? 0 : guard,
        .flags = attr->detachstate == PTHREAD_CREATE_DETACHED ? NANOS_THREAD_DETACHED : 0,
    };
    __atomic_thread_fence(__ATOMIC_RELEASE);
    intptr_t result = nanos_trap(SYS_thread_create, (intptr_t)&request, sizeof(request), 0);
    if (result < 0)
    {
        free(start);
        errno = saved_errno;
        return result == -ENOMEM ? EAGAIN : (int)-result;
    }

    *thread = result;
    errno = saved_errno;
    return 0;
}

/**
 * @brief Wait at a cancellation point for a worker and acquire its published result.
 * @return Zero on success or a positive pthread error number.
 */
int pthread_join(pthread_t thread, void **result)
{
    int error = -nanos_cancellable_trap(SYS_thread_join, thread, (intptr_t)result, 0);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return error;
}

/** @brief Give up join rights to a worker, allowing its slot to be reclaimed on exit. */
int pthread_detach(pthread_t thread)
{
    return -nanos_trap(SYS_thread_detach, thread, 0, 0);
}

/** @brief Request rescheduling through the same trap as sched_yield(). */
void pthread_yield(void)
{
    nanos_trap(SYS_sched_yield, 0, 0, 0);
}

int pthread_kill(pthread_t thread, int signal)
{
    (void)thread;
    (void)signal;
    return ENOTSUP;
}

int pthread_sigmask(int how, const sigset_t *set, sigset_t *oldset)
{
    (void)how;
    (void)set;
    (void)oldset;
    return ENOTSUP;
}

int pthread_getname_np(pthread_t thread, char *name, size_t size)
{
    (void)thread;
    (void)name;
    (void)size;
    return ENOTSUP;
}

int pthread_setname_np(pthread_t thread, const char *name)
{
    (void)thread;
    (void)name;
    return ENOTSUP;
}

int pthread_key_create(pthread_key_t *key, void (*destructor)(void *))
{
    if (!key)
    {
        return EINVAL;
    }

    navy_lock(&navy_runtime_lock);
    for (unsigned i = 0; i < PTHREAD_KEYS_MAX; ++i)
    {
        Key *slot = &keys[i];
        if (slot->allocated || slot->key > UINT32_MAX - PTHREAD_KEYS_MAX)
        {
            continue;
        }

        // Avoid walking other threads' TLS when a key is deleted. A reused
        // slot has a different generation and cannot see the old value.
        slot->key = slot->key ? slot->key + PTHREAD_KEYS_MAX : i + PTHREAD_KEYS_MAX;
        slot->allocated = true;
        slot->destructor = destructor;
        *key = slot->key;
        navy_unlock(&navy_runtime_lock);
        return 0;
    }

    navy_unlock(&navy_runtime_lock);
    return EAGAIN;
}

static bool key_valid(pthread_key_t key)
{
    const Key *slot = &keys[key % PTHREAD_KEYS_MAX];
    return slot->allocated && slot->key == key;
}

int pthread_key_delete(pthread_key_t key)
{
    navy_lock(&navy_runtime_lock);
    bool valid = key_valid(key);
    if (valid)
    {
        keys[key % PTHREAD_KEYS_MAX].allocated = false;
    }

    navy_unlock(&navy_runtime_lock);
    return valid ? 0 : EINVAL;
}

int pthread_setspecific(pthread_key_t key, const void *value)
{
    navy_lock(&navy_runtime_lock);
    bool valid = key_valid(key);
    if (valid)
    {
        values[key % PTHREAD_KEYS_MAX] = (Value){key, (void *)value};
    }

    navy_unlock(&navy_runtime_lock);
    return valid ? 0 : EINVAL;
}

void *pthread_getspecific(pthread_key_t key)
{
    Value *slot = &values[key % PTHREAD_KEYS_MAX];
    navy_lock(&navy_runtime_lock);
    void *value = key_valid(key) && slot->key == key ? slot->value : NULL;
    navy_unlock(&navy_runtime_lock);
    return value;
}

static void run_destructors(void)
{
    for (unsigned pass = 0; pass < PTHREAD_DESTRUCTOR_ITERATIONS; ++pass)
    {
        bool called = false;
        for (unsigned i = 0; i < PTHREAD_KEYS_MAX; ++i)
        {
            Value slot = values[i];
            if (!slot.value)
            {
                continue;
            }

            values[i].value = NULL;
            navy_lock(&navy_runtime_lock);
            void (*destructor)(void *) = key_valid(slot.key) ? keys[i].destructor : NULL;
            navy_unlock(&navy_runtime_lock);

            // A destructor may repopulate its own key or delete another.
            if (destructor)
            {
                destructor(slot.value);
                called = true;
            }
        }

        if (!called)
        {
            break;
        }
    }
}

void _pthread_cleanup_push(struct _pthread_cleanup_context *context, void (*routine)(void *), void *argument)
{
    *context = (struct _pthread_cleanup_context){._routine = routine, ._arg = argument, ._previous = cleanup};
    cleanup = context;
}

void _pthread_cleanup_pop(struct _pthread_cleanup_context *context, int execute)
{
    cleanup = context->_previous;
    if (execute)
    {
        context->_routine(context->_arg);
    }
}

/**
 * @brief Deferred cancellation is the only supported type, so the GNU defer and
 * restore variants cannot observe a change of type across the handler.
 */
void _pthread_cleanup_push_defer(struct _pthread_cleanup_context *context, void (*routine)(void *), void *argument)
{
    _pthread_cleanup_push(context, routine, argument);
    context->_canceltype = PTHREAD_CANCEL_DEFERRED;
}

void _pthread_cleanup_pop_restore(struct _pthread_cleanup_context *context, int execute)
{
    _pthread_cleanup_pop(context, execute);
}

int pthread_cancel(pthread_t thread)
{
    return -nanos_trap(SYS_thread_cancel, thread, 0, 0);
}

static intptr_t exchange_cancel_state(uint32_t state)
{
    // Newlib brackets even buffered getc calls with this operation. Bind
    // once so raw setters and pthread share one flag without trapping for
    // each character. Only this thread changes its own enable state.
    static _Thread_local volatile uint32_t enabled = UINT32_MAX;
    if (enabled == UINT32_MAX)
    {
        intptr_t result = nanos_trap(SYS_thread_cancel_state, NANOS_CANCEL_BIND, (intptr_t)&enabled, sizeof(enabled));
        if (result == -EBUSY)
        {
            // A raw caller already owns the binding. Keep using its word
            // through the kernel, including when pthread_exit masks cancellation.
            return nanos_trap(SYS_thread_cancel_state, state, 0, 0);
        }

        if (result < 0)
        {
            return result;
        }
    }

    // Pending cancellation is delivered at the next cancellation point.
    uint32_t previous = enabled;
    enabled = state;
    return previous;
}

int pthread_setcancelstate(int state, int *oldstate)
{
    if (state != PTHREAD_CANCEL_ENABLE && state != PTHREAD_CANCEL_DISABLE)
    {
        return EINVAL;
    }

    intptr_t previous = exchange_cancel_state(state == PTHREAD_CANCEL_ENABLE ? NANOS_CANCEL_ENABLE : NANOS_CANCEL_DISABLE);
    if (previous < 0)
    {
        return -previous;
    }

    if (oldstate)
    {
        *oldstate = previous == NANOS_CANCEL_ENABLE ? PTHREAD_CANCEL_ENABLE : PTHREAD_CANCEL_DISABLE;
    }

    return 0;
}

int pthread_setcanceltype(int type, int *oldtype)
{
    if (type != PTHREAD_CANCEL_DEFERRED)
    {
        return type == PTHREAD_CANCEL_ASYNCHRONOUS ? ENOTSUP : EINVAL;
    }

    if (oldtype)
    {
        *oldtype = PTHREAD_CANCEL_DEFERRED;
    }

    return 0;
}

bool navy_cancel_pending(void)
{
    return nanos_trap(SYS_thread_cancel_state, NANOS_CANCEL_PENDING, 0, 0) == 1;
}

void pthread_testcancel(void)
{
    if (navy_cancel_pending())
    {
        pthread_exit(PTHREAD_CANCELED);
    }
}

void pthread_exit(void *result)
{
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
    while (cleanup)
    {
        _pthread_cleanup_pop(cleanup, 1);
    }

#ifdef __NAVY_CXX_RUNTIME__
    // libstdc++ implements notify_all_at_thread_exit with a pthread key.
    // C++ thread-local destruction must precede every such notification.
    navy_cxx_thread_exit();
#endif
    run_destructors();
    _reclaim_reent(_REENT);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    if (nanos_trap(SYS_thread_exit, (intptr_t)result, 0, 0) == 1)
    {
        // Only the last live thread returns. Give process-wide exit handlers
        // fresh per-thread scratch space after _reclaim_reent freed it.
        _REENT_INIT_PTR(_REENT);
        exit(0);
    }

    abort();
}

// A child can inherit an initialiser in progress on a vanished sibling.
// Distinguish that state from one running in this process.
static int once_running = 2;

/** @brief Reopen a failed once initialisation and wake all contenders so one can retry. */
static void reset_once(void *argument)
{
    pthread_once_t *once = argument;
    __atomic_store_n(&once->init_executed, 0, __ATOMIC_RELEASE);
    navy_wake_word(&once->init_executed, INT_MAX);
}

static void pop_once(struct _pthread_cleanup_context *context)
{
    _pthread_cleanup_pop(context, context->_routine != NULL);
}

static void run_once(pthread_once_t *once, void (*initialise)(void))
{
    // pthread_exit runs the cleanup stack directly. With -fexceptions the
    // GCC scope cleanup also pops it when a std::call_once callback throws.
    // Disarm the reset only after a successful return from the callback.
    struct _pthread_cleanup_context context __attribute__((cleanup(pop_once)));
    _pthread_cleanup_push(&context, reset_once, once);
    initialise();
    context._routine = NULL;
}

int pthread_once(pthread_once_t *once, void (*initialise)(void))
{
    if (!once || !once->is_initialized || !initialise)
    {
        return EINVAL;
    }

    for (;;)
    {
        int state = __atomic_load_n(&once->init_executed, __ATOMIC_ACQUIRE);
        if (state == 1)
        {
            return 0;
        }

        if (state == once_running)
        {
            int error = navy_wait_word(&once->init_executed, state, 0, false);
            if (error && error != EAGAIN && error != EINTR)
            {
                return error;
            }

            continue;
        }

        if (__atomic_compare_exchange_n(&once->init_executed, &state, once_running, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        {
            run_once(once, initialise);
            __atomic_store_n(&once->init_executed, 1, __ATOMIC_RELEASE);
            navy_wake_word(&once->init_executed, INT_MAX);
            return 0;
        }
    }
}

typedef struct
{
    void (*prepare)(void);
    void (*parent)(void);
    void (*child)(void);
} ForkHandler;

static ForkHandler handlers[32];
static unsigned handler_count;

int pthread_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void))
{
    navy_lock(&navy_runtime_lock);
    if (handler_count == sizeof(handlers) / sizeof(handlers[0]))
    {
        navy_unlock(&navy_runtime_lock);
        return ENOMEM;
    }

    handlers[handler_count++] = (ForkHandler){prepare, parent, child};
    navy_unlock(&navy_runtime_lock);
    return 0;
}

intptr_t navy_fork(void)
{
    // Entries are immutable. Snapshot the range and run application code
    // outside the runtime lock, in reverse order for prepare only.
    navy_lock(&navy_runtime_lock);
    unsigned count = handler_count;
    navy_unlock(&navy_runtime_lock);
    for (unsigned i = count; i > 0; --i)
    {
        if (handlers[i - 1].prepare)
        {
            handlers[i - 1].prepare();
        }
    }

    __malloc_lock(_REENT);
    navy_lock(&navy_runtime_lock);
    intptr_t result = nanos_trap(SYS_fork, 0, 0, 0);
    if (result == 0)
    {
        once_running = once_running == INT_MAX ? 2 : once_running + 1;
        navy_sync_after_fork();
    }

    navy_unlock(&navy_runtime_lock);
    __malloc_unlock(_REENT);
    for (unsigned i = 0; i < count; ++i)
    {
        void (*resume)(void) = result ? handlers[i].parent : handlers[i].child;
        if (resume)
        {
            resume();
        }
    }

    return result;
}
