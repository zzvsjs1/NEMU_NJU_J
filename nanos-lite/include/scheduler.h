/// @file
/// @brief Weighted service between groups and round-robin dispatch within each group.

#pragma once

#include <stdbool.h>
#include <stdint.h>

enum
{
    SCHED_MAX_GROUPS = 20,  ///< One group per PCB slot, even though fork shares a group.
    SCHED_MAX_THREADS = 64, ///< One ready or waiting bit per system-wide thread slot.
};

#ifdef NANOS_SCHED_STATS
/// Accumulated intervals and events for one thread or a group of threads.
typedef struct
{
    uint64_t ready_wait_us; ///< Time spent runnable between dispatches, measured on the CPU clock.
    uint64_t max_ready_us;  ///< Longest single interval waiting for dispatch.
    uint64_t blocked_us;    ///< Elapsed uptime across completed blocking intervals.
    uint64_t dispatches;    ///< Selections, including immediate reselection of the same thread.
    uint64_t blocks;        ///< Transitions from runnable to blocked.
    uint64_t retries;       ///< Re-entered syscalls after wake-up.
} ScheduleCounters;
#endif

/// Service history shared by an application and its forked children.
typedef struct
{
    uint64_t ready;        ///< One bit per runnable slot, including the running thread.
    uint64_t vruntime;     ///< Weighted CPU cost used to compare runnable groups.
    uint64_t runtime_us;   ///< Unweighted CPU time charged to the group.
    unsigned next_thread;  ///< Starting slot for the next round-robin scan.
    bool dispatched_early; ///< Last dispatch overrode the normal least-served selection.
#ifdef NANOS_SCHED_STATS
    ScheduleCounters completed; ///< Counters retained after threads leave the live set.
#endif
} ScheduleGroup;

/// Scheduler state for the single CPU. Thread indices refer to global slots.
typedef struct
{
    /// Service history indexed by scheduling group ID.
    ScheduleGroup groups[SCHED_MAX_GROUPS];
    uint64_t floor;         ///< Minimum virtual runtime used when an empty group becomes runnable.
    unsigned next_group;    ///< First candidate when breaking ties between equally served groups.
    int foreground;         ///< Group charged one unit per CPU microsecond while others pay four.
    bool prefer_foreground; ///< Always dispatch the foreground group when runnable.
    bool floor_dirty;       ///< A charge since the last scan may have advanced the floor.
    bool focus_pending;     ///< The newly focused group has yet to run.
} Scheduler;

/**
 * @brief Clear the service history of a newly assigned group slot.
 * @pre No runnable thread still belongs to the previous occupant.
 */
void scheduler_new_group(Scheduler *scheduler, int group);

/**
 * @brief Add a global thread slot to a group's ready bitmap.
 * @note On reactivation, clamp virtual runtime to the floor so idle time earns no credit.
 */
void scheduler_ready(Scheduler *scheduler, int group, int thread);

/** @brief Remove a thread and preserve the service floor if the CPU becomes idle. */
void scheduler_remove(Scheduler *scheduler, int group, int thread);

/**
 * @brief Charge service using the foreground weight in effect for this interval.
 * @param scheduler State of the CPU that ran the group.
 * @param group Group that received CPU time.
 * @param elapsed_us Measured CPU time. Even a zero-length sample incurs a minimum virtual cost.
 */
void scheduler_charge(Scheduler *scheduler, int group, uint64_t elapsed_us);

/** @brief Record a focus change without resetting either group's service history. */
void scheduler_foreground(Scheduler *scheduler, int group);

/**
 * @brief Select a group by weighted service and a thread by round robin.
 * @param scheduler Scheduler whose selection cursors will advance.
 * @param[out] selected_group Receives the chosen group ID only when a thread is selected.
 * @return Global thread slot, or -1 if no group is runnable.
 */
int scheduler_choose(Scheduler *scheduler, int *selected_group);
