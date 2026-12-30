/* -------------------------------------------------------------------------------
 * Copyright (c) 2018, OLogN Technologies AG
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright
 *       notice, this list of conditions and the following disclaimer in the
 *       documentation and/or other materials provided with the distribution.
 *     * Neither the name of the <organization> nor the
 *       names of its contributors may be used to endorse or promote products
 *       derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL <COPYRIGHT HOLDER> BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 * -------------------------------------------------------------------------------
 *
 * SPDX-License-Identifier: BSD-3-Clause
 * Single-worker C port of the alloc-test size and slot distributions.
 * See README.md for upstream revision and changes.
 */
#include <klib.h>

enum
{
    SLOT_COUNT = 15625, // 5^6, so even the hottest Pareto band has a slot.
    OPERATIONS = 524288,
    ARENA_BYTES = 512 * 1024,
    SNAPSHOT_INTERVAL = 4096,
    SAMPLES = 5
};

static_assert(OPERATIONS % SNAPSHOT_INTERVAL == 0);
static_assert(SLOT_COUNT <= UINT16_MAX);

typedef enum
{
    FIXED,
    UNIFORM,
    PARETO
} Workload;

typedef struct
{
    uint16_t slot;
    uint16_t bytes; // Zero releases the object in this slot.
} Request;

// Trace generation, live-size accounting and driver storage stay outside
// the allocator under test. The trace starts with a half-full working set.
static Request trace[SLOT_COUNT + OPERATIONS];
static void *slots[SLOT_COUNT];
static uint16_t sizes[SLOT_COUNT];
static unsigned setup_count;
static uint32_t state;

static uint32_t draw(void)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

static unsigned pareto_slot(uint32_t roll, uint32_t position)
{
    // Exact integer weights of the six-stage 80/20 model. The hottest
    // band gets 4096/15625 of accesses but only 1/15625 of the slots.
    static const unsigned weights[] = {4096, 6144, 3840, 1280, 240, 24, 1};
    unsigned offset = 0;
    unsigned ticket = roll % SLOT_COUNT;
    for (unsigned i = 0; i < LENGTH(weights); i++)
    {
        unsigned width = weights[LENGTH(weights) - 1 - i];
        if (ticket < weights[i])
        {
            return offset + position % width;
        }

        ticket -= weights[i];
        offset += width;
    }

    panic("invalid Pareto distribution");
}

static unsigned request_size(Workload workload, uint32_t bits)
{
    if (workload == FIXED)
    {
        return 24;
    }

    // alloc-test, max size exponent 10. Trailing zeroes select a size
    // class, then independent upper bits select a size within that class.
    unsigned width = 4;
    for (unsigned value = (bits & 127) + 1; (value & 1) == 0; value >>= 1)
    {
        width *= 2;
    }

    return width + 1 + ((bits >> 7) & (width - 1));
}

static void generate(Workload workload)
{
    state = 41;
    setup_count = 0;
    memset(sizes, 0, sizeof(sizes));
    for (unsigned i = 0; i < SLOT_COUNT; i++)
    {
        if (draw() & 1)
        {
            sizes[i] = request_size(workload, draw());
            trace[setup_count++] = (Request){i, sizes[i]};
        }
    }

    for (unsigned i = 0; i < OPERATIONS; i++)
    {
        uint32_t roll = draw();
        uint32_t position = draw();
        unsigned slot = workload == PARETO ? pareto_slot(roll, position) : position % SLOT_COUNT;
        // Consume a size draw on every step to keep the streams comparable.
        unsigned bytes = request_size(workload, draw());
        sizes[slot] = sizes[slot] ? 0 : bytes;
        trace[setup_count + i] = (Request){slot, sizes[slot]};
    }
}

static void apply(Request event)
{
    if (event.bytes)
    {
        slots[event.slot] = malloc(event.bytes);
        panic_on(!slots[event.slot], "mallocbench ran out of heap");
    }
    else
    {
        free(slots[event.slot]);
        slots[event.slot] = NULL;
    }
}

static void drain(void)
{
    for (unsigned i = 0; i < SLOT_COUNT; i++)
    {
        free(slots[i]);
        slots[i] = NULL;
    }

    KlibHeapStats stats = klib_heap_stats();
    panic_on(stats.free_bytes != stats.largest_free || stats.free_bytes < ARENA_BYTES - 64,
             "mallocbench heap did not coalesce");
}

static uint64_t time_trace(void)
{
    for (unsigned i = 0; i < setup_count; i++)
    {
        apply(trace[i]);
    }

    uint64_t start = io_read(AM_TIMER_CPUTIME).us;
    for (unsigned i = 0; i < OPERATIONS; i++)
    {
        apply(trace[setup_count + i]);
    }
    uint64_t end = io_read(AM_TIMER_CPUTIME).us;

    panic_on(end <= start, "mallocbench invalid CPU time");
    drain();
    return end - start;
}

static unsigned basis_points(size_t part, size_t total)
{
    return (unsigned)(((uint64_t)part * 10000 + total / 2) / total);
}

static unsigned fragmentation(KlibHeapStats stats)
{
    panic_on(!stats.free_bytes || stats.largest_free > stats.free_bytes, "invalid mallocbench free space");
    return basis_points(stats.free_bytes - stats.largest_free, stats.free_bytes);
}

static void profile(const char *name, const uint64_t *times)
{
    // Separate replay keeps the free-list walks out of the timed region.
    size_t live = 0;
    size_t peak = 0;
    size_t high_water = 0;
    unsigned allocations = 0;
    unsigned frag_sum = 0;
    unsigned frag_max = 0;
    KlibHeapStats at_peak = {0};
    uint32_t hash = 0;
    memset(sizes, 0, sizeof(sizes));
    for (unsigned i = 0; i < setup_count + OPERATIONS; i++)
    {
        Request event = trace[i];
        unsigned slot = event.slot;
        hash = hash * 16777619u ^ ((uint32_t)slot << 16 | event.bytes);
        panic_on((slots[slot] != NULL) == (event.bytes != 0), "invalid mallocbench trace");
        apply(event);
        live -= sizes[slot];
        sizes[slot] = event.bytes;
        live += event.bytes;

        if (event.bytes)
        {
            allocations += i >= setup_count;
            size_t capacity = klib_malloc_capacity(slots[slot]);
            size_t end = (uintptr_t)slots[slot] - (uintptr_t)heap.start + capacity;
            panic_on(capacity < event.bytes || end > ARENA_BYTES, "invalid mallocbench capacity");
            if (end > high_water)
            {
                high_water = end;
            }
        }

        // Include setup in the footprint. A live peak can occur during setup
        // only at its end, as setup contains allocations exclusively.
        if (i + 1 >= setup_count && live > peak)
        {
            peak = live;
            at_peak = klib_heap_stats();
        }

        if (i >= setup_count && (i + 1 - setup_count) % SNAPSHOT_INTERVAL == 0)
        {
            unsigned frag = fragmentation(klib_heap_stats());
            frag_sum += frag;
            if (frag > frag_max)
            {
                frag_max = frag;
            }
        }
    }

    drain();
    panic_on(!peak || peak > high_water || !at_peak.free_bytes, "invalid mallocbench statistics");
    unsigned utilisation = basis_points(peak, high_water);
    unsigned frag_at_peak = fragmentation(at_peak);
    unsigned count = OPERATIONS / SNAPSHOT_INTERVAL;
    unsigned frag_mean = (frag_sum + count / 2) / count;
    uint64_t median = times[SAMPLES / 2];
    printf("mallocbench %s trace=%08x ops=%u allocs=%u cpu_us=%llu min_us=%llu max_us=%llu alloc_s=%llu ops_s=%llu\n",
           name, hash, (unsigned)OPERATIONS, allocations, (unsigned long long)median,
           (unsigned long long)times[0], (unsigned long long)times[SAMPLES - 1],
           allocations * 1000000ULL / median, OPERATIONS * 1000000ULL / median);
    printf("mallocbench %s peak=%u span=%u free=%u largest=%u utilisation=%u.%02u%% frag_at_peak=%u.%02u%% frag_mean=%u.%02u%% frag_max=%u.%02u%%\n",
           name, (unsigned)peak, (unsigned)high_water, (unsigned)at_peak.free_bytes, (unsigned)at_peak.largest_free,
           utilisation / 100, utilisation % 100, frag_at_peak / 100, frag_at_peak % 100,
           frag_mean / 100, frag_mean % 100, frag_max / 100, frag_max % 100);
}

int main(void)
{
    panic_on(!ioe_init(), "mallocbench requires AM timers");
    panic_on((uintptr_t)heap.end - (uintptr_t)heap.start < ARENA_BYTES, "mallocbench needs 512 KiB");
    heap.end = (uint8_t *)heap.start + ARENA_BYTES;

    static const char *const names[] = {[FIXED] = "fixed24", [UNIFORM] = "uniform", [PARETO] = "pareto"};
    for (unsigned workload = 0; workload < LENGTH(names); workload++)
    {
        generate(workload);
        time_trace(); // Warm up the JIT and initialise the heap.
        uint64_t times[SAMPLES];
        for (unsigned i = 0; i < SAMPLES; i++)
        {
            uint64_t elapsed = time_trace();
            unsigned j = i;
            while (j && times[j - 1] > elapsed)
            {
                times[j] = times[j - 1];
                j--;
            }
            times[j] = elapsed;
        }

        profile(names[workload], times);
    }

    return 0;
}
