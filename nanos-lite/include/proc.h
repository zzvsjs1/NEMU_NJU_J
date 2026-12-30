#ifndef __PROC_H__
#define __PROC_H__

#include <common.h>
#include <memory.h>
#include <fs.h>
#include <scheduler.h>

#define STACK_SIZE (8 * PGSIZE)

enum
{
    MAX_NR_PROC = SCHED_MAX_GROUPS,
    USTACK_VECTOR_SLOTS = 64,
#if defined(NANOS_NWM_MODE) || defined(NANOS_SINGLE_APP)
    NR_FOREGROUND_PROC = 3,
#else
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

/* Display slots are the five games or the window manager. An NWM client can
 * own the foreground audio stream without owning the physical framebuffer. */
int current_pcb_index(void);
int foreground_pcb_index(void);
int current_group_id(void);
int foreground_group_id(void);
int proc_display(int group);
bool switch_fg_pcb(int index);
int proc_focus_group(int pid);
int proc_group_alive(int launch_pid);
bool proc_is_foreground_owner(void);
int proc_fork(Context *context, bool new_group);
int proc_waitpid(int pid, int *status, int options);
void proc_exit(int status);
void proc_halt(void);
int proc_exec(const char *filename, char *const argv[], char *const envp[]);
bool proc_child_pending(const PCB *parent, int pid);

Context *schedule(Context *prev);
int context_uload(PCB *process, const char *filename, char *const argv[], char *const envp[]);

#endif
