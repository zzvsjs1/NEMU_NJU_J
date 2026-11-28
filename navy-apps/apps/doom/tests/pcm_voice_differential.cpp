#include "mcu.h"
#include "pcm.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <tuple>
#include <utility>
#include <vector>

extern decltype(PCM_Update) Reference_PCM_Update;
extern decltype(PCM_Read) Reference_PCM_Read;
extern decltype(PCM_Write) Reference_PCM_Write;

using Sample = std::pair<int32_t, int32_t>;

struct Machine
{
    mcu_t cpu{};
    pcm_t pcm{};
    std::vector<Sample> samples;

    Machine()
    {
        cpu.is_mk1 = true;
        cpu.romset = Romset::MK1;
        cpu.exception_pending = static_cast<MCU_Exception_Source>(-1);

        cpu.pcm = &pcm;
        pcm.mcu = &cpu;

        cpu.callback_userdata = this;
        cpu.sample_callback = [](void *context, const AudioFrame<int32_t> &sample)
        { static_cast<Machine *>(context)->samples.emplace_back(sample.left, sample.right); };
    }
};

static auto scalar_state(const pcm_t &p)
{
    return std::tie(p.cycles, p.voice_mask, p.voice_mask_pending, p.write_latch, p.read_latch, p.wave_read_address, p.tv_counter, p.wave_byte_latch,
                    p.select_channel, p.config_reg_3c, p.config_reg_3d, p.irq_channel, p.irq_assert, p.voice_mask_updating, p.nfs, p.accum_l,
                    p.accum_r, p.config.orval, p.config.dac_mask, p.config.noise_mask, p.config.write_mask, p.config.oversampling, p.config.reg_slots,
                    p.enable_oversampling);
}

struct Differential
{
    std::unique_ptr<Machine> candidate = std::make_unique<Machine>();
    std::unique_ptr<Machine> reference = std::make_unique<Machine>();
    unsigned scenario = 0, tick = 0;

    Differential()
    {
        // Independent sample bytes and nibble lookup bytes make wrong fetches
        // observable across the 19-bit and 20-bit addressing modes.
        auto &r = reference->pcm;
        std::mt19937 data(0x53433535);

        for (auto &v : r.waverom1)
            v = static_cast<uint8_t>(data());

        for (auto &v : r.waverom2)
            v = static_cast<uint8_t>(data());

        for (auto &v : r.waverom3)
            v = static_cast<uint8_t>(data());

        for (auto &v : r.eram)
            v = static_cast<uint16_t>(data());

        for (auto &row : r.ram1)
            for (auto &v : row)
                v = data() & 0xfffff;

        for (auto &row : r.ram2)
            for (auto &v : row)
                v = static_cast<uint16_t>(data());

        candidate->pcm = r;
        candidate->pcm.mcu = &candidate->cpu;
    }

    void check(bool equal, const char *field) const
    {
        if (!equal)
        {
            std::fprintf(stderr, "PCM scenario %u, tick %u: %s\n", scenario, tick, field);
            std::exit(1);
        }
    }

    void write(uint32_t address, uint8_t value)
    {
        PCM_Write(candidate->pcm, address, value);
        Reference_PCM_Write(reference->pcm, address, value);
    }

    uint8_t read(uint32_t address)
    {
        uint8_t actual = PCM_Read(candidate->pcm, address);
        uint8_t expected = Reference_PCM_Read(reference->pcm, address);

        check(actual == expected, "MMIO read differs");

        return actual;
    }

    void keys(uint32_t mask)
    {
        for (unsigned reg = 0; reg < 4; ++reg)
            write(reg, static_cast<uint8_t>(mask >> ((3 - reg) * 8)));
    }

    void step()
    {
        auto &a = candidate->pcm;
        auto &b = reference->pcm;

        candidate->samples.clear();
        reference->samples.clear();

        const uint64_t next = b.cycles + 1; // PCM_Update consumes a strictly passed deadline.
        PCM_Update(a, next);
        Reference_PCM_Update(b, next);

        check(!reference->samples.empty(), "reference did not emit a sample");
        check(candidate->samples == reference->samples, "stereo output differs");
        check(scalar_state(a) == scalar_state(b), "scalar chip state differs");
        check(std::memcmp(a.ram1, b.ram1, sizeof(a.ram1)) == 0, "voice/effect RAM1 differs");
        check(std::memcmp(a.ram2, b.ram2, sizeof(a.ram2)) == 0, "voice/effect RAM2 differs");
        check(std::memcmp(a.eram, b.eram, sizeof(a.eram)) == 0, "effect delay RAM differs");
        check(std::memcmp(a.rcsum, b.rcsum, sizeof(a.rcsum)) == 0, "effect send accumulator differs");
        check(candidate->cpu.interrupt_pending.Contains(INTERRUPT_SOURCE_IRQ0) == reference->cpu.interrupt_pending.Contains(INTERRUPT_SOURCE_IRQ0),
              "MCU PCM IRQ differs");

        ++tick;
    }
};

static void configure_voices(pcm_t &p, unsigned scenario)
{
    constexpr std::array<unsigned, 12> starts{0, 1, 0xe, 0xf, 0x10, 0x1f, 0x20, 0x7fffe, 0x7ffff, 0x80000, 0xffffe, 0xfffff};
    constexpr std::array<unsigned, 6> pitches{0, 1, 0x4000, 0x8000, 0xc000, 0xffff};

    p.nfs = scenario % 2 == 0;
    p.enable_oversampling = scenario % 2 != 0;

    for (unsigned i = 0; i < 28; ++i)
    {
        auto &r1 = p.ram1[i];
        auto &r2 = p.ram2[i];
        const unsigned phase = scenario + i;
        const unsigned address = starts[phase % starts.size()];
        const unsigned mode = (scenario + i / 3) % 8;
        const unsigned bank = (scenario + i / 2) % 8;

        // Both endpoints can coincide with the current address, or cross a
        // nibble, bank, or 20-bit wrap between the four interpolation taps.
        r1[0] = (address + (i % 3)) & 0xfffff;
        r1[2] = (address - (phase % 4)) & 0xfffff;

        // Same low 16 bits in distant regions must not trigger a loop, even
        // if the interpolation taps cross a bank or nibble boundary.
        if (i % 5 == 1)
        {
            r1[0] = address ^ 0x10000;
            r1[2] = address ^ 0x80000;
        }

        r1[4] = address;
        r1[5] = i % 2 ? 0x7fffd : 0x80001;

        r2[0] = pitches[phase % pitches.size()];
        r2[1] = 0x713a;
        r2[2] = 0x4145;
        r2[6] = 0x3f01 | ((i & 1) << 1);
        r2[7] = i | ((i % 4 != 3) << 5) | ((mode & 3) << 6) | (bank << 8) | ((phase & 15) << 12);
        r2[8] = ((mode & 4) << 13) | (phase % 2 ? 0x3fff : 0x1f80);
        r2[9] = 0x7111;
        r2[10] = 0x6122;
        r2[11] = 0x4333;
    }
}

static void exercise_slots(Differential &d)
{
    constexpr std::array<unsigned, 9> slot_counts{1, 17, 18, 21, 22, 23, 24, 28, 32};

    // Test the effect-return slots both inside the mixing loop and at its
    // final-slot transition. Mix non-contiguous active and released voices.
    for (unsigned scenario = 0; scenario < 2 * slot_counts.size(); ++scenario)
    {
        d.scenario = scenario;
        d.tick = 0;

        configure_voices(d.candidate->pcm, scenario);
        configure_voices(d.reference->pcm, scenario);

        d.read(0x3e);
        d.write(0x3c, 0xc3);
        d.write(0x3d, (slot_counts[scenario % slot_counts.size()] - 1) | ((scenario & 1) << 5));
        d.keys(0x0b6db6db);
        d.read(0); // Latch the new mask.

        for (unsigned tick = 0; tick < 16; ++tick)
        {
            if (tick == 3)
                d.keys(0x04924924);

            if (tick == 4)
                d.read(0);

            if (tick == 6)
                d.keys(0);

            if (tick == 7)
                d.read(0);

            if (tick == 9)
                d.keys(0x0fffffff);

            if (tick == 10)
                d.read(0);

            if (tick % 3 == 0)
                d.read(0x3e);

            d.step();
        }
    }
}

static void exercise_irq_priority(Differential &d)
{
    d.scenario = 100;
    d.tick = 0;

    d.write(0x3d, 27);
    d.keys(3);
    d.read(0);
    d.read(0x3e);

    for (Machine *m : {d.candidate.get(), d.reference.get()})
    {
        m->pcm.nfs = true;

        for (int slot : {0, 1})
        {
            // Both active lanes cross the IRQ threshold on the same tick.
            m->pcm.ram1[slot][4] = 40;
            m->pcm.ram1[slot][2] = 1;
            m->pcm.ram1[slot][0] = 60;
            m->pcm.ram2[slot][0] = 0;
            m->pcm.ram2[slot][6] = 1;
            m->pcm.ram2[slot][7] = static_cast<uint16_t>(0x20 | slot);
            m->pcm.ram2[slot][8] = 0;
        }
    }

    for (unsigned slot : {0u, 1u})
    {
        d.step();

        d.check(d.reference->cpu.interrupt_pending.Contains(INTERRUPT_SOURCE_IRQ0), "expected IRQ never asserted");
        d.check(d.read(0x3e) == slot, "first eligible slot did not win IRQ priority");
        d.check(!d.candidate->cpu.interrupt_pending.Contains(INTERRUPT_SOURCE_IRQ0), "acknowledged IRQ remained asserted");
    }
}

static void exercise_envelopes(Differential &d)
{
    // The chip decrements its counter before computing the three envelopes.
    // Include both sides of each clock divider and different add-low bits.
    constexpr unsigned counters[]{0, 1, 3, 4, 15, 16, 63, 64, 127, 128, 0x555, 0xaaa, 0x3fff};

    struct Level
    {
        unsigned target, current;
    };

    constexpr Level levels[]{{0, 0x7fff}, {255, 0}, {128, 0x3ffe}, {128, 0x4001}, {128, 0x4000}};

    d.write(0x3d, 15);
    d.keys(0xff);
    d.read(0);

    d.scenario = 200;
    d.tick = 0;

    for (bool nfs : {false, true})
    {
        for (unsigned counter : counters)
        {
            for (const auto &level : levels)
            {
                for (unsigned first_speed = 0; first_speed < 256; first_speed += 8)
                {
                    for (Machine *m : {d.candidate.get(), d.reference.get()})
                    {
                        auto &p = m->pcm;
                        p.nfs = nfs;
                        p.tv_counter = static_cast<uint16_t>(counter + 1);
                        // On the first frame, register 31:8 supplies the counter.
                        p.ram2[31][8] = p.tv_counter;

                        for (unsigned slot = 0; slot < 16; ++slot)
                        {
                            // Slots 0..7 are active, 8..15 repeat the same settings
                            // without a key. All three envelopes see all 256 speeds.
                            const unsigned speed = first_speed + slot % 8;
                            p.ram2[slot][7] |= 0x20;

                            for (unsigned e = 0; e < 3; ++e)
                            {
                                unsigned env_speed = (speed + 83 * e) & 255;
                                p.ram2[slot][3 + e] = static_cast<uint16_t>((level.target << 8) | env_speed);
                                p.ram2[slot][9 + e] = static_cast<uint16_t>(level.current | 0x8000);
                            }
                        }
                    }

                    d.step();
                }
            }
        }
    }
}

static void exercise_programmed_addresses(Differential &d)
{
    d.scenario = 201;
    d.tick = 0;

    d.write(0x3e, 0);

    // The CPU supplies three bytes, but the RAM1 port latches only the low
    // nibble of the first. Exercise the upper bits through the real bus.
    constexpr std::array<unsigned, 3> fields{0x05, 0x09, 0x0d}; // current, loop, end
    constexpr std::array<unsigned, 3> values{0xffffff, 0xa00001, 0xdffffe};

    for (unsigned i = 0; i < fields.size(); ++i)
    {
        d.write(fields[i], static_cast<uint8_t>(values[i] >> 16));
        d.write(fields[i] + 1, static_cast<uint8_t>(values[i] >> 8));
        d.write(fields[i] + 2, static_cast<uint8_t>(values[i]));

        d.read(fields[i]);
        unsigned stored = unsigned(d.read(0x39)) << 16;
        stored |= unsigned(d.read(0x3a)) << 8;
        stored |= d.read(0x3b);

        d.check(stored == (values[i] & 0xfffff), "RAM1 MMIO width");
    }

    // The indirect wave ROM port does retain an entire 24-bit address.
    for (unsigned mode : {0u, 0x20u})
    {
        d.write(0x3d, 27 | mode);

        for (unsigned address : {0x07ffffu, 0x080000u, 0x100000u, 0x200000u, 0x400000u, 0x81fffeu, 0xffffffu})
        {
            d.write(0x21, static_cast<uint8_t>(address >> 16));
            d.write(0x22, static_cast<uint8_t>(address >> 8));
            d.write(0x23, static_cast<uint8_t>(address));

            d.read(0x3f);
            d.check(d.candidate->pcm.wave_read_address == address, "wave ROM MMIO width");

            d.step();
        }
    }
}

static void exercise_forward_voices(Differential &d)
{
    struct Voice
    {
        unsigned start;
        unsigned end;
        unsigned loop;
        unsigned filter;
    };

    constexpr std::array<Voice, 8> voices{{
        {0xfffff, 0x12345, 0x10000, 0x0000}, // Address wraps to zero; nibble metadata advances to byte 0x8000.
        {0x7fffc, 0x90000, 0x10000, 0x0001}, // Only the fourth carry crosses the bank.
        {0x7fffd, 0x90000, 0x10000, 0x8000}, // The fourth sample crosses the bank.
        {0x1000f, 0x20000, 0x00000, 0x7ffe}, // Adjacent shift group, no endpoint.
        {0x1000e, 0x1000f, 0x23010, 0x80fe}, // Original group includes end; use the loop's nibble.
        {0x1000e, 0x10010, 0x23010, 0xfffe}, // End in the next group, followed by a distant loop reload.
        {0x30110, 0x30110, 0x3010f, 0xffff}, // Two-sample loop crosses groups on successive carries.
        {0x30100, 0x30100, 0x30100, 0x0080}, // Remains on the same sample through every carry.
    }};

    d.keys((1u << voices.size()) - 1);
    d.read(0);

    for (unsigned bank_mode : {0u, 0x20u})
    {
        d.write(0x3d, bank_mode | (voices.size() - 1));

        for (unsigned output_mode : {0u, 2u})
        {
            d.scenario = 210 + bank_mode + output_mode;
            d.tick = 0;

            for (unsigned carry = 0; carry <= 4; ++carry)
            {
                for (Machine *machine : {d.candidate.get(), d.reference.get()})
                {
                    auto &pcm = machine->pcm;
                    pcm.nfs = true;

                    for (unsigned slot = 0; slot < voices.size(); ++slot)
                    {
                        const auto &[start, end, loop, filter] = voices[slot];
                        auto &ram1 = pcm.ram1[slot];
                        auto &ram2 = pcm.ram2[slot];
                        const unsigned phase_fraction = (slot & 1) ? 0x3ffe : 0x81;

                        ram1[0] = end;
                        ram1[2] = loop;
                        ram1[4] = start;

                        // Compare the raw writebacks, including noncanonical high bits at zero carry.
                        ram1[1] = 0xa5a7ffff;
                        ram1[3] = 0x5a580000;
                        ram1[5] = (slot & 1) ? 0xbeefffff : 0xabc80000;

                        ram2[0] = static_cast<uint16_t>(carry ? (carry << 14) - phase_fraction : 1);
                        ram2[1] = 0x3271;
                        ram2[2] = 0x7164;
                        ram2[3] = ram2[4] = 0xfe00;
                        ram2[9] = ram2[10] = 0x7100;
                        ram2[6] = static_cast<uint16_t>(0x7f00 | output_mode);
                        ram2[7] = static_cast<uint16_t>(0xa020 | slot); // Key already on, forward, own pitch.
                        ram2[8] = static_cast<uint16_t>(0x4000 | phase_fraction);
                        ram2[11] = static_cast<uint16_t>(filter);

                        if (slot == voices.size() - 1)
                        {
                            ram2[7] |= 0x0700; // Unpopulated bank in both mapping modes.
                            ram1[1] = ram1[3] = 0;
                            ram1[5] = output_mode ? 0 : 0xabc00000; // Same low 20 bits, distinct raw history.
                        }
                    }
                }

                d.step();

                if (carry)
                {
                    const auto &pcm = d.reference->pcm;
                    d.check((pcm.ram2[0][7] >> 12) == (pcm.waverom1[0x8000] & 15), "wrapped nibble metadata");
                }
            }
        }
    }
}

int main()
{
    Differential pair;

    exercise_slots(pair);
    exercise_irq_priority(pair);
    exercise_envelopes(pair);
    exercise_programmed_addresses(pair);
    exercise_forward_voices(pair);

    // The MK2 filter uses different arithmetic but shares the address and
    // interpolation paths. Start with low filter levels on this variant.
    pair.scenario = 202;
    pair.tick = 0;

    pair.write(0x3d, 0x20 | 27);
    pair.keys(0x0b6db6db);
    pair.read(0);

    for (Machine *m : {pair.candidate.get(), pair.reference.get()})
    {
        m->cpu.romset = Romset::MK2;
        m->cpu.is_mk1 = false;
        configure_voices(m->pcm, 4);

        for (unsigned slot = 0; slot < 28; ++slot)
        {
            m->pcm.ram1[slot][1] = 12;
            m->pcm.ram1[slot][3] = 7;
            m->pcm.ram2[slot][5] = 0x040f;
            m->pcm.ram2[slot][11] = 0x0200;
        }
    }

    for (unsigned tick = 0; tick < 8; ++tick)
        pair.step();

    std::puts("SC-55 voice PCM, slot state and IRQ differentials passed");
}
