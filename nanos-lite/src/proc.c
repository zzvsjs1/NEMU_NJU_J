#include <thread.h>
#include <device.h>
#include <errno.h>

#ifdef NANOS_NET_TEST
void net_test_thread(void *arg);
void net_test_map_buffers(PCB *process);
#endif

enum
{
    PROC_WNOHANG = 1
};

static PCB pcb[MAX_NR_PROC];
static int next_pid = 1;
static int initial_exit_status;

/* Keep the launch PID for as long as any member survives. Reaping a leader
 * cannot accidentally give the next occupant of its PCB slot the old focus. */
static int group_owner[MAX_NR_PROC];

int current_group_id(void)
{
    return current == NULL ? -1 : current->group;
}

int proc_display(int group)
{
#if defined(NANOS_NWM_MODE) || defined(NANOS_WINDOW_MANAGER)
    return group == 0 ? 0 : -1;
#else
    return group >= 0 && group < NR_FOREGROUND_PROC ? group : -1;
#endif
}

int current_pcb_index(void)
{
    return proc_display(current_group_id());
}

int foreground_pcb_index(void)
{
#if defined(NANOS_NWM_MODE) || defined(NANOS_WINDOW_MANAGER)
    return 0;
#else
    return proc_display(foreground_group_id());
#endif
}

static bool group_alive(int group)
{
    for (int i = 0; i < MAX_NR_PROC; i++)
    {
        if (pcb[i].used && !pcb[i].zombie && pcb[i].group == group)
        {
            return true;
        }
    }

    return false;
}

static bool set_focus(int group)
{
    if (group == foreground_group_id() || !group_alive(group))
    {
        return false;
    }

    device_capture_foreground_before_switch();
    thread_change_focus(group);
    device_note_foreground_switch();

    if (current_thread != NULL)
    {
        current_thread->reschedule = true;
    }

    return true;
}

bool switch_fg_pcb(int index)
{
#if defined(NANOS_NWM_MODE) || defined(NANOS_WINDOW_MANAGER)
    (void)index;
    return false;
#else
    return index >= 0 && index < NR_FOREGROUND_PROC && set_focus(index);
#endif
}

static bool is_manager(void)
{
#ifdef NANOS_WINDOW_MANAGER
    return current == &pcb[0];
#else
    return false;
#endif
}

static int find_group(int launch_pid)
{
    for (int group = 0; group < MAX_NR_PROC; group++)
    {
        if (group_owner[group] == launch_pid)
        {
            return group;
        }
    }

    return -1;
}

bool proc_is_foreground_owner(void)
{
    return current != NULL && group_owner[foreground_group_id()] == current->pid;
}

int proc_group_alive(int launch_pid)
{
    if (!is_manager())
    {
        return -EPERM;
    }

    return launch_pid > 0 && find_group(launch_pid) >= 0;
}

int proc_focus_group(int pid)
{
    if (!is_manager())
    {
        return -EPERM;
    }

    int group = pid == 0 ? 0 : find_group(pid);
    if (group < 0)
    {
        return -ESRCH;
    }

    set_focus(group);
    return 0;
}

static void retire_group(int group)
{
    if (group_alive(group))
    {
        return;
    }

    if (foreground_group_id() == group)
    {
        /* Prefer the manager when it still exists. If it terminates before
         * a client, the surviving applications must still have a focus. */
#ifdef NANOS_WINDOW_MANAGER
        set_focus(0);
#endif
        for (int offset = 1; foreground_group_id() == group && offset < MAX_NR_PROC; offset++)
        {
            if (set_focus((group + offset) % MAX_NR_PROC))
            {
                break;
            }
        }
    }

    device_release_group(group, proc_display(group));
    group_owner[group] = 0;
}

static void initialise_slot(PCB *process, int index)
{
    process->used = true;
    process->pid = next_pid++;
    process->group = index;
    process->next_tid = NANOS_INITIAL_TID + 1;
    thread_new_group(index);
    group_owner[index] = process->pid;
    assert(fs_process_init(&process->files) == 0);
    process->leader = thread_reserve(process, NANOS_INITIAL_TID);
    assert(process->leader != NULL);
}

static void start_process(int index, char *const arguments[])
{
    static char *const environment[] = {NULL};
    PCB *process = &pcb[index];
    initialise_slot(process, index);
    fs_process_switch(&process->files);
    assert(context_uload(process, arguments[0], arguments, environment) == 0);
    thread_start(process->leader);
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
    thread_init_idle();
}

#ifdef NANOS_NET_TEST
void init_net_test(void)
{
    for (int i = 0; i < 2; ++i)
    {
        PCB *process = &pcb[i];
        initialise_slot(process, i);
        Thread *thread = process->leader;
        thread->cp = kcontext(thread->kernel_stack, net_test_thread, NULL);
        thread_start(thread);
    }

    net_test_map_buffers(&pcb[0]);
    thread_init_idle();
}
#endif

static int vacant_group(void)
{
    for (int group = 1; group < MAX_NR_PROC; group++)
    {
        if (!group_owner[group])
        {
            return group;
        }
    }

    return -1;
}

/* Fork resumes the already-advanced syscall PC on a new kernel stack. */
int proc_fork(Context *context, bool new_group)
{
    if (new_group && !is_manager())
    {
        return -EPERM;
    }

    if (current == NULL || current->as.ptr == NULL || next_pid == INT32_MAX)
    {
        return -EAGAIN;
    }

    const int group = new_group ? vacant_group() : current->group;
    PCB *child = NULL;

    /* Only slot zero has a special identity (init and, in NWM, the
     * manager). All other slots can be reused independently of display IDs. */
    for (int index = 1; index < MAX_NR_PROC; index++)
    {
        if (!pcb[index].used || (pcb[index].zombie && pcb[index].parent_pid == 0))
        {
            child = &pcb[index];
            break;
        }
    }

    if (child == NULL || group < 0)
    {
        return -EAGAIN;
    }

    memset(child, 0, sizeof(*child));
    Thread *thread = thread_reserve(child, current_thread->tid);

    if (thread == NULL)
    {
        return -EAGAIN;
    }

    const int result = mm_clone(child, current, &current_thread->memory);
    if (result < 0)
    {
        thread_discard(thread);
        return result;
    }

    fs_process_clone(&child->files, &current->files);
    child->used = true;
    child->pid = next_pid++;
    child->parent_pid = current->pid;
    child->group = group;
    child->leader = thread;
    child->next_tid = current->next_tid;

    if (new_group)
    {
        thread_new_group(group);
        group_owner[group] = child->pid;
        fs_process_drop_audio(&child->files);
    }

    /* The caller's TLS has the same virtual address in the child, backed
     * by private pages. An unbound caller still has its initial flag. */
    thread->memory = current_thread->memory;
    thread->initial_cancel_state = current_thread->initial_cancel_state;
    Area stack = thread->kernel_stack;
    thread->cp = ucontext(&child->as, stack, NULL);
    *thread->cp = *context;
    thread->cp->GPRx = 0;

#if defined(__ISA_X86__)
    thread->cp->cr3 = child->as.ptr;
    thread->cp->esp0 = (uintptr_t)stack.end;
#else
    thread->cp->pdir = child->as.ptr;
    thread->cp->np = 1;
#if defined(__ISA_RISCV32__) || defined(__ISA_RISCV32E__) || defined(__ISA_RISCV64__)
    thread->cp->ksp = stack.end;
#endif
#endif

    thread_start(thread);
    return child->pid;
}

bool proc_child_pending(const PCB *parent, int pid)
{
    bool pending = false;

    for (int i = 0; i < MAX_NR_PROC; i++)
    {
        const PCB *child = &pcb[i];
        if (child->used && child->parent_pid == parent->pid && (pid == -1 || child->pid == pid))
        {
            if (child->zombie)
            {
                return false;
            }

            pending = true;
        }
    }

    return pending;
}

int proc_waitpid(int pid, int *status, int options)
{
    if ((pid <= 0 && pid != -1) || (options & ~PROC_WNOHANG) != 0)
    {
        return -EINVAL;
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
                memcpy(status, &child->exit_status, sizeof(*status));
            }

            memset(child, 0, sizeof(*child));
            return child_pid;
        }
    }

    if (!has_child)
    {
        return -ECHILD;
    }

    return (options & PROC_WNOHANG) != 0 ? 0 : -EAGAIN;
}

void proc_exit(int status)
{
    if (current == NULL || !current->used)
    {
        halt(status);
    }

    thread_account();
    fs_process_close_all(&current->files);
    thread_end_process(current);
    mm_retire(current);
    current->zombie = true;
    current->exit_status = (status & 0xff) << 8;

    retire_group(current->group);

    if (current == &pcb[0])
    {
        initial_exit_status = status;
    }

    for (int index = 0; index < MAX_NR_PROC; index++)
    {
        if (pcb[index].used && pcb[index].parent_pid == current->pid)
        {
            /* The initial process may reap orphans while it remains alive. */
            pcb[index].parent_pid = pcb[0].used && !pcb[0].zombie ? pcb[0].pid : 0;
        }
    }
}

int proc_exec(const char *filename, char *const argv[], char *const envp[])
{
    /* Stage the new context on its own kernel stack. Neither the old syscall
     * frame nor its argument strings may be clobbered by a failed exec. */
    static PCB image;
    memset(&image, 0, sizeof(image));
    Thread *thread = thread_reserve(&image, NANOS_INITIAL_TID);
    if (thread == NULL)
    {
        return -EAGAIN;
    }

    image.leader = thread;
    int result = context_uload(&image, filename, argv, envp);
    if (result < 0)
    {
        mm_destroy_image(&image);
        thread_discard(thread);
        return result;
    }

    thread_account();
    thread_end_process(current);
    mm_retire(current);
    current->as = image.as;
    current->max_brk = image.max_brk;
    current->tls = image.tls;
    memcpy(current->mappings, image.mappings, sizeof(current->mappings));
    current->next_tid = NANOS_INITIAL_TID + 1;
    current->leader = thread;
    thread->process = current;
    fs_process_exec(&current->files);
    thread_start(thread);
    return 0;
}

void proc_halt(void)
{
    halt(initial_exit_status);
}
