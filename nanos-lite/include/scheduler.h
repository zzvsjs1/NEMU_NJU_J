#pragma once

#include <stdbool.h>
#include <stdint.h>

enum
{
    /* Provision a group for every PCB slot, even though fork shares a group. */
    SCHED_MAX_GROUPS = 20,
    /* The ready and waiting bitmaps use one bit per system-wide thread slot. */
    SCHED_MAX_THREADS = 64,
};

#ifdef NANOS_SCHED_STATS
typedef struct
{
    uint64_t ready_wait_us;
    uint64_t max_ready_us;
    uint64_t blocked_us;
    uint64_t dispatches;
    uint64_t blocks;
    uint64_t retries;
} ScheduleCounters;
#endif

typedef struct
{
    uint64_t ready;
    uint64_t vruntime;
    uint64_t runtime_us;
    unsigned next_thread;
    bool dispatched_early;
#ifdef NANOS_SCHED_STATS
    ScheduleCounters completed;
#endif
} ScheduleGroup;

typedef struct
{
    ScheduleGroup groups[SCHED_MAX_GROUPS];
    uint64_t floor;
    unsigned next_group;
    int foreground;
    bool prefer_foreground;
    bool floor_dirty;
    bool focus_pending;
} Scheduler;

void scheduler_new_group(Scheduler *scheduler, int group);
void scheduler_ready(Scheduler *scheduler, int group, int thread);
void scheduler_remove(Scheduler *scheduler, int group, int thread);
void scheduler_charge(Scheduler *scheduler, int group, uint64_t elapsed_us);
void scheduler_foreground(Scheduler *scheduler, int group);
int scheduler_choose(Scheduler *scheduler, int *selected_group);
