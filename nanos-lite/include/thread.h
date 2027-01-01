/// @file
/// @brief Thread slots, deferred cancellation and blocking system calls.

#pragma once

#include <proc.h>
#include <nanos_thread_abi.h>

/// Lifetime of a slot in the system-wide thread table.
/// A running user thread stays runnable until it blocks or leaves the live set.
typedef enum
{
    THREAD_UNUSED,   ///< Free slot. Reuse must wait until the CPU has left its kernel stack.
    THREAD_STARTING, ///< Reserved for setup, with no ready bit or live count yet.
    THREAD_RUNNABLE, ///< Eligible for dispatch, including the currently running thread.
    THREAD_BLOCKED,  ///< Removed from the ready set until a wait completes or needs a retry.
    THREAD_ZOMBIE,   ///< Exited with a join result. Join or detach releases the slot.
} ThreadState;

/// Reason for blocking and selector for the saved wait data.
/// Sleep and word waits complete in the saved frame. Other waits retry the trap.
typedef enum
{
    WAIT_NONE,  ///< No outstanding wait or restart.
    WAIT_WORD,  ///< Process-private futex keyed by the user word's virtual address.
    WAIT_SLEEP, ///< Relative sleep converted to an absolute uptime deadline.
    WAIT_IO,    ///< Single-descriptor readiness for a blocked operation.
    WAIT_POLL,  ///< An array of descriptor interests, possibly empty for a timed delay.
    WAIT_CHILD, ///< A child PID or -1 for any child of the calling process.
    WAIT_JOIN,  ///< Exit of the claimed thread, identified by its process-local TID.
    WAIT_DNS,   ///< An IPv4 lookup or a wait for network configuration.
} WaitKind;

/// Descriptor identity and interests captured before a call blocks.
typedef struct
{
    int fd;              ///< Descriptor number in the waiting process.
    unsigned generation; ///< Detects close and reuse of the same descriptor number.
    int events;          ///< Requested poll event mask.
} WaitDescriptor;

/// One registration per thread, installed atomically with the condition check.
/// Waking removes the entire registration from the waiting set. A restarted
/// call still needs its original deadline and descriptor snapshots.
typedef struct
{
    WaitKind kind;        ///< Selects which fields are meaningful.
    bool cancellable;     ///< An enabled cancellation request may interrupt this wait.
    bool restarting;      ///< The next trap retries the saved call with its original arguments.
    uint64_t deadline_us; ///< Absolute AM uptime in microseconds, or zero for no timeout.
    uintptr_t key;        ///< Word address, child selector or target TID according to kind.
    size_t length;        ///< Bytes needed for I/O readiness. Poll probes a single byte.
    size_t count;         ///< Number of valid entries in descriptors for I/O or poll.
    /// Kernel snapshots that remain accessible in another address space.
    WaitDescriptor descriptors[FS_MAX_DESCRIPTORS];
} ThreadWait;

/// Kernel state for one thread. Siblings share the owning PCB and its files.
struct Thread
{
    PCB *process;                  ///< Owning process, or NULL for idle and unused slots.
    Context *cp;                   ///< Trap frame to restore on dispatch.
    Area kernel_stack;             ///< Static stack that survives teardown of the user address space.
    ThreadMemory memory;           ///< User stack, guard and TLS mapping information.
    ThreadState state;             ///< Lifecycle state of a non-idle slot.
    int tid;                       ///< Process-local ID retained by the caller across fork.
    int joiner;                    ///< TID with the exclusive join claim, or zero if unclaimed.
    uint32_t initial_cancel_state; ///< Enable flag used until a TLS word is bound.
    bool detached;                 ///< Release the slot on exit without retaining a join result.
    bool cancel_pending;           ///< Deferred request, retained even while cancellation is disabled.
    bool reschedule;               ///< Ask the event handler to schedule after leaving the syscall.
    uintptr_t result;              ///< Exit value retained for a joiner.
    ThreadWait wait;               ///< Current wait or the snapshot needed for a retry.
#ifdef NANOS_SCHED_STATS
    uint64_t runtime_us;       ///< CPU time charged to this thread.
    uint64_t ready_since_us;   ///< CPU clock at the start of the current ready interval.
    uint64_t blocked_since_us; ///< Uptime when the thread last blocked.
    ScheduleCounters counters; ///< Scheduling totals for this slot's current occupant.
    size_t allocated_pages;    ///< Pages consumed during worker memory allocation.
    size_t released_pages;     ///< Pages returned during individual thread exit.
#endif

#ifdef NANOS_NET
    uint64_t net_deadline_us;     ///< Original network timeout across retries, or zero if unset.
    struct NetLookup *net_lookup; ///< DNS request held until the caller collects or abandons the result.
#endif
};

/**
 * @brief Reserve a slot and its kernel stack without making it runnable.
 * @param process Owner of the new slot, which may be a staged exec image.
 * @param tid Process-local ID assigned by the caller.
 * @return A starting thread, or NULL if no stack is available.
 * @see thread_start, thread_discard
 */
Thread *thread_reserve(PCB *process, int tid);

/**
 * @brief Publish a starting thread to the scheduler and both live counts.
 * @pre The thread has a valid context and a fully initialised process.
 */
void thread_start(Thread *thread);

/**
 * @brief Retire a slot, withdrawing any live scheduler and network state.
 * @note The caller owns cleanup of the user mappings.
 */
void thread_discard(Thread *thread);

/** @brief Discard every slot of a process before its image is retired. */
void thread_end_process(PCB *process);

/**
 * @brief Reset a scheduling group after accounting for the current CPU interval.
 * @pre The group has no runnable threads.
 */
void thread_new_group(int group);

/** @brief Prepare the separate kernel context used when all live threads block. */
void thread_init_idle(void);

/** @brief Charge elapsed time at the old weight before changing the foreground group. */
void thread_change_focus(int group);

/**
 * @brief Create a worker in the current address space.
 * @param request Kernel copy of the versioned user request.
 * @return The new TID or a negative error. A failed allocation consumes no TID.
 */
int thread_create(const NanosThreadCreate *request);

/**
 * @brief Finish the caller or defer final process cleanup to the runtime.
 * @param value Result for a future joiner.
 * @retval 0 The caller has exited and must be scheduled out.
 * @retval 1 The last live thread must run process cleanup with its TLS intact.
 */
int thread_exit(uintptr_t value);

/**
 * @brief Claim a thread and collect its result once it has exited.
 * @param tid Target TID in the calling process.
 * @param[out] value Optional user destination, checked again on retry.
 * @return Zero after reaping, -EAGAIN after blocking, or another negative error.
 */
int thread_join(int tid, uintptr_t *value);

/**
 * @brief Forfeit join rights and immediately reclaim an exited target.
 * @return Zero on success, -ESRCH for an unknown TID or -EINVAL for a detached or claimed target.
 */
int thread_detach(int tid);

/**
 * @brief Request deferred cancellation and wake an eligible blocked target.
 * @return Zero after recording the request or -ESRCH if the target is absent or has exited.
 */
int thread_cancel(int tid);

/**
 * @brief Set, query or bind the caller's cancellation flag.
 * @param state A NANOS_CANCEL_* selector.
 * @param address User TLS word for NANOS_CANCEL_BIND, otherwise ignored.
 * @param size Size of the word in bytes for a bind.
 * @return Previous enable flag for setters, deliverability for a query, zero for a bind or a negative error.
 */
int thread_cancel_state(uintptr_t state, uintptr_t address, size_t size);

/** @brief Report whether the caller has a pending, enabled cancellation request. */
bool thread_cancelled(void);

/** @brief Abandon a restarted call, releasing any join claim and network resources. */
void thread_cancel_wait(void);

/** @brief Clear a thread's network deadline and relinquish any DNS lookup. */
void thread_cancel_io(Thread *thread);

/** @brief Charge the elapsed CPU interval once and advance the accounting baseline. */
void thread_account(void);

/**
 * @brief Compare and register a process-private futex wait in one trap.
 * @param request Kernel copy of the wait record.
 * @return Zero after blocking or a negative error, including -EAGAIN on mismatch.
 * @note A wake or timeout writes the final result directly to the saved frame.
 */
int thread_wait_word(const NanosFutexWait *request);

/**
 * @brief Wake matching word waiters without changing the word.
 * @param address Aligned user address in the calling process.
 * @param maximum Upper bound on the number of threads to wake.
 * @return Number woken or a negative error.
 */
int thread_wake_word(uintptr_t address, int maximum);

/**
 * @brief Move the caller from its ready group to the waiting set.
 * @param kind Condition the scheduler should check.
 * @param key Kind-specific word address, PID or TID, or zero if unused.
 * @param deadline_us Absolute AM uptime in microseconds, or zero to wait indefinitely.
 * @param cancellable Whether an enabled cancellation request may wake this call.
 * @pre The caller is runnable and has prepared any descriptor snapshots.
 */
void thread_block(WaitKind kind, uintptr_t key, uint64_t deadline_us, bool cancellable);

/**
 * @brief Check deadlines and readiness without accessing another process's user buffers.
 * @param now Current AM uptime in microseconds.
 */
void thread_service_waits(uint64_t now);

/** @brief Check whether any saved descriptor reports an event, including invalidation. */
bool wait_io_ready(const Thread *thread);

/** @brief Check that a restarted single-descriptor call still refers to the original open file. */
bool wait_io_valid(int fd);

/**
 * @brief Snapshot a descriptor and block the caller for a cancellable I/O retry.
 * @param fd Descriptor in the current process.
 * @param events Requested poll event mask.
 * @param length Transfer size in bytes used to test readiness.
 * @param deadline_us Absolute AM uptime in microseconds, or zero for no timeout.
 */
void wait_for_io(int fd, int events, size_t length, uint64_t deadline_us);

/**
 * @brief Report descriptor events or block until a retry is warranted.
 * @param records Guest address of a writable pollfd array.
 * @param count Number of records, possibly zero.
 * @param timeout_ms Negative for no deadline, zero for an immediate probe, positive for a bounded wait.
 * @return Number of ready entries, -EAGAIN after blocking or a negative validation error.
 */
int wait_poll(uintptr_t records, size_t count, int timeout_ms);

/**
 * @brief Convert a relative duration to a cancellable uptime wait.
 * @param duration Kernel copy of the requested seconds and nanoseconds.
 * @return Zero for a zero delay or a registered wait, or a negative error.
 */
int wait_sleep(const NanosTimespec *duration);
