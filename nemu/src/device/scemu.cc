#include "scemu.h"
#include <scemu/scemu_internal.h>
#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#define NEMU_PLATFORM_CONSTANTS_ONLY
#include "../../../abstract-machine/am/src/platform/nemu/include/nemu.h"
#undef NEMU_PLATFORM_CONSTANTS_ONLY

namespace
{
struct Image
{
    const char *path;
    size_t bytes;
    uint32_t crc;
};

struct Module
{
    const char *name;
    Image program, wave;
};

// These are joined waves in the sound chip's address order. Concatenating
// the individual chip dumps would leave the address lines scrambled.
constexpr Module sc88pro = {"sc88pro", {"SC-88Pro/sc88pro_control.bin", 1 << 20, 0x820824d2},
                            {"SC-88Pro/Combined Wave/sc88pro_wave.bin", 20 << 20, 0xc5db4bad}};
constexpr Module sd90 = {"sd90", {"SD-90/sd90_v1.03.bin", 3 << 20, 0xe44fb343},
                         {"SD-90/sd80wave.bin", 32 << 20, 0x69b9d8fd}};

using Machine = std::unique_ptr<scemu_t, decltype(&scemu_destroy)>;

struct Device
{
    const Module &module;
    Machine machine{nullptr, scemu_destroy};
    uint32_t output_rate = 0;
    std::vector<uint8_t> boot{};
};

Device *device_for(ScemuModel model)
{
    static Device sc88pro_device{sc88pro}, sd90_device{sd90};
    switch (model)
    {
    case SCEMU_SC88PRO: return &sc88pro_device;
    case SCEMU_SD90: return &sd90_device;
    }

    return nullptr;
}

bool load(const char *directory, const Image &image, std::vector<uint8_t> &data)
{
    const std::string path = std::string(directory) + "/" + image.path;
    auto close = [](FILE *file) { std::fclose(file); };
    std::unique_ptr<FILE, decltype(close)> file(std::fopen(path.c_str(), "rb"), close);
    if (!file)
    {
        std::perror(path.c_str());
        return false;
    }

    data.resize(image.bytes);
    if (std::fread(data.data(), 1, image.bytes, file.get()) != image.bytes || std::fgetc(file.get()) != EOF || std::ferror(file.get()) ||
        crc32(0, data.data(), static_cast<uInt>(data.size())) != image.crc)
    {
        std::fprintf(stderr, "scemu: expected %zu bytes with CRC32 %08x in %s\n", image.bytes, image.crc, path.c_str());
        return false;
    }

    return true;
}

bool start(scemu_t *fresh, ScemuModel model, std::vector<uint8_t> &boot)
{
    // A seek reopens the device. Save only the state before the first MIDI
    // byte, never a previous track's live voices, effects or serial queues.
    // The library checks both the model and the ROM identity on restore.
    if (!boot.empty())
        return scemu_state_load(fresh, boot.data(), boot.size()) && scemu_idle(fresh);

    // Without a USB host the SD-90 boots but silently drops MIDI in its
    // factory mode. Choose its two physical inputs before firmware boot.
    if (model == SCEMU_SD90 && !scemu_save_start_up(fresh, false))
        return false;

    scemu_boot(fresh);
    if (!scemu_idle(fresh))
        return false;

    boot.resize(scemu_state_size(fresh));
    if (boot.empty() || scemu_state_save(fresh, boot.data(), boot.size()) != boot.size())
    {
        boot.clear();
        std::fprintf(stderr, "%s: cannot cache the initial state, will reboot on the next open\n", scemu_model(fresh));
    }

    return true;
}
} // namespace

bool nemu_scemu_open(ScemuModel model, uint32_t rate)
{
    Device *device = device_for(model);
    if (!device)
        return false;

    device->machine.reset();
    const Module &module = device->module;
    const char *directory = std::getenv("NEMU_SCEMU_ROM_DIR");
    if (!directory || !*directory)
        directory = NEMU_SCEMU_DEFAULT_DIR;

    try
    {
        std::vector<uint8_t> program, wave;
        if (!load(directory, module.program, program) || !load(directory, module.wave, wave))
            return false;

        // Both boards copy these images. Settings and user memory stay in
        // the emulated machine, never in the user's files.
        scemu_roms_t roms{};
        roms.program_rom = program.data();
        roms.program_rom_size = program.size();
        roms.wave_rom = wave.data();
        roms.wave_rom_size = wave.size();
        Machine fresh(scemu_create(module.name, &roms, nullptr), scemu_destroy);
        if (!fresh)
        {
            std::fprintf(stderr, "%s: %s\n", module.name, scemu_error(nullptr));
            return false;
        }

        if (!start(fresh.get(), model, device->boot))
        {
            std::fprintf(stderr, "%s: could not initialise firmware in MIDI mode\n", module.name);
            return false;
        }

        if (scemu_sample_rate(fresh.get()) != rate)
        {
            std::fprintf(stderr, "%s: requested %u Hz, native rate is %u Hz\n", module.name, rate, scemu_sample_rate(fresh.get()));
            return false;
        }

        device->machine = std::move(fresh);
        device->output_rate = rate;
        return true;
    }
    catch (const std::bad_alloc &)
    {
        std::fprintf(stderr, "%s: insufficient memory to initialise synthesiser\n", module.name);
        return false;
    }
}

void nemu_scemu_close(ScemuModel model)
{
    if (Device *device = device_for(model))
        device->machine.reset();
}

bool nemu_scemu_midi(ScemuModel model, unsigned port, const uint8_t *bytes, size_t count)
{
    Device *device = device_for(model);

    // Offset zero queues the message at the next, still unrendered frame.
    // The two independent UARTs then deliver it at their hardware baud rate.
    return device && device->machine && port < 2 && scemu_midi_write(device->machine.get(), port, bytes, count, 0);
}

uint32_t nemu_scemu_pending(ScemuModel model)
{
    Device *device = device_for(model);
    if (!device || !device->machine)
        return 0;

    // The public midi_due() function only tests a latency threshold.
    // Seeking requires an exact, non-consuming count down to the last byte.
    const auto *queue = device->machine->board->midi();
    return queue->count[0] + queue->count[1];
}

bool nemu_scemu_render(ScemuModel model, int16_t *stereo, size_t frames)
{
    Device *device = device_for(model);

    // Render exactly the requested span. Any look-ahead here would commit
    // samples before the guest could send events due at the next boundary.
    int32_t mix[2 * (NEMU_SYNTH_BLOCK_BYTES / NEMU_SYNTH_FRAME_BYTES)];
    int32_t *outputs[SCEMU_MAX_OUTPUTS] = {mix};
    if (!device || !device->machine || frames > std::size(mix) / 2)
        return false;

    scemu_render(device->machine.get(), outputs, frames);
    if (scemu_sample_rate(device->machine.get()) != device->output_rate)
    {
        std::fprintf(stderr, "%s: device clock changed during playback\n", device->module.name);
        return false;
    }

    // The main stereo DAC supplies signed, right-aligned 24-bit samples.
    for (size_t i = 0; i < 2 * frames; ++i)
        stereo[i] = static_cast<int16_t>(std::clamp(mix[i] / 256, -32768, 32767));
    return true;
}
