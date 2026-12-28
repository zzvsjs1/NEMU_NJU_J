// ROM-backed check of the same synchronous adapter used by NEMU.
#include "../../src/device/scemu.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>

namespace
{
using Samples = std::array<int16_t, 8192 * 2>;
constexpr uint8_t note[] = {0x90, 69, 100};

void queue_notes(ScemuModel model)
{
    assert(nemu_scemu_pending(model) == 0);
    const uint8_t program[] = {0xc0, 16};
    assert(!nemu_scemu_midi(model, 2, note, sizeof(note)));
    assert(nemu_scemu_midi(model, 0, program, sizeof(program)));
    assert(nemu_scemu_midi(model, 1, note, sizeof(note)));
    assert(nemu_scemu_pending(model) == 5);
    assert(nemu_scemu_pending(model) == 5);
}

void render_notes(ScemuModel model, Samples &samples, size_t block)
{
    // Force an event inside a DMA block. Neither the block size nor a
    // pending-byte query may move the second attack by even one frame.
    size_t position = 0;
    for (size_t end : {1237u, 8192u})
    {
        while (position < end)
        {
            size_t count = std::min(block, end - position);
            assert(nemu_scemu_render(model, samples.data() + 2 * position, count));
            position += count;
        }

        assert(nemu_scemu_pending(model) == 0);
        if (end == 1237)
            assert(nemu_scemu_midi(model, 0, note, sizeof(note)));
    }
}

void fill_queue(ScemuModel model)
{
    // Leave a full input behind. The next session must start from reset.
    uint8_t clocks[4096];
    std::fill_n(clocks, sizeof(clocks), 0xf8);
    for (int i = 0; i < 16; i++)
        assert(nemu_scemu_midi(model, 0, clocks, sizeof(clocks)));

    assert(!nemu_scemu_midi(model, 0, note, sizeof(note)));
    assert(nemu_scemu_pending(model) == 65536);
    assert(nemu_scemu_midi(model, 1, note, sizeof(note)));
    assert(nemu_scemu_pending(model) == 65539);
}

void check(ScemuModel model, uint32_t rate, ScemuModel other, uint32_t other_rate)
{
    Samples first{}, second{}, other_samples{};
    assert(nemu_scemu_open(model, rate));
    queue_notes(model);
    render_notes(model, first, 1024);
    fill_queue(model);
    nemu_scemu_close(model);

    // The other board can advance its clock, fill its UARTs, close and fail
    // to reopen while these notes stay queued at the very first frame.
    assert(nemu_scemu_open(model, rate));
    queue_notes(model);

    assert(nemu_scemu_open(other, other_rate));
    queue_notes(other);
    assert(nemu_scemu_pending(model) == 5);
    render_notes(other, other_samples, 1024);
    assert(*std::max_element(other_samples.begin(), other_samples.end()) > 100);
    assert(nemu_scemu_pending(model) == 5);
    fill_queue(other);
    assert(nemu_scemu_pending(model) == 5);

    nemu_scemu_close(other);
    assert(nemu_scemu_pending(other) == 0);
    assert(nemu_scemu_pending(model) == 5);

    assert(!nemu_scemu_open(other, other_rate + 1));
    assert(!nemu_scemu_render(other, other_samples.data(), 1));
    assert(!nemu_scemu_midi(other, 0, note, sizeof(note)));
    assert(nemu_scemu_pending(model) == 5);

    render_notes(model, second, 73);
    nemu_scemu_close(model);
    assert(first == second);
    assert(*std::max_element(first.begin(), first.end()) > 100);
    std::printf("%u Hz: independent devices and ports, queue limits, reset and block boundaries passed\n", rate);
}
} // namespace

int main()
{
    constexpr uint32_t sc88pro_rate = 32000, sd90_rate = 44100;
    check(SCEMU_SC88PRO, sc88pro_rate, SCEMU_SD90, sd90_rate);
    check(SCEMU_SD90, sd90_rate, SCEMU_SC88PRO, sc88pro_rate);
}
