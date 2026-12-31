#pragma once

#include <common.h>
#include <memory.h>
#include <fs.h>
#include <scheduler.h>

/* Static kernel stack per thread slot, including a separate stack for idle.
 * Each extra page here costs (SCHED_MAX_THREADS + 1) pages of kernel BSS. */
#define STACK_SIZE (8 * PGSIZE)

enum
{
    MAX_NR_PROC = SCHED_MAX_GROUPS,
    /* exec stages argv and envp separately. Each vector must fit its final NULL. */
    USTACK_VECTOR_SLOTS = 64,
#if defined(NANOS_SINGLE_APP) && !defined(NANOS_NET_TEST)
    NR_FOREGROUND_PROC = 1,
#else
    /* One foreground slot per entry in the game launcher table in init_proc(). */
    NR_FOREGROUND_PROC = 5,
#endif
};

typedef struct Thread Thread;

struct PCB
{
    AddrSpace as;
    uintptr_t max_brk;
    FsProcess files;
    NanosMapping mappings[NANOS_MAX_MAPPINGS];
    TlsTemplate tls;

    /* The initial thread can exit before its siblings. The process and its
     * shared resources outlive it until the last live thread exits. */
    Thread *leader;
    int live_threads;
    int next_tid;
    int pid;
    int parent_pid;
    int group;
    int exit_status;
    bool used;
    bool zombie;
    uint64_t runtime_us;
};

extern PCB *current;
extern Thread *current_thread;

int current_group_id(void);
int foreground_group_id(void);
bool switch_fg_pcb(int index);
int proc_fork(Context *context);
int proc_waitpid(int pid, int *status, int options);
void proc_exit(int status);
void proc_halt(void);
int proc_exec(const char *filename, char *const argv[], char *const envp[]);
bool proc_child_pending(const PCB *parent, int pid);

Context *schedule(Context *prev);
int context_uload(PCB *process, const char *filename, char *const argv[], char *const envp[]);
