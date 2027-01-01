#include <scheduler.h>

_Static_assert(SCHED_MAX_THREADS <= 64, "each runnable thread needs a bit in its group");

/**
 * @brief Refresh the virtual runtime floor by scanning eligible groups in tie-break order.
 * @return The least-served runnable group, or -1 with the previous floor intact.
 */
static int least_served(Scheduler *scheduler)
{
    int selected = -1;

    // The running thread stays in its ready set. A scan bounded by the PCB
    // limit avoids a second ordered structure for the same small set of groups.
    for (unsigned step = 0; step < SCHED_MAX_GROUPS; step++)
    {
        unsigned i = (scheduler->next_group + step) % SCHED_MAX_GROUPS;
        ScheduleGroup *group = &scheduler->groups[i];

        if (group->ready && (selected < 0 || group->vruntime < scheduler->groups[selected].vruntime))
        {
            selected = (int)i;
        }
    }

    if (selected >= 0)
    {
        scheduler->floor = scheduler->groups[selected].vruntime;
    }

    scheduler->floor_dirty = false;
    return selected;
}

void scheduler_new_group(Scheduler *scheduler, int group)
{
    // A recycled slot has no history. Its first runnable thread joins at
    // the current floor, just as it would in a never-used group.
    scheduler->groups[group] = (ScheduleGroup){0};
}

void scheduler_ready(Scheduler *scheduler, int group, int thread)
{
    ScheduleGroup *entry = &scheduler->groups[group];

    if (entry->ready == 0)
    {
        // Account for service since dispatch once. Threads waking together
        // after idle share a floor, even if the first still owes CPU time.
        if (scheduler->floor_dirty)
        {
            least_served(scheduler);
        }

        if (entry->vruntime < scheduler->floor)
        {
            entry->vruntime = scheduler->floor;
        }
    }

    entry->ready |= UINT64_C(1) << thread;
}

void scheduler_remove(Scheduler *scheduler, int group, int thread)
{
    ScheduleGroup *entry = &scheduler->groups[group];
    entry->ready &= ~(UINT64_C(1) << thread);

    if (entry->ready == 0 && least_served(scheduler) < 0 && entry->vruntime > scheduler->floor)
    {
        scheduler->floor = entry->vruntime;
    }
}

void scheduler_charge(Scheduler *scheduler, int group, uint64_t elapsed_us)
{
    ScheduleGroup *entry = &scheduler->groups[group];
    entry->runtime_us += elapsed_us;

    // Scale everything by four so both weights have an exact integer cost.
    // Charge at least one unit when two reads land in the same microsecond.
    uint64_t cost = elapsed_us == 0 ? 1 : elapsed_us;
    entry->vruntime += group == scheduler->foreground ? cost : 4 * cost;
    scheduler->floor_dirty = true;
}

void scheduler_foreground(Scheduler *scheduler, int group)
{
    if (scheduler->foreground != group)
    {
        scheduler->foreground = group;
        scheduler->focus_pending = true;
    }
}

int scheduler_choose(Scheduler *scheduler, int *selected_group)
{
    const int first = least_served(scheduler);
    if (first < 0)
    {
        return -1;
    }

    // Let a newly focused group handle input on its next runnable turn.
    // Charge the full cost, and require a regular turn before allowing it
    // another early dispatch. Rapid focus changes cannot bypass the floor
    // indefinitely. The optional foreground policy always prefers it.
    int group = first;
    ScheduleGroup *focused = &scheduler->groups[scheduler->foreground];
    if (focused->ready && (scheduler->prefer_foreground || (scheduler->focus_pending && !focused->dispatched_early)))
    {
        group = scheduler->foreground;
    }

    if (group == scheduler->foreground)
    {
        scheduler->focus_pending = false;
    }

    // Rebase all groups together, including sleepers. Starting at 2^60
    // leaves four bits of headroom for groups charged ahead of the floor.
    if (scheduler->floor >= (UINT64_C(1) << 60))
    {
        for (int i = 0; i < SCHED_MAX_GROUPS; i++)
        {
            ScheduleGroup *entry = &scheduler->groups[i];
            entry->vruntime = entry->vruntime > scheduler->floor ? entry->vruntime - scheduler->floor : 0;
        }

        scheduler->floor = 0;
    }

    *selected_group = group;
    scheduler->next_group = (group + 1) % SCHED_MAX_GROUPS;
    ScheduleGroup *entry = &scheduler->groups[group];
    entry->dispatched_early = group != first;
    unsigned index = entry->next_thread;

    // Skip an empty suffix in one step. In particular a group with one
    // runnable thread need not scan every slot on its next dispatch.
    if (!(entry->ready >> index))
    {
        index = 0;
    }

    while (!(entry->ready & (UINT64_C(1) << index)))
    {
        ++index;
    }

    entry->next_thread = (index + 1) % SCHED_MAX_THREADS;
    return (int)index;
}
