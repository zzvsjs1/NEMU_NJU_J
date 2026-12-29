#include <proc.h>

enum
{
    PROC_ECHILD = 10,
    PROC_EAGAIN = 11,
    PROC_EINVAL = 22,
    PROC_WNOHANG = 1,
};

void context_uload(PCB *pcb, const char *filename, char *const argv[], char *const envp[]);
void device_capture_foreground_before_switch(void);
void device_note_foreground_switch(void);
void device_restore_foreground_on_schedule(void);

#ifdef NANOS_NET_TEST
void net_test_thread(void *arg);
void net_test_map_buffers(PCB *process);
#endif

static PCB pcb[MAX_NR_PROC] __attribute__((used)) = {};
static PCB pcb_boot = {};
PCB *current = NULL;
static PCB *fg_pcb = &pcb[0];

static int next_pid = 1;
static int initial_exit_status;

void switch_boot_pcb()
{
    current = &pcb_boot;
}

static bool pcb_runnable(PCB *pcb)
{
    return pcb != NULL && pcb->used && !pcb->zombie && pcb->cp != NULL;
}

// Translate PCB pointers to process-table slots without exposing pcb[] itself.
static int pcb_index_of(PCB *target)
{
    for (int i = 0; i < MAX_NR_PROC; i++)
    {
        if (target == &pcb[i])
        {
            return i;
        }
    }

    return -1;
}

int current_pcb_index(void)
{
    return pcb_index_of(current);
}

int foreground_pcb_index(void)
{
    return pcb_index_of(fg_pcb);
}

bool switch_fg_pcb(int index)
{
    /*
     * Foreground switching is a policy decision, not a new address-space
     * primitive. The selected PCB will become active on the next schedule()
     * return, and the trap return path will then load that PCB's saved satp.
     */
#ifdef NANOS_NWM_MODE
    (void)index;
    return false;
#endif

    if (index < 0 || index >= NR_FOREGROUND_PROC)
    {
        return false;
    }

    PCB *next = &pcb[index];

    if (!pcb_runnable(next))
    {
        return false;
    }

    if (fg_pcb != next)
    {
        /*
         * Snapshot the old foreground display before changing fg_pcb.  The device
         * layer identifies the old owner through foreground_pcb_index(), so this
         * ordering is what lets lazy framebuffer backing preserve the outgoing
         * app's last physical frame.
         *
         * Defer audio restoration until the selected process is actually
         * scheduled. The old foreground process may still be inside a syscall
         * while handling the hotkey.
         */
        device_capture_foreground_before_switch();
        fg_pcb = next;
        device_note_foreground_switch();
        Log("Switch foreground to pcb[%d]", index);
        return true;
    }

    return false;
}

void context_kload(PCB *pcb, void (*entry)(void *), void *arg)
{
    // Build an Area that describes this PCB's kernel stack range.
    // Using (pcb + 1) as the end is consistent with yield-os,
    // because the union size is STACK_SIZE (aligned), so pcb + 1 points to stack end.
    Area kstack = (Area){
        .start = pcb->stack,
        .end = pcb + 1,
    };

    // Create an initial context on the kernel stack,
    // and record the returned context pointer into PCB.
    pcb->cp = kcontext(kstack, entry, arg);
}

// Must never return, otherwise, it will return 0 as the context.
void hello_fun(void *arg)
{
    const char *name = (const char *)arg;
    Log("Kernel thread %s started", name != NULL ? name : "(null)");

    // int j = 1;
    while (1)
    {
        // Log("Hello World from Nanos-lite, arg '%s', iteration %d!", name, j);
        // j++;
        yield();
    }
}

static void start_process(int index, char *const arguments[])
{
    static char *const environment[] = {NULL};
    PCB *process = &pcb[index];
    process->used = true;
    process->pid = next_pid++;
    process->group = index;
    assert(fs_process_init(&process->files) == 0);
    fs_process_switch(&process->files);
    context_uload(process, arguments[0], arguments, environment);
}

void init_proc(void)
{
    Log("Initialising processes...");

#ifdef NANOS_NWM_MODE
    static char *arguments[] = {
        "/bin/nwm",
#ifdef NANOS_NWM_SMOKE
        "--smoke-test", "/bin/nwm-client-test",
#endif
        NULL,
    };
    start_process(0, arguments);
#elif defined(NANOS_SINGLE_APP)
    static char *arguments[] = {"/bin/" NANOS_SINGLE_APP, NULL};
    start_process(0, arguments);
#else
    // Row order is the foreground PCB and F-key order.
    static char *const games[][5] = {
        {"/bin/onscripter", "-r", "/share/games/ons", NULL},
        {"/bin/pal", NULL},
        {"/bin/fceux", NULL},
        {"/bin/doom", "-iwad", "/share/games/doom/DOOM.WAD", "-nogui", NULL},
        {"/bin/bird", NULL},
    };
    _Static_assert(LENGTH(games) == NR_FOREGROUND_PROC, "each foreground slot needs a game");
    for (int index = 0; index < NR_FOREGROUND_PROC; index++)
    {
        start_process(index, games[index]);
    }
#endif

    fs_process_switch(NULL);
    fg_pcb = &pcb[0];
    switch_boot_pcb();
}

#ifdef NANOS_NET_TEST
/*
 * The first context issues syscalls through a mapped user buffer. The second
 * takes the foreground while a timer is pending to exercise network polling
 * across a real context switch.
 */
void init_net_test(void)
{
    for (int i = 0; i < 2; ++i)
    {
        PCB *process = &pcb[i];
        process->used = true;
        process->group = i;

        const int result = fs_process_init(&process->files);
        assert(result == 0);
        context_kload(process, net_test_thread, NULL);
    }

    net_test_map_buffers(&pcb[0]);
    switch_boot_pcb();
}
#endif

/* A fork resumes the already-advanced syscall PC on a different kernel stack. */
int proc_fork(Context *context)
{
    if (current == NULL || !current->used || current->as.ptr == NULL)
    {
        return -PROC_EAGAIN;
    }

    PCB *child = NULL;

    /* Keep the original foreground/background slots reserved for games mode. */
    for (int index = HELLO_PROC + 1; index < MAX_NR_PROC; index++)
    {
        if (!pcb[index].used || (pcb[index].zombie && pcb[index].parent_pid == 0))
        {
            child = &pcb[index];
            break;
        }
    }

    if (child == NULL || next_pid == INT32_MAX)
    {
        return -PROC_EAGAIN;
    }

    memset(child, 0, sizeof(*child));
    const int result = mm_clone(child, current);

    if (result < 0)
    {
        return result;
    }

    fs_process_clone(&child->files, &current->files);
    child->used = true;
    child->pid = next_pid++;
    child->parent_pid = current->pid;
    child->group = current->group;
    Area stack = {.start = child->stack, .end = child + 1};
    child->cp = ucontext(&child->as, stack, NULL);
    *child->cp = *context;
    child->cp->GPRx = 0;

#if defined(__ISA_X86__)
    child->cp->cr3 = child->as.ptr;
    child->cp->esp0 = (uintptr_t)stack.end;
#else
    child->cp->pdir = child->as.ptr;
    child->cp->np = 1;
#if defined(__ISA_RISCV32__) || defined(__ISA_RISCV64__)
    child->cp->ksp = stack.end;
#endif
#endif

    return child->pid;
}

int proc_waitpid(int pid, int *status, int options)
{
    if ((pid <= 0 && pid != -1) || (options & ~PROC_WNOHANG) != 0)
    {
        return -PROC_EINVAL;
    }

    bool has_child = false;

    for (int index = 0; index < MAX_NR_PROC; index++)
    {
        PCB *child = &pcb[index];

        if (!child->used || child->parent_pid != current->pid || (pid != -1 && child->pid != pid))
        {
            continue;
        }

        has_child = true;

        if (child->zombie)
        {
            const int child_pid = child->pid;

            if (status != NULL)
            {
                *status = child->exit_status;
            }

            memset(child, 0, sizeof(*child));
            return child_pid;
        }
    }

    if (!has_child)
    {
        return -PROC_ECHILD;
    }

    return (options & PROC_WNOHANG) != 0 ? 0 : -PROC_EAGAIN;
}

void proc_exit(int status)
{
    if (current == NULL || !current->used)
    {
        halt(status);
    }

    fs_process_close_all(&current->files);
    mm_retire(current);
    current->zombie = true;
    current->exit_status = (status & 0xff) << 8;

    if (current == &pcb[0])
    {
        initial_exit_status = status;
    }

    for (int index = 0; index < MAX_NR_PROC; index++)
    {
        if (pcb[index].used && pcb[index].parent_pid == current->pid)
        {
            /* The initial process may reap orphans while it remains alive. */
            pcb[index].parent_pid = pcb_runnable(&pcb[0]) ? pcb[0].pid : 0;
        }
    }
}

int proc_exec(const char *filename, char *const argv[], char *const envp[])
{
    /*
     * Keep outgoing argument strings and page tables alive until the new stack
     * is complete. The next trap releases them after AM has switched roots.
     */
    mm_retire(current);
    context_uload(current, filename, argv, envp);
    fs_process_exec(&current->files);
    return 0;
}

Context *schedule(Context *prev)
{
    // Save the context of the currently running PCB.
    if (current != NULL)
    {
        current->cp = prev;
    }

    /*
     * Scan cyclically from the previous process-table slot. The first runnable
     * process in the selected foreground group runs next, so the foreground
     * process and all of its children receive round-robin turns. Other game
     * groups stay dormant until an F-key switch. The reserved kernel-thread slot
     * remains eligible when populated.
     */
    const int previous = pcb_index_of(current);
    PCB *next = NULL;

    for (int step = 1; step <= MAX_NR_PROC; step++)
    {
        const int index = (previous + step) % MAX_NR_PROC;
        PCB *candidate = &pcb[index];

        if (pcb_runnable(candidate) && (candidate->group == fg_pcb->group || index == HELLO_PROC))
        {
            next = candidate;
            break;
        }
    }

    if (next == NULL)
    {
        halt(initial_exit_status);
    }

    current = next;
    fs_process_switch(&current->files);

    assert(pcb_runnable(current));

    if (current == fg_pcb)
    {
        // Shared foreground devices are restored only when the selected foreground
        // PCB is about to run. This avoids restoring audio/video while another PCB
        // is still finishing the syscall that requested the switch.
        // It also prevents the old app's final callback/poll from using the new
        // app's restored device format after a foreground switch.
        device_restore_foreground_on_schedule();
    }

    // Return the context pointer of the next PCB.
    return current->cp;
}
