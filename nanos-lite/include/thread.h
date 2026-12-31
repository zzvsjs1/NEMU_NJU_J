#pragma once

#include <proc.h>
#include <nanos_thread_abi.h>

typedef enum
{
    THREAD_UNUSED,
    THREAD_STARTING,
    THREAD_RUNNABLE,
    THREAD_BLOCKED,
    THREAD_ZOMBIE,
} ThreadState;

typedef enum
{
    WAIT_NONE,
    WAIT_WORD,
    WAIT_SLEEP,
    WAIT_IO,
    WAIT_POLL,
    WAIT_CHILD,
    WAIT_JOIN,
    WAIT_DNS,
} WaitKind;

typedef struct
{
    int fd;
    unsigned generation;
    int events;
} WaitDescriptor;

/*
 * A wait belongs to exactly one thread. The non-preemptible trap path both
 * tests the condition and registers the wait. A successful wake withdraws
 * the entire registration, including all descriptors and the timeout.
 */
typedef struct
{
    WaitKind kind;
    bool cancellable;
    bool restarting;
    uint64_t deadline_us; /* Absolute AM uptime in microseconds. Zero disables the timeout. */
    uintptr_t key;
    size_t length;
    size_t count;
    WaitDescriptor descriptors[FS_MAX_DESCRIPTORS];
} ThreadWait;

struct Thread
{
    PCB *process;
    Context *cp;
    Area kernel_stack;
    ThreadMemory memory;
    ThreadState state;
    int tid;
    int joiner;
    uint32_t initial_cancel_state;
    bool detached;
    bool cancel_pending;
    bool reschedule;
    uintptr_t result;
    ThreadWait wait;
#ifdef NANOS_SCHED_STATS
    uint64_t runtime_us;
    uint64_t ready_since_us;
    uint64_t blocked_since_us;
    ScheduleCounters counters;
    size_t allocated_pages;
    size_t released_pages;
#endif

#ifdef NANOS_NET
    uint64_t net_deadline_us;
    struct NetLookup *net_lookup;
#endif
};

Thread *thread_reserve(PCB *process, int tid);
void thread_start(Thread *thread);
void thread_discard(Thread *thread);
void thread_end_process(PCB *process);
void thread_new_group(int group);
void thread_init_idle(void);
void thread_change_focus(int group);
int thread_create(const NanosThreadCreate *request);
int thread_exit(uintptr_t value);
int thread_join(int tid, uintptr_t *value);
int thread_detach(int tid);
int thread_cancel(int tid);
int thread_cancel_state(uintptr_t state, uintptr_t address, size_t size);
bool thread_cancelled(void);
void thread_cancel_wait(void);
void thread_cancel_io(Thread *thread);
void thread_account(void);

int thread_wait_word(const NanosFutexWait *request);
int thread_wake_word(uintptr_t address, int maximum);
void thread_block(WaitKind kind, uintptr_t key, uint64_t deadline_us, bool cancellable);
void thread_service_waits(uint64_t now);
bool wait_io_ready(const Thread *thread);
bool wait_io_valid(int fd);
void wait_for_io(int fd, int events, size_t length, uint64_t deadline_us);
int wait_poll(uintptr_t records, size_t count, int timeout_ms);
int wait_sleep(const NanosTimespec *duration);
