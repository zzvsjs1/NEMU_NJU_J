#include <thread.h>
#include <errno.h>

#ifdef NANOS_NET
#include <net.h>
#endif

_Static_assert(PGSIZE == NANOS_THREAD_PAGE_SIZE, "kernel and Navy page sizes must match");
_Static_assert(SCHED_MAX_THREADS == NANOS_THREAD_LIMIT, "thread ABI and scheduler capacity must match");

// Kernel stacks are never allocated from a process address space. A dying
// thread may release its user mappings in a trap, but still needs its kernel
// stack until AM has returned through the next thread's Context.
static Thread threads[SCHED_MAX_THREADS];
static uint8_t stacks[SCHED_MAX_THREADS][STACK_SIZE] PG_ALIGN;
static uint8_t idle_stack[STACK_SIZE] PG_ALIGN;
static Thread idle;
static Scheduler scheduler;
static uint64_t waiting;       // Global slot bits for blocked threads only.
static uint64_t dispatched_at; // CPU clock at dispatch or the most recent accounting boundary.
static unsigned live;          // Runnable and blocked threads across all processes, excluding idle.
static uint64_t switches;
static uint64_t idle_us;

Thread *current_thread;
PCB *current;

/** @brief Read the CPU clock used for charging service and measuring ready time. */
static uint64_t cpu_time(void)
{
    return io_read(AM_TIMER_CPUTIME).us;
}

#ifdef NANOS_SCHED_STATS
static uint64_t scheduler_us;
static uint64_t focused_at;

/** @brief Merge completed intervals, preserving the longest individual ready wait. */
static void accumulate(ScheduleCounters *total, const ScheduleCounters *sample)
{
    total->ready_wait_us += sample->ready_wait_us;
    total->blocked_us += sample->blocked_us;
    total->dispatches += sample->dispatches;
    total->blocks += sample->blocks;
    total->retries += sample->retries;
    if (sample->max_ready_us > total->max_ready_us)
    {
        total->max_ready_us = sample->max_ready_us;
    }
}

/** @brief Close any outstanding blocked interval and transfer this thread's totals to its group. */
static void report_thread(Thread *thread)
{
    if (thread->state == THREAD_BLOCKED)
    {
        thread->counters.blocked_us += io_read(AM_TIMER_UPTIME).us - thread->blocked_since_us;
    }

    accumulate(&scheduler.groups[thread->process->group].completed, &thread->counters);
    printf("SCHED THREAD pid=%d tid=%d group=%d cpu_us=%llu ready_us=%llu max_ready_us=%llu blocked_us=%llu "
           "dispatches=%llu blocks=%llu retries=%llu allocated_pages=%lu released_pages=%lu\n",
           thread->process->pid, thread->tid, thread->process->group, (unsigned long long)thread->runtime_us,
           (unsigned long long)thread->counters.ready_wait_us, (unsigned long long)thread->counters.max_ready_us,
           (unsigned long long)thread->counters.blocked_us, (unsigned long long)thread->counters.dispatches,
           (unsigned long long)thread->counters.blocks, (unsigned long long)thread->counters.retries, (unsigned long)thread->allocated_pages,
           (unsigned long)thread->released_pages);
}

/**
 * @brief Sample live and completed threads without double-counting reused slots.
 * @param final Force a last sample even if the reporting interval has not elapsed.
 */
static void report_scheduler(bool final)
{
    static uint64_t last_report;
    const uint64_t now = io_read(AM_TIMER_UPTIME).us;
    // Limit serial traces to one sample per second of uptime, except at exit.
    if (!final && now - last_report < 1000000)
    {
        return;
    }

    last_report = now;
    printf("SCHED %s at_us=%llu focus=%d switches=%llu idle_us=%llu scheduler_us=%llu free_pages=%lu peak_pages=%lu\n", final ? "FINAL" : "SAMPLE",
           (unsigned long long)now, scheduler.foreground, (unsigned long long)switches, (unsigned long long)idle_us, (unsigned long long)scheduler_us,
           (unsigned long)free_page_count(), (unsigned long)peak_page_count());

    for (int i = 0; i < SCHED_MAX_GROUPS; i++)
    {
        const ScheduleGroup *group = &scheduler.groups[i];
        if (group->runtime_us || group->ready)
        {
            // Count each thread once, including exited threads whose slots
            // have already been reused. Keep this scan off the hot path.
            ScheduleCounters totals = group->completed;
            for (int j = 0; j < SCHED_MAX_THREADS; j++)
            {
                const Thread *thread = &threads[j];
                if ((thread->state == THREAD_RUNNABLE || thread->state == THREAD_BLOCKED) && thread->process->group == i)
                {
                    accumulate(&totals, &thread->counters);
                }
            }

            printf("SCHED GROUP group=%d cpu_us=%llu ready=0x%llx ready_us=%llu max_ready_us=%llu blocked_us=%llu "
                   "dispatches=%llu blocks=%llu retries=%llu\n",
                   i, (unsigned long long)group->runtime_us, (unsigned long long)group->ready, (unsigned long long)totals.ready_wait_us,
                   (unsigned long long)totals.max_ready_us, (unsigned long long)totals.blocked_us, (unsigned long long)totals.dispatches,
                   (unsigned long long)totals.blocks, (unsigned long long)totals.retries);
        }
    }
}
#endif

/** @brief Keep timer interrupts enabled while no application thread can run. */
static void idle_loop(void *unused)
{
    (void)unused;
    iset(true);

    // NEMU uses a host virtual timer. A host sleep would stop the very
    // interrupt that needs to wake this CPU for I/O or a timer deadline.
    for (;;)
    {
        asm volatile("" ::: "memory");
    }
}

void thread_init_idle(void)
{
#ifdef NANOS_PREFER_FOREGROUND
    scheduler.prefer_foreground = true;
#endif

    idle.kernel_stack = (Area){idle_stack, idle_stack + sizeof(idle_stack)};
    idle.cp = kcontext(idle.kernel_stack, idle_loop, NULL);
}

/**
 * @brief Find a process-local TID, including an exited thread awaiting join.
 * @return The occupied slot or NULL if the TID is unknown in this process.
 */
static Thread *lookup(PCB *process, int tid)
{
    for (int i = 0; i < SCHED_MAX_THREADS; i++)
    {
        Thread *thread = &threads[i];
        if (thread->process == process && thread->tid == tid && thread->state != THREAD_UNUSED)
        {
            return thread;
        }
    }

    return NULL;
}

Thread *thread_reserve(PCB *process, int tid)
{
    for (int i = 0; i < SCHED_MAX_THREADS; i++)
    {
        Thread *thread = &threads[i];
        // Exit may already have discarded the slot while this trap still uses its stack.
        if (thread->state == THREAD_UNUSED && thread != current_thread)
        {
            *thread = (Thread){
                .process = process,
                .tid = tid,
                .state = THREAD_STARTING,
                .initial_cancel_state = NANOS_CANCEL_ENABLE,
                .kernel_stack = {stacks[i], stacks[i] + STACK_SIZE},
            };
            return thread;
        }
    }

    return NULL;
}

/** @brief Publish a reserved or woken slot after clearing its waiting bit. */
static void make_ready(Thread *thread)
{
    const int index = (int)(thread - threads);
    waiting &= ~(UINT64_C(1) << index);
    thread->state = THREAD_RUNNABLE;
#ifdef NANOS_SCHED_STATS
    thread->ready_since_us = cpu_time();
#endif
    scheduler_ready(&scheduler, thread->process->group, index);
}

void thread_start(Thread *thread)
{
    assert(thread->state == THREAD_STARTING && thread->cp != NULL);
    thread->process->live_threads++;
    live++;
    make_ready(thread);
}

void thread_account(void)
{
    if (current_thread == NULL)
    {
        return;
    }

    uint64_t now = cpu_time();
    uint64_t elapsed = now > dispatched_at ? now - dispatched_at : 0;
    dispatched_at = now;

    if (current_thread == &idle)
    {
        idle_us += elapsed;
    }
    else if (current_thread->state == THREAD_RUNNABLE)
    {
#ifdef NANOS_SCHED_STATS
        current_thread->runtime_us += elapsed;
#endif
        current->runtime_us += elapsed;
        scheduler_charge(&scheduler, current->group, elapsed);
    }
}

int foreground_group_id(void)
{
    return scheduler.foreground;
}

void thread_new_group(int group)
{
    thread_account();
    assert(scheduler.groups[group].ready == 0);
    scheduler_new_group(&scheduler, group);
}

void thread_change_focus(int group)
{
    // Settle the running segment at its old price. Switching focus must not
    // retroactively change a group's service or reset its virtual runtime.
    thread_account();
    scheduler_foreground(&scheduler, group);
#ifdef NANOS_SCHED_STATS
    focused_at = io_read(AM_TIMER_UPTIME).us;
#endif
}

void thread_cancel_io(Thread *thread)
{
#ifdef NANOS_NET
    thread->net_deadline_us = 0;
    if (thread->net_lookup != NULL)
    {
        net_lookup_release(thread->net_lookup);
        thread->net_lookup = NULL;
    }
#else
    (void)thread;
#endif
}

/**
 * @brief Withdraw a live thread from scheduling and release its network state.
 * @pre The thread is runnable or blocked. Its caller selects the final slot state.
 */
static void leave_live_set(Thread *thread)
{
#ifdef NANOS_SCHED_STATS
    report_thread(thread);
#endif

    const int index = (int)(thread - threads);
    if (thread->state == THREAD_RUNNABLE)
    {
        scheduler_remove(&scheduler, thread->process->group, index);
    }

    waiting &= ~(UINT64_C(1) << index);
    thread_cancel_io(thread);
    thread->process->live_threads--;
    live--;
    if (thread->process->leader == thread)
    {
        thread->process->leader = NULL;
    }
}

void thread_discard(Thread *thread)
{
    if (thread->state == THREAD_RUNNABLE || thread->state == THREAD_BLOCKED)
    {
        leave_live_set(thread);
    }

    thread->state = THREAD_UNUSED;
    thread->process = NULL;
}

void thread_end_process(PCB *process)
{
    // The image teardown owns all remaining user stacks and TLS mappings.
    // Do not also unmap them one by one through the ordinary join path.
    for (int i = 0; i < SCHED_MAX_THREADS; i++)
    {
        Thread *thread = &threads[i];
        if (thread->process == process)
        {
            thread_discard(thread);
        }
    }
}

int thread_create(const NanosThreadCreate *request)
{
    // The low four address bits must be clear for a 16-byte aligned user stack base.
    if (request->version != NANOS_THREAD_VERSION || request->size != sizeof(*request) || request->reserved != 0 ||
        (request->flags & ~NANOS_THREAD_DETACHED) != 0 || request->entry % NANOS_ENTRY_ALIGNMENT || request->entry > UINTPTR_MAX ||
        request->argument > UINTPTR_MAX || request->stack > UINTPTR_MAX || request->stack_size > SIZE_MAX || request->guard_size > SIZE_MAX ||
        (request->stack & 15) != 0 || (request->stack_size != 0 && request->stack_size < NANOS_THREAD_STACK_MIN))
    {
        return -EINVAL;
    }

    const size_t size = request->stack_size ? (size_t)request->stack_size : NANOS_THREAD_STACK_DEFAULT;

    if (!user_buffer_valid(request->entry, NANOS_ENTRY_ALIGNMENT, MMAP_READ) ||
        (request->stack && !user_buffer_valid(request->stack, size, MMAP_WRITE)))
    {
        return -EFAULT;
    }

    if (current->next_tid == INT32_MAX)
    {
        return -EAGAIN;
    }

    Thread *thread = thread_reserve(current, current->next_tid);
    if (thread == NULL)
    {
        return -EAGAIN;
    }

#ifdef NANOS_SCHED_STATS
    const size_t before = free_page_count();
#endif
    int result = mm_thread_allocate(current, &thread->memory, request->stack, size, request->guard_size);
    if (result < 0)
    {
        thread_discard(thread);
        return result == -ENOMEM ? -EAGAIN : result;
    }

#ifdef NANOS_SCHED_STATS
    thread->allocated_pages = before - free_page_count();
#endif
    thread->detached = (request->flags & NANOS_THREAD_DETACHED) != 0;
    thread->cp = ucontext(&current->as, thread->kernel_stack, (void *)(uintptr_t)request->entry);
    uintptr_t top = thread->memory.stack + thread->memory.stack_size;
    ucontext_thread(thread->cp, current_thread->cp, top, (uintptr_t)request->argument);
    current->next_tid++;
    thread_start(thread);
    return thread->tid;
}

int thread_exit(uintptr_t value)
{
    if (current->live_threads == 1)
    {
        // The runtime still needs this thread's TLS for atexit and stdio.
        // It will finish the process via SYS_exit after running them.
        return 1;
    }

    Thread *thread = current_thread;
    thread_account();
#ifdef NANOS_SCHED_STATS
    const size_t before = free_page_count();
#endif
    mm_thread_release(current, &thread->memory);
#ifdef NANOS_SCHED_STATS
    thread->released_pages = free_page_count() - before;
#endif
    leave_live_set(thread);
    thread->result = value;
    thread->state = THREAD_ZOMBIE;

    if (thread->detached)
    {
        thread_discard(thread);
    }

    return 0;
}

/** @brief Follow blocked joins to check whether claiming the target would close a cycle. */
static bool join_would_deadlock(Thread *target)
{
    // Accepted joins form acyclic chains. Follow only blocked joins, since
    // a cancelled waiter can be runnable before its retry clears the claim.
    // Each claim keeps its target available until the join is resolved.
    while (target->state == THREAD_BLOCKED && target->wait.kind == WAIT_JOIN)
    {
        target = lookup(current, (int)target->wait.key);
        assert(target != NULL);
    }

    return target == current_thread;
}

int thread_join(int tid, uintptr_t *value)
{
    Thread *other = lookup(current, tid);
    if (other == NULL)
    {
        return -ESRCH;
    }

    if (join_would_deadlock(other))
    {
        return -EDEADLK;
    }

    if (other->detached || (other->joiner && other->joiner != current_thread->tid))
    {
        return -EINVAL;
    }

    if (value != NULL && !user_buffer_valid((uintptr_t)value, sizeof(*value), MMAP_WRITE))
    {
        other->joiner = 0;
        return -EFAULT;
    }

    if (other->state == THREAD_ZOMBIE)
    {
        if (value != NULL)
        {
            memcpy(value, &other->result, sizeof(*value));
        }

        thread_discard(other);
        return 0;
    }

    // Keep the claim through wake-up so a competing join or detach cannot reap
    // the result before this caller runs again. Cancellation releases the claim.
    other->joiner = current_thread->tid;
    thread_block(WAIT_JOIN, tid, 0, true);
    return -EAGAIN;
}

int thread_detach(int tid)
{
    Thread *other = lookup(current, tid);
    if (other == NULL)
    {
        return -ESRCH;
    }

    if (other->detached || other->joiner)
    {
        return -EINVAL;
    }

    other->detached = true;
    if (other->state == THREAD_ZOMBIE)
    {
        thread_discard(other);
    }

    return 0;
}

void thread_block(WaitKind kind, uintptr_t key, uint64_t deadline_us, bool cancellable)
{
    Thread *thread = current_thread;
    assert(thread->state == THREAD_RUNNABLE);

    // Removing the final runnable thread also fixes the floor seen after
    // idle. Include this whole segment in the floor before removing it.
    thread_account();
    thread->wait.kind = kind;
    thread->wait.key = key;
    thread->wait.deadline_us = deadline_us;
    thread->wait.cancellable = cancellable;
    thread->wait.restarting = false;
#ifdef NANOS_SCHED_STATS
    thread->blocked_since_us = io_read(AM_TIMER_UPTIME).us;
    thread->counters.blocks++;
#endif
    thread->state = THREAD_BLOCKED;
    const int index = (int)(thread - threads);
    scheduler_remove(&scheduler, current->group, index);
    waiting |= UINT64_C(1) << index;
}

/**
 * @brief Complete a simple wait or arrange for a blocked syscall to retry.
 * @param thread Blocked thread, possibly in a different address space.
 * @param result Saved return value for a sleep or word wait. Restarted calls compute their own result.
 */
static void wake(Thread *thread, int result)
{
    assert(thread->state == THREAD_BLOCKED);
#ifdef NANOS_SCHED_STATS
    thread->counters.blocked_us += io_read(AM_TIMER_UPTIME).us - thread->blocked_since_us;
#endif

    if (thread->wait.kind == WAIT_SLEEP || thread->wait.kind == WAIT_WORD)
    {
        // A futex or sleep has no user buffer to revisit. Its saved frame
        // already points past the trap and can be completed in any address space.
        thread->cp->GPRx = (uintptr_t)result;
        thread->wait.kind = WAIT_NONE;
    }
    else
    {
        // Other calls have saved their original trap instruction and arguments.
        // Only the original address space can safely copy out a result.
        thread->wait.restarting = true;
    }

    make_ready(thread);
}

/**
 * @brief Locate the cancellation flag, using the kernel copy until the runtime binds TLS.
 * @pre Access a bound word only while the owning address space is active.
 */
static volatile uint32_t *cancel_flag(Thread *thread)
{
    return thread->memory.cancel_word ? thread->memory.cancel_word : &thread->initial_cancel_state;
}

bool thread_cancelled(void)
{
    return current_thread != NULL && current_thread->cancel_pending && *cancel_flag(current_thread) == NANOS_CANCEL_ENABLE;
}

int thread_cancel(int tid)
{
    Thread *other = lookup(current, tid);
    if (other == NULL || other->state == THREAD_ZOMBIE)
    {
        return -ESRCH;
    }

    other->cancel_pending = true;
    if (other->state == THREAD_BLOCKED && other->wait.cancellable && *cancel_flag(other) == NANOS_CANCEL_ENABLE)
    {
        wake(other, -ECANCELED);
    }

    return 0;
}

/**
 * @brief Bind the cancellation state once to a word in the caller's static TLS.
 * @return Zero on success, -EBUSY on a second bind or a negative validation error.
 */
static int bind_cancel_flag(uintptr_t address, size_t size)
{
    if (size != sizeof(uint32_t) || address % _Alignof(uint32_t) != 0)
    {
        return -EINVAL;
    }

    // VM_THREAD protects this mapping from munmap for the entire lifetime
    // of the thread. Exclude its stack, guard and the page's tail padding.
    ThreadMemory *memory = &current_thread->memory;
    const size_t bytes = current->tls.memory_size;
    if (!memory->pointer || address < memory->pointer || bytes < size || address - memory->pointer > bytes - size)
    {
        return -EFAULT;
    }

    if (memory->cancel_word)
    {
        return -EBUSY;
    }

    memory->cancel_word = (volatile uint32_t *)address;
    *memory->cancel_word = current_thread->initial_cancel_state;
    return 0;
}

int thread_cancel_state(uintptr_t state, uintptr_t address, size_t size)
{
    if (state == NANOS_CANCEL_BIND)
    {
        return bind_cancel_flag(address, size);
    }

    if (state == NANOS_CANCEL_PENDING)
    {
        return thread_cancelled();
    }

    if (state != NANOS_CANCEL_ENABLE && state != NANOS_CANCEL_DISABLE)
    {
        return -EINVAL;
    }

    volatile uint32_t *flag = cancel_flag(current_thread);
    bool previous = *flag == NANOS_CANCEL_ENABLE;
    *flag = state;
    return previous;
}

void thread_cancel_wait(void)
{
    if (current_thread->wait.kind == WAIT_JOIN)
    {
        Thread *target = lookup(current, (int)current_thread->wait.key);
        if (target != NULL && target->joiner == current_thread->tid)
        {
            target->joiner = 0;
        }
    }

    thread_cancel_io(current_thread);
    current_thread->wait.kind = WAIT_NONE;
    current_thread->wait.restarting = false;
}

int thread_wait_word(const NanosFutexWait *request)
{
    // Both wait and wake use a four-byte aligned uint32_t, even on 64-bit targets.
    if (request->version != NANOS_THREAD_VERSION || request->size != sizeof(*request) || (request->flags & ~NANOS_FUTEX_CANCELLABLE) != 0 ||
        request->address > UINTPTR_MAX || (request->address & 3) != 0)
    {
        return -EINVAL;
    }

    uintptr_t address = request->address;
    if (!user_buffer_valid(address, sizeof(uint32_t), MMAP_READ))
    {
        return -EFAULT;
    }

    bool cancellable = (request->flags & NANOS_FUTEX_CANCELLABLE) != 0;
    if (cancellable && thread_cancelled())
    {
        return -ECANCELED;
    }

    // No guest execution can occur between comparison and registration.
    // A wake has no stored credit. The producer must publish the changed
    // word before waking so a late waiter can see the mismatch.
    if (*(volatile const uint32_t *)address != request->expected)
    {
        return -EAGAIN;
    }

    if (request->deadline_us && io_read(AM_TIMER_UPTIME).us >= request->deadline_us)
    {
        return -ETIMEDOUT;
    }

    thread_block(WAIT_WORD, address, request->deadline_us, cancellable);
    return 0;
}

int thread_wake_word(uintptr_t address, int maximum)
{
    if ((address & 3) != 0 || maximum < 0)
    {
        return -EINVAL;
    }

    if (!user_buffer_valid(address, sizeof(uint32_t), MMAP_READ))
    {
        return -EFAULT;
    }

    int count = 0;
    for (int i = 0; i < SCHED_MAX_THREADS && count < maximum; i++)
    {
        Thread *thread = &threads[i];
        if (thread->process == current && thread->state == THREAD_BLOCKED && thread->wait.kind == WAIT_WORD && thread->wait.key == address)
        {
            wake(thread, 0);
            count++;
        }
    }

    return count;
}

void thread_service_waits(uint64_t now)
{
    // Snapshot only blocked slots. The single CTE dispatcher serialises this
    // scan with close, wake, cancellation and timer delivery. No queue node can
    // outlive its thread, even for a poll registered on multiple objects.
    uint64_t pending = waiting;
    for (int i = 0; pending; i++, pending >>= 1)
    {
        if (!(pending & 1))
        {
            continue;
        }

        Thread *thread = &threads[i];
        ThreadWait *wait = &thread->wait;
        // A word wait reports expiry here. Restarted calls check their own
        // deadline and decide what to return after revalidating user memory.
        if (wait->deadline_us && now >= wait->deadline_us)
        {
            wake(thread, wait->kind == WAIT_WORD ? -ETIMEDOUT : 0);
            continue;
        }

        switch (wait->kind)
        {
        case WAIT_JOIN:
        {
            Thread *target = lookup(thread->process, (int)wait->key);
            if (target == NULL || target->state == THREAD_ZOMBIE)
            {
                wake(thread, 0);
            }
            break;
        }

        case WAIT_CHILD:
            if (!proc_child_pending(thread->process, (int)wait->key))
            {
                wake(thread, 0);
            }
            break;

        case WAIT_IO:
        case WAIT_POLL:
            if (wait_io_ready(thread))
            {
                wake(thread, 0);
            }
            break;

#ifdef NANOS_NET
        case WAIT_DNS:
            if (net_lookup_ready(thread->net_lookup))
            {
                wake(thread, 0);
            }
            break;
#endif

        default:
            break;
        }
    }
}

Context *schedule(Context *prev)
{
    if (current_thread != NULL)
    {
        current_thread->cp = prev;
        thread_account();
#ifdef NANOS_SCHED_STATS
        current_thread->ready_since_us = dispatched_at;
#endif
        current_thread->reschedule = false;
    }

#ifdef NANOS_SCHED_STATS
    const uint64_t entered = cpu_time();
    report_scheduler(!live);
#endif

    if (!live)
    {
        proc_halt();
    }

    if (waiting)
    {
        thread_service_waits(io_read(AM_TIMER_UPTIME).us);
    }

#ifdef NANOS_SCHED_STATS
    const bool focus_pending = scheduler.focus_pending;
#endif
    int group;
    int index = scheduler_choose(&scheduler, &group);
    Thread *next = index < 0 ? &idle : &threads[index];
    assert(next == &idle || (next->state == THREAD_RUNNABLE && next->process->group == group));
    assert(next->cp != NULL);

    if (current_thread != next)
    {
        switches++;
    }

    // The idle context has no PCB. Switch the descriptor table and saved TLS
    // together so the selected context cannot inherit the previous thread's state.
    current_thread = next;
    current = next->process;
    fs_process_switch(current != NULL ? &current->files : NULL);
    am_switch_tls(next->cp, next->memory.pointer);
    dispatched_at = cpu_time();

#ifdef NANOS_SCHED_STATS
    if (focus_pending && next != &idle && group == scheduler.foreground)
    {
        uint64_t delay = io_read(AM_TIMER_UPTIME).us - focused_at;
        printf("SCHED FOCUS group=%d dispatch_us=%llu\n", group, (unsigned long long)delay);
    }

    scheduler_us += dispatched_at - entered;
    next->counters.dispatches++;
    if (next != &idle)
    {
        uint64_t delay = dispatched_at - next->ready_since_us;
        next->counters.ready_wait_us += delay;
        if (delay > next->counters.max_ready_us)
        {
            next->counters.max_ready_us = delay;
        }
    }
#endif

    return next->cp;
}
