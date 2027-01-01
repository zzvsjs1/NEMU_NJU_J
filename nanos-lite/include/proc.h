/// @file
/// @brief Process lifetime, address-space replacement and trap dispatch.

#pragma once

#include <common.h>
#include <memory.h>
#include <fs.h>
#include <scheduler.h>

// Static kernel stack per thread slot, including a separate stack for idle.
// Each extra page here costs (SCHED_MAX_THREADS + 1) pages of kernel BSS.
#define STACK_SIZE (8 * PGSIZE)

enum
{
    MAX_NR_PROC = SCHED_MAX_GROUPS,
    // exec stages argv and envp separately. Each vector must fit its final NULL.
    USTACK_VECTOR_SLOTS = 64,
#if defined(NANOS_SINGLE_APP) && !defined(NANOS_NET_TEST)
    NR_FOREGROUND_PROC = 1,
#else
    // One foreground slot per entry in the game launcher table in init_proc().
    NR_FOREGROUND_PROC = 5,
#endif
};

typedef struct Thread Thread;

/// Process resources shared by all live threads, plus the identity retained for waitpid.
struct PCB
{
    AddrSpace as;      ///< Page-table root and address range for the active image.
    uintptr_t max_brk; ///< Heap break tracked by the memory manager.
    FsProcess files;   ///< Per-process descriptor numbers shared by sibling threads.
    /// Virtual memory regions tracked for this image.
    NanosMapping mappings[NANOS_MAX_MAPPINGS];
    TlsTemplate tls; ///< Initialisation template for each new thread's private TLS.

    Thread *leader;      ///< Initial thread of this image, or NULL if it has already exited.
    int live_threads;    ///< Runnable and blocked threads. The process can outlive its leader.
    int next_tid;        ///< Next unused thread ID in this image.
    int pid;             ///< Process identifier retained until the slot is reclaimed.
    int parent_pid;      ///< PID entitled to reap this process, or zero when there is no parent.
    int group;           ///< Scheduling and device group shared across fork.
    int exit_status;     ///< Encoded normal termination status for waitpid.
    bool used;           ///< The PCB is allocated, including while waiting to be reaped.
    bool zombie;         ///< All threads have exited and the exit status is available.
    uint64_t runtime_us; ///< CPU time charged across all threads of this process.
};

/// Process of the dispatched thread, or NULL before dispatch and while idle.
extern PCB *current;

/// Dispatched thread, including the idle context, or NULL before first dispatch.
extern Thread *current_thread;

/** @brief Return the running process's scheduling group, or -1 while no process is active. */
int current_group_id(void);

/** @brief Return the group selected for foreground devices and scheduling weight. */
int foreground_group_id(void);

/**
 * @brief Select a live foreground application by launcher index.
 * @return True only if focus changed.
 */
bool switch_fg_pcb(int index);

/**
 * @brief Clone the process with only the calling thread in the child.
 * @param context Trap frame already advanced past the fork instruction.
 * @return Child PID in the parent or a negative error. The child resumes with zero.
 */
int proc_fork(Context *context);

/**
 * @brief Reap one matching child or tell the syscall layer whether it should block.
 * @param pid Positive child PID or -1 for any child.
 * @param[out] status Optional validated user destination for the encoded exit status.
 * @param options Zero or WNOHANG.
 * @return Child PID on success, zero for a non-blocking miss, -EAGAIN to wait or another negative error.
 */
int proc_waitpid(int pid, int *status, int options);

/**
 * @brief End all threads, release process resources and retain the status for waitpid.
 * @param status Exit code whose low eight bits are visible to the parent.
 */
void proc_exit(int status);

/** @brief Halt with the initial process's exit code after the last live thread leaves. */
void proc_halt(void);

/**
 * @brief Stage a replacement image and commit it only after loading succeeds.
 * @param filename Executable pathname.
 * @param argv Null-terminated argument vector.
 * @param envp Null-terminated environment vector.
 * @return Zero when the new thread is ready, or a negative error with the old image intact.
 */
int proc_exec(const char *filename, char *const argv[], char *const envp[]);

/**
 * @brief Check whether a waitpid retry would still have to wait.
 * @return True if matching children exist and none has exited. If another thread reaps
 *         the last match, the caller must retry to observe -ECHILD.
 */
bool proc_child_pending(const PCB *parent, int pid);

/**
 * @brief Save the interrupted frame, service waits and switch to the selected thread.
 * @param prev Trap frame to retain for the outgoing thread.
 * @return Frame for AM to resume, including the idle frame when all live threads are blocked.
 */
Context *schedule(Context *prev);

/**
 * @brief Load a user image and prepare its initial thread without dispatching it.
 * @param process Target PCB with a reserved leader and kernel stack.
 * @param filename Executable pathname.
 * @param argv Arguments to copy to the new user stack.
 * @param envp Environment strings to copy to the new user stack.
 * @return Zero on success or a negative error. The caller cleans up a failed staged image.
 */
int context_uload(PCB *process, const char *filename, char *const argv[], char *const envp[]);
