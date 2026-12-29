#ifndef __PROC_H__
#define __PROC_H__

#include <common.h>
#include <memory.h>
#include <fs.h>

#define STACK_SIZE (8 * PGSIZE)

enum
{
    MAX_NR_PROC = 20,
#if defined(NANOS_NWM_MODE) || defined(NANOS_SINGLE_APP)
    NR_FOREGROUND_PROC = 3,
#else
    NR_FOREGROUND_PROC = 5,
#endif
    HELLO_PROC = NR_FOREGROUND_PROC,
};

union PCB
{
    /*
     * The union gives each PCB one page-aligned kernel stack and lets the process
     * metadata occupy the same storage at the low end. Context objects are placed
     * at the high end, so they stay kernel-accessible across VME satp switches.
     */
    uint8_t stack[STACK_SIZE] PG_ALIGN;

    struct
    {
        Context *cp;
        AddrSpace as;
        // we do not free memory, so use `max_brk' to determine when to call _map()
        uintptr_t max_brk;
        FsProcess files;

#ifdef NANOS_NET
        /*
         * A retried syscall keeps its original deadline and DNS request.
         * These belong to the caller, even when processes share a socket.
         */
        uint64_t net_deadline_us;
        struct NetLookup *net_lookup;
#endif

        /* mmap metadata and its object references belong to this process. */
        NanosMapping mappings[NANOS_MAX_MAPPINGS];

        /* pid identifies the process; parent_pid links wait and orphan handling. */
        int pid;
        int parent_pid;

        /* Forked children inherit the foreground scheduling group. */
        int group;
        int exit_status;
        bool used;
        bool zombie;
    };
};

extern PCB *current;

bool switch_fg_pcb(int index);

/*
 * Device code sometimes needs to attribute a shared device operation to the
 * running user process. Keep PCB storage private to proc.c and expose only
 * stable slot indexes: 0..NR_FOREGROUND_PROC-1 are switchable foreground apps,
 * HELLO_PROC is the optional background slot, and -1 means boot/unknown.
 */
int current_pcb_index(void);
int foreground_pcb_index(void);

int proc_fork(Context *context);
int proc_waitpid(int pid, int *status, int options);
void proc_exit(int status);
int proc_exec(const char *filename, char *const argv[], char *const envp[]);

#endif
