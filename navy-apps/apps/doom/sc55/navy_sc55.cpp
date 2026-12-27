#include "navy_sc55.h"
#include "navy_sleep.h"
#include "headless_lcd.h"
#include "diagnostics.h"
#include "mcu.h"
#include "mcu_timer.h"
#include "pcm.h"
#include "submcu.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#ifndef NAVY_SC55_ROM_DIR
#define NAVY_SC55_ROM_DIR "/share/games/doom/sc55"
#endif

// The setup script extracts this function from the pinned backend's rom_io.cpp.
void unscramble(const uint8_t *source, uint8_t *destination, int length);

namespace
{
struct RomFile
{
    const char *name;
    SHA256_Digest hash;
};

constexpr RomFile roms[] = {
#include "generated/roms.inc"
};
static_assert(std::size(roms) == 5);

struct Synth
{
    mcu_t mcu;
    pcm_t pcm;
    submcu_t submcu;
    mcu_timer_t timer;
    lcd_t lcd;

    AudioFrame<int16_t> previous{};
    AudioFrame<int16_t> next{};
    AudioFrame<int16_t> sample{};
    bool sample_ready = false;

    uint32_t source_rate = 0;
    uint32_t output_rate = 0;
    uint64_t phase = 0;

    std::vector<uint8_t> pending_midi;
    size_t pending_position = 0;
};

std::unique_ptr<Synth> synth;

struct CloseFile
{
    void operator()(FILE *file) const
    {
        std::fclose(file);
    }
};

void report_diagnostic(Diag_Category category, std::string_view message)
{
    if (category != Diag_Category::Debug)
        Diag_DefaultCallback(category, message);
}

bool load_roms(Synth &s)
{
    // Keep only a single scratch copy whilst permuting the physical address and
    // data lines of the three wave ROMs into the PCM chip's address space.
    constexpr size_t wave_bytes = 1 << 20;
    std::span<uint8_t> destinations[] = {
        s.mcu.rom1,
        std::span(s.mcu.rom2).first(256 * 1024),
        std::span(s.pcm.waverom1).first(wave_bytes),
        std::span(s.pcm.waverom2).first(wave_bytes),
        s.pcm.waverom3,
    };

    std::vector<uint8_t> scratch(wave_bytes);

#ifdef NEMU_SC55_HOST_ROM_DIR
    const char *directory = std::getenv("NEMU_SC55_ROM_DIR");
    if (!directory || !*directory)
        directory = NEMU_SC55_HOST_ROM_DIR;
#else
    const char *directory = NAVY_SC55_ROM_DIR;
#endif

    for (size_t i = 0; i < std::size(roms); ++i)
    {
        const std::string path = std::string(directory) + "/" + roms[i].name;
        auto file = std::unique_ptr<FILE, CloseFile>(std::fopen(path.c_str(), "rb"));

        if (!file)
        {
            std::fprintf(stderr, "SC-55: cannot open %s\n", path.c_str());
            return false;
        }

        auto dest = destinations[i];
        auto raw = i < 2 ? dest : std::span(scratch).first(dest.size());
        SHA256_Digest digest;

        if (std::fread(raw.data(), 1, raw.size(), file.get()) != raw.size() || std::fgetc(file.get()) != EOF || std::ferror(file.get()) ||
            !SHA256_HashBytes(raw, digest) || digest != roms[i].hash)
        {
            std::fprintf(stderr, "SC-55: %s does not match the v1.21 ROM set\n", path.c_str());
            return false;
        }

        if (i >= 2)
        {
#ifdef NEMU_SC55_HOST_ROM_DIR
            /* Each slot has one pinned digest, checked above on every open.
             * Keep only its immutable, decoded wave data on the host. Seeking
             * still boots a fresh MCU, with no voices or effects carried over. */
            static std::array<std::vector<uint8_t>, std::size(roms)> decoded;
            auto &wave = decoded[i];

            if (wave.empty())
            {
                wave.resize(dest.size());
                unscramble(raw.data(), wave.data(), static_cast<int>(wave.size()));
            }

            std::copy(wave.begin(), wave.end(), dest.begin());
#else
            unscramble(raw.data(), dest.data(), static_cast<int>(dest.size()));
#endif
        }
    }

    s.mcu.rom2_mask = static_cast<uint32_t>(destinations[1].size() - 1);

    return true;
}

void receive_sample(void *context, const AudioFrame<int32_t> &raw)
{
    auto &s = *static_cast<Synth *>(context);
    Normalize(raw, s.sample);
    s.sample_ready = true;
}

size_t uart_space(const mcu_t &mcu)
{
    // The backend's UART uses equal cursors for empty. Leave one slot unused.
    return (mcu.uart_read_ptr + uart_buffer_size - 1 - mcu.uart_write_ptr) % uart_buffer_size;
}

void drain_pending_midi(Synth &s)
{
    const size_t count = std::min(uart_space(s.mcu), s.pending_midi.size() - s.pending_position);

    for (size_t i = 0; i < count; ++i)
    {
        MCU_PostUART(s.mcu, s.pending_midi[s.pending_position++]);
    }

    if (s.pending_position == s.pending_midi.size())
    {
        s.pending_midi.clear();
        s.pending_position = 0;
    }
}

AudioFrame<int16_t> next_sample(Synth &s)
{
    if (!s.pending_midi.empty())
    {
        drain_pending_midi(s);
    }

    // In native-rate mode each PCM tick emits one sample. The H8 advances
    // twelve cycles per step, less than the minimum interval between ticks.
    s.sample_ready = false;

    do
    {
        if (s.mcu.sleep)
            Navy_SkipSleepSteps(s.mcu);

        MCU_Step(s.mcu);
    } while (!s.sample_ready);

    return s.sample;
}

int16_t interpolate(int16_t left, int16_t right, uint64_t phase, uint32_t rate)
{
    return static_cast<int16_t>(left + (static_cast<int64_t>(right - left) * static_cast<int64_t>(phase)) / rate);
}
} // namespace

int navy_sc55_open(int sample_rate)
{
    if (sample_rate <= 0)
        return 0;

    if (synth && synth->output_rate == static_cast<uint32_t>(sample_rate))
        return 1;

    navy_sc55_close();

    try
    {
        auto s = std::make_unique<Synth>();

        if (!load_roms(*s))
            return 0;

        Diag_SetCallback(report_diagnostic);

        MCU_Init(s->mcu, s->submcu, s->pcm, s->timer, s->lcd);
        SM_Init(s->submcu, s->mcu);
        PCM_Init(s->pcm, s->mcu);
        TIMER_Init(s->timer, s->mcu);

        MCU_SetRomset(s->mcu, Romset::MK1);
        MCU_PatchROM(s->mcu);
        MCU_Reset(s->mcu);
        SM_Reset(s->submcu);

        s->pcm.enable_oversampling = false;
        s->source_rate = PCM_GetOutputFrequency(s->pcm);
        s->output_rate = static_cast<uint32_t>(sample_rate);

        // The serial control register needs both RE (receive enable, bit 4)
        // and RIE (receive interrupt enable, bit 6) before we can send MIDI.
        // Use the hardware clock so host speed cannot lose the first notes.
        constexpr uint8_t receiver_ready = (1u << 4) | (1u << 6);
        constexpr uint64_t boot_limit = 20'000'000ULL * 10;

        while ((s->mcu.dev_register[DEV_SCR] & receiver_ready) != receiver_ready && s->mcu.cycles < boot_limit)
        {
            MCU_Step(s->mcu);
        }

        if ((s->mcu.dev_register[DEV_SCR] & receiver_ready) != receiver_ready)
        {
            std::fprintf(stderr, "SC-55: firmware failed to initialise the MIDI UART\n");
            return 0;
        }

        s->mcu.callback_userdata = s.get();
        s->mcu.sample_callback = receive_sample;

        s->previous = next_sample(*s);
        s->next = next_sample(*s);

        synth = std::move(s);

        return 1;
    }
    catch (const std::bad_alloc &)
    {
        std::fprintf(stderr, "SC-55: insufficient memory to initialise the synthesiser\n");
        return 0;
    }
}

void navy_sc55_close(void)
{
    synth.reset();
}

#ifndef __NAVY__
unsigned int navy_sc55_pending_midi(void)
{
    if (!synth)
    {
        return 0;
    }

    /* Moving a byte from the ring into the UART receive register does
     * not consume it. Count it until the firmware clears RDRF. */
    const mcu_t &mcu = synth->mcu;
    size_t queued = synth->pending_midi.size() - synth->pending_position;
    size_t buffered = uart_buffer_size - 1 - uart_space(mcu);
    constexpr uint8_t receive_data_full = 1u << 6; // RDRF in the serial status register.
    bool unread = (mcu.dev_register[DEV_SSR] & receive_data_full) != 0;
    return static_cast<unsigned int>(queued + buffered + unread);
}
#endif

int navy_sc55_queue_midi(const unsigned char *bytes, int len)
{
    if (!synth || !bytes || len <= 0)
        return 0;

    if (synth->pending_midi.empty() && static_cast<size_t>(len) <= uart_space(synth->mcu))
    {
        for (int i = 0; i < len; ++i)
            MCU_PostUART(synth->mcu, bytes[i]);

        return 1;
    }

    // The hardware UART drains only as PCM is rendered. Bound the extra burst
    // storage so a client that only writes MIDI cannot grow the host heap.
    constexpr size_t max_pending_bytes = 64 * 1024;
    const size_t pending = synth->pending_midi.size() - synth->pending_position;
    if (static_cast<size_t>(len) > max_pending_bytes - pending)
        return 0;

    if (synth->pending_position)
    {
        synth->pending_midi.erase(synth->pending_midi.begin(), synth->pending_midi.begin() + synth->pending_position);
        synth->pending_position = 0;
    }

    try
    {
        synth->pending_midi.insert(synth->pending_midi.end(), bytes, bytes + len);
        return 1;
    }
    catch (const std::exception &ex)
    {
        std::fprintf(stderr, "SC-55: dropped %d MIDI bytes: %s\n", len, ex.what());
        return 0;
    }
}

void navy_sc55_midi(const unsigned char *bytes, int len)
{
    navy_sc55_queue_midi(bytes, len);
}

void navy_sc55_render(short *stereo, int frames)
{
    if (!stereo || frames <= 0)
        return;

    if (!synth)
    {
        std::fill_n(stereo, static_cast<size_t>(frames) * 2, 0);
        return;
    }

    auto &s = *synth;

    for (int frame = 0; frame < frames; ++frame)
    {
        while (s.phase >= s.output_rate)
        {
            s.previous = s.next;
            s.next = next_sample(s);
            s.phase -= s.output_rate;
        }

        *stereo++ = interpolate(s.previous.left, s.next.left, s.phase, s.output_rate);
        *stereo++ = interpolate(s.previous.right, s.next.right, s.phase, s.output_rate);
        s.phase += s.source_rate;
    }
}
