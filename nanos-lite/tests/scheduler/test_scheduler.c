#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "scheduler.h"
#include "process_time.h"

static Scheduler scheduler;

static void run(unsigned rounds, unsigned *turns)
{
    for (unsigned step = 0; step < rounds; step++)
    {
        int group;
        int thread = scheduler_choose(&scheduler, &group);
        assert(thread >= 0);
        turns[group]++;
        scheduler_charge(&scheduler, group, 1000);
    }
}

static void test_clock_units(void)
{
    /* A 32-bit microsecond wrap must not reset a millisecond counter. */
    const uint64_t wrap = UINT64_C(1) << 32;
    assert((uint32_t)process_ticks(wrap - 1, 1000) == 4294967);
    assert((uint32_t)process_ticks(wrap, 1000) == 4294967);
    assert((uint32_t)process_ticks(wrap + 704, 1000) == 4294968);
    assert((uint32_t)process_ticks(wrap * 1000, 1000) == 0);

    /* Microsecond clients retain their full unsigned word. */
    assert((uint32_t)process_ticks(wrap - 1, 1) == UINT32_MAX);
    assert((uint32_t)process_ticks(wrap, 1) == 0);
}

static void test_focus(void)
{
    for (int focus = 0; focus < 5; focus++)
    {
        unsigned turns[5] = {0};
        scheduler_foreground(&scheduler, focus);
        run(800, turns);
        for (int group = 0; group < 5; group++)
        {
            assert(turns[group] == (group == focus ? 400u : 100u));
        }
    }
}

static void test_thread_count(void)
{
    unsigned turns[5] = {0};
    unsigned workers[8] = {0};
    for (int i = 5; i < 12; i++)
    {
        scheduler_ready(&scheduler, 0, i);
    }

    for (unsigned step = 0; step < 640; step++)
    {
        int group;
        int thread = scheduler_choose(&scheduler, &group);
        turns[group]++;
        if (group == 0)
        {
            assert(thread == 0 || (thread >= 5 && thread < 12));
            workers[thread == 0 ? 0 : thread - 4]++;
        }

        scheduler_charge(&scheduler, group, 10);
    }

    assert(turns[0] == 80 && turns[1] == 80 && turns[4] == 320);
    for (int i = 0; i < 8; i++)
    {
        assert(workers[i] == 10);
    }

    for (int i = 5; i < 12; i++)
    {
        scheduler_remove(&scheduler, 0, i);
    }
}

static void test_sleep(void)
{
    unsigned turns[5] = {0};
    scheduler_remove(&scheduler, 4, 4);
    run(4000, turns);
    assert(turns[0] == 1000 && turns[4] == 0);

    scheduler_ready(&scheduler, 4, 4);
    memset(turns, 0, sizeof(turns));
    run(80, turns);
    assert(turns[4] == 40 && turns[3] == 10);

    for (int i = 0; i < 5; i++)
    {
        scheduler_remove(&scheduler, i, i);
    }

    int group;
    assert(scheduler_choose(&scheduler, &group) == -1);
    scheduler_ready(&scheduler, 3, SCHED_MAX_THREADS - 1);
    assert(scheduler_choose(&scheduler, &group) == SCHED_MAX_THREADS - 1);
    assert(group == 3);
}

static void test_simultaneous_wake(void)
{
    /* Both groups sleep until the same deadline. The first one visited
     * during wake-up must not set a new floor before either has run. */
    for (int first = 0; first < 2; ++first)
    {
        Scheduler s = {0};
        scheduler_ready(&s, 0, 0);
        scheduler_ready(&s, 1, 1);
        scheduler_charge(&s, 0, 10000);
        scheduler_remove(&s, 0, 0);
        scheduler_charge(&s, 1, 10);
        scheduler_remove(&s, 1, 1);
        assert(s.floor == 40);

        scheduler_ready(&s, first, first);
        scheduler_ready(&s, 1 - first, 1 - first);
        int group;
        assert(scheduler_choose(&s, &group) == 1 && group == 1);
        assert(s.groups[0].vruntime == 10000 && s.groups[1].vruntime == 40);

        /* The running group has now received more service. A new arrival
         * must join at the updated floor even before the next dispatch. */
        scheduler_charge(&s, 1, 100);
        scheduler_ready(&s, 2, 2);
        assert(s.groups[2].vruntime == 440);
    }
}

static void test_sparse_round_robin(void)
{
    Scheduler s = {0};
    int group;
    scheduler_ready(&s, 0, 0);
    scheduler_ready(&s, 0, 31);
    scheduler_ready(&s, 0, 63);
    assert(scheduler_choose(&s, &group) == 0);
    assert(scheduler_choose(&s, &group) == 31);
    assert(scheduler_choose(&s, &group) == 63);
    assert(scheduler_choose(&s, &group) == 0);

    scheduler_remove(&s, 0, 63);
    scheduler_remove(&s, 0, 0);
    assert(scheduler_choose(&s, &group) == 31);
    assert(scheduler_choose(&s, &group) == 31);
    scheduler_ready(&s, 0, 32);
    assert(scheduler_choose(&s, &group) == 32);
    assert(scheduler_choose(&s, &group) == 31);
}

static void test_variable_slices(void)
{
    /* A short-running group that yields frequently must pay for its service,
     * while a long-running group's extra time must delay its next dispatch. */
    Scheduler s = {0};
    scheduler_ready(&s, 0, 0);
    scheduler_ready(&s, 1, 1);
    for (int i = 0; i < 4010; i++)
    {
        int group;
        int thread = scheduler_choose(&s, &group);
        assert(thread == group);
        scheduler_charge(&s, group, group ? 400 : 1);
    }

    assert(s.groups[0].runtime_us >= 4000 && s.groups[0].runtime_us <= 4010);
    assert(s.groups[1].runtime_us >= 800 && s.groups[1].runtime_us <= 1200);
}

static void test_rebase_and_rapid_focus(void)
{
    Scheduler s = {0};
    const uint64_t near_limit = UINT64_C(1) << 60;
    s.floor = near_limit;
    scheduler_ready(&s, 0, 0);
    scheduler_ready(&s, 1, 1);
    scheduler_ready(&s, 2, 2);
    scheduler_remove(&s, 2, 2);
    scheduler_charge(&s, 0, 20);

    int group;
    assert(scheduler_choose(&s, &group) == 1);
    assert(s.floor == 0 && s.groups[0].vruntime == 20 && s.groups[2].vruntime == 0);

    for (int i = 0; i < 4000; ++i)
    {
        scheduler_foreground(&s, i % 2);
        assert(scheduler_choose(&s, &group) >= 0);
        scheduler_charge(&s, group, 10);
    }

    /* Neither changing focus nor waking a long sleeper resets the debt
     * accumulated by another group while it was in the foreground. */
    assert(s.groups[0].runtime_us >= 7990 && s.groups[1].runtime_us >= 7990);
    scheduler_ready(&s, 2, 2);
    assert(s.groups[2].vruntime == s.floor);
}

static void test_group_reuse(void)
{
    Scheduler s = {0};
    scheduler_ready(&s, 0, 0);
    scheduler_ready(&s, 1, 1);
    scheduler_charge(&s, 0, 1200);
    scheduler_charge(&s, 1, 20000);
    scheduler_remove(&s, 1, 1);

    /* Only a new application should forget a retired owner's debt. A
     * wake-up in the same application must still pay it. */
    scheduler_ready(&s, 1, 1);
    assert(s.groups[1].vruntime == 80000);
    scheduler_remove(&s, 1, 1);
    scheduler_new_group(&s, 1);
    scheduler_ready(&s, 1, 7);
    assert(s.groups[1].runtime_us == 0 && s.groups[1].vruntime == 1200);
    assert(s.groups[1].ready == (UINT64_C(1) << 7));
}

static void test_focus_response(void)
{
    Scheduler s = {0};
    for (int i = 0; i < 5; ++i)
    {
        scheduler_ready(&s, i, i);
    }

    /* A former background group may just have finished an expensive
     * turn. Give it a chance to process input while retaining its debt. */
    scheduler_charge(&s, 1, 1000);
    scheduler_foreground(&s, 1);
    int group;
    assert(scheduler_choose(&s, &group) == 1);
    scheduler_charge(&s, 1, 1000);
    assert(s.groups[1].vruntime == 5000);

    scheduler_foreground(&s, 2);
    assert(scheduler_choose(&s, &group) == 2);
    scheduler_charge(&s, 2, 1000);
    scheduler_foreground(&s, 1);
    assert(scheduler_choose(&s, &group) != 1);

    /* Change focus every turn. The other three groups must make progress
     * and the cost of an early dispatch must remain bounded. */
    for (int i = 0; i < 10000; ++i)
    {
        scheduler_foreground(&s, 1 + i % 2);
        assert(scheduler_choose(&s, &group) >= 0);
        scheduler_charge(&s, group, 1000);
    }

    for (int i = 0; i < 5; ++i)
    {
        assert(s.groups[i].runtime_us > 0);
        assert(s.groups[i].vruntime >= s.floor && s.groups[i].vruntime - s.floor <= 5000);
    }
}

static void test_sleeping_focus(void)
{
    Scheduler s = {0};
    scheduler_ready(&s, 0, 0);
    scheduler_ready(&s, 1, 1);
    scheduler_charge(&s, 1, 1000);
    scheduler_remove(&s, 1, 1);
    scheduler_foreground(&s, 1);

    /* A blocked application cannot run merely because it received focus.
     * Keep its first turn pending until the event it needs arrives. */
    int group;
    assert(scheduler_choose(&s, &group) == 0);
    scheduler_charge(&s, 0, 100);
    scheduler_ready(&s, 1, 1);
    assert(scheduler_choose(&s, &group) == 1);
    scheduler_charge(&s, 1, 100);
    assert(scheduler_choose(&s, &group) == 0);
}

static void test_foreground_preference(void)
{
    Scheduler s = {.prefer_foreground = true};
    scheduler_ready(&s, 0, 0);
    scheduler_ready(&s, 1, 1);
    int group;
    scheduler_charge(&s, 0, 10);
    assert(scheduler_choose(&s, &group) == 0);

    /* The diagnostic policy must not deadlock a sleeping foreground
     * waiting for a pipe owned by the background. */
    scheduler_remove(&s, 0, 0);
    assert(scheduler_choose(&s, &group) == 1);
}

int main(void)
{
    for (int group = 0; group < 5; group++)
    {
        scheduler_ready(&scheduler, group, group);
    }

    test_clock_units();
    test_focus();
    test_thread_count();
    test_sleep();
    test_simultaneous_wake();
    test_sparse_round_robin();
    test_variable_slices();
    test_rebase_and_rapid_focus();
    test_group_reuse();
    test_focus_response();
    test_sleeping_focus();
    test_foreground_preference();
    puts("group scheduler tests passed");
    return 0;
}
