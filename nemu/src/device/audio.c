#include <SDL2/SDL.h>
#include <common.h>
#include <debug.h>
#include <stdbool.h>
#include <math.h>
#include <device/map.h>
#include <isa.h>
#include <memory/paddr.h>
#include <utils.h>

enum
{
    reg_freq,      // Audio frequency (Hz)
    reg_channels,  // Number of channels (e.g., 1 for mono, 2 for stereo)
    reg_samples,   // Number of samples per callback
    reg_sbuf_size, // Total size of the stream buffer
    reg_init,      // Write to initialise audio
    reg_count,     // Read used bytes; write the number of newly appended bytes
    reg_bulk_src,  // Guest pointer for bulk stream-buffer append
    reg_bulk_len,  // Number of bytes to append from reg_bulk_src
    reg_bulk_cmd,  // Write AUDIO_BULK_CMD_APPEND to commit the append
    nr_reg
};

#define MIN(a, b) (((a) > (b)) ? (b) : (a))
#define AUDIO_PAGE_SIZE 4096u
#define AUDIO_PAGE_MASK (AUDIO_PAGE_SIZE - 1u)
#define AUDIO_BULK_CMD_APPEND 1u
#define AUDIO_STATS_INTERVAL_US 5000000ull

#ifndef CONFIG_AUDIO_DUMMY
static SDL_AudioSpec spec = {0};
static bool audio_opened = false;
#endif

static uint8_t *sbuf = NULL;
static uint32_t *audio_base = NULL;

static uint32_t audio_count = 0;
static uint32_t sbufReadIndex = 0;
static bool audio_stats_enabled = false;
static uint64_t audio_stats_last_us = 0;
static bool audio_primed;

typedef struct
{
    uint64_t appends;
    uint64_t append_bytes;
    uint64_t callbacks;
    uint64_t played_bytes;
    uint64_t underrun_callbacks;
    uint64_t underrun_bytes;
    uint64_t unprimed;
    uint32_t max_count;
} AudioStats;

static AudioStats stats;

static bool audio_env_flag_enabled(const char *name)
{
    const char *env = getenv(name);
    return env != NULL && env[0] != '\0' && strcmp(env, "0") != 0;
}

static void audio_note_count(void)
{
    if (audio_count > stats.max_count)
    {
        stats.max_count = audio_count;
    }
}

static void publish_audio_count(void)
{
    audio_base[reg_count] = audio_count;
}

static void lock_audio_counter(void)
{
#ifndef CONFIG_AUDIO_DUMMY
    /*
     * The SDL callback and the guest MMIO handler are the two writers of the
     * occupancy counter.  Lock only after the host device is open: before that,
     * SDL has no callback thread and SDL_LockAudio() would only add host-side
     * work to the init path.
     */

    if (audio_opened)
    {
        SDL_LockAudio();
    }
#endif
}

static void unlock_audio_counter(void)
{
#ifndef CONFIG_AUDIO_DUMMY
    if (audio_opened)
    {
        SDL_UnlockAudio();
    }
#endif
}

static void audio_stats_print(bool final)
{
    if (!audio_stats_enabled)
    {
        return;
    }

    const uint64_t now = get_time();
    const uint64_t elapsed = now - audio_stats_last_us;

    if (!final && elapsed < AUDIO_STATS_INTERVAL_US)
    {
        return;
    }

    /* The callback updates both count and stats. Snapshot the interval
     * under the same lock and print only after playback can resume. */
    lock_audio_counter();
    const uint32_t count = audio_count;
    const AudioStats sample = stats;
    stats = (AudioStats){.max_count = count};
    unlock_audio_counter();

    audio_stats_last_us = now;
    printf("[audio] elapsed=%.3f s appends=%" PRIu64 " append=%.1f KiB "
           "callbacks=%" PRIu64 " played=%.1f KiB underruns=%" PRIu64 " underrun=%.1f KiB count=%u max_count=%u unprimed=%" PRIu64 " final=%d\n",
           (double)elapsed / 1000000.0, sample.appends, (double)sample.append_bytes / 1024.0, sample.callbacks, (double)sample.played_bytes / 1024.0,
           sample.underrun_callbacks, (double)sample.underrun_bytes / 1024.0, count, sample.max_count, sample.unprimed, final);
    fflush(stdout);
}

/*
 * NEMU exposes one host SDL audio device, but under Nanos-lite multiple user
 * programs can be loaded at once and each may call SDL_OpenAudio() when it
 * first becomes foreground. SDL rejects a second open on the same process with
 * "Audio device is already opened". A format change must close the previous
 * stream first. A change of guest submission size alone needs no reopen:
 * the ring carries S16 frames, and the host callback consumes them in its
 * own batches. Closing SDL synchronously can stall several callback periods.
 */
static void close_audio_if_open(void)
{
#ifndef CONFIG_AUDIO_DUMMY
    if (!audio_opened)
    {
        return;
    }

    SDL_PauseAudio(1);
    SDL_CloseAudio();
    audio_opened = false;
#endif
}

void audio_shutdown(void)
{
    /* A producer may stop writing long before the guest exits. Stop the
     * callback first, then include the tail since the last periodic sample. */
    close_audio_if_open();
    audio_stats_print(true);
}

static void reset_audio_stream(void)
{
    sbufReadIndex = 0;
    audio_count = 0;
    audio_primed = false;
    audio_note_count();
    publish_audio_count();
}

#ifndef CONFIG_AUDIO_DUMMY
static uint16_t audio_callback_frames(uint32_t frequency, uint32_t requested)
{
    /* Bound the host period even when a game generates a large block at
     * once. In particular, SDL_CloseAudio waits for the current callback
     * thread when a focus change really does require a different format. */
    uint16_t frames = 1024;
    while (frames > 64 && (unsigned)frames * 100 > frequency)
    {
        frames /= 2;
    }

    return MIN(requested, frames);
}

// This is the callback function that SDL calls to get more audio samples.
// It reads data from sbuf (the ring buffer) and copies it into the stream
// buffer. If data runs out, the rest of the output is filled with silence's value.
static void sdlAudioCallback(void *userdata, Uint8 *stream, int len)
{
    // Fill the stream buffer with silence.
    SDL_memset(stream, spec.silence, len);

    /* A single guest write may reach us in separate page fragments. Keep
     * the tail in the ring until all channels of an S16 frame are present.
     * Playing that tail followed by silence would shift future samples. */
    const uint32_t frameBytes = spec.channels * sizeof(int16_t);
    const uint32_t available = MIN((uint32_t)len, audio_count);
    const uint32_t filledBytes = available - available % frameBytes;
    const uint32_t missingBytes = (uint32_t)len - filledBytes;

    /*
     * Copy at most to the physical end of the ring before wrapping.  The old
     * endIndex comparison could not distinguish "no wrap" from "wrapped
     * exactly back to the same index"; with a full-buffer callback and a
     * non-zero read index, that would try to copy past the end of sbuf.
     */
    const uint32_t firstHalfLen = MIN(filledBytes, CONFIG_SB_SIZE - sbufReadIndex);
    const uint32_t secondHalfLen = filledBytes - firstHalfLen;
    const uint32_t endIndex = (sbufReadIndex + filledBytes) % CONFIG_SB_SIZE;

    Assert(sbufReadIndex < CONFIG_SB_SIZE && endIndex < CONFIG_SB_SIZE, "Index error");

    // Copy data from the circular buffer into the stream.
    SDL_memcpy(stream, sbuf + sbufReadIndex, firstHalfLen);
    SDL_memcpy(stream + firstHalfLen, sbuf, secondHalfLen);

    // Update the read index and the count of audio data.
    sbufReadIndex = endIndex;
    audio_count -= filledBytes;
    stats.callbacks++;
    stats.played_bytes += filledBytes;

    /* A focus switch flushes the ring even when the new owner has no
     * audio. Keep those silent callbacks distinct from a running stream
     * that fell behind after submitting its first block. */
    if (filledBytes != 0)
    {
        audio_primed = true;
    }
    else if (!audio_primed)
    {
        stats.unprimed++;
    }

    if (missingBytes > 0)
    {
        stats.underrun_callbacks++;
        stats.underrun_bytes += missingBytes;
    }

    /* Only the emulation thread publishes the MMIO count on a register
     * read. A concurrent write here could overwrite a guest's append delta
     * between the bus store and entry into audio_io_handler(). */
}

static bool audio_guest_read_chunk(vaddr_t addr, size_t wanted, uint8_t **host, size_t *len)
{
    if (wanted == 0)
    {
        return false;
    }

    paddr_t paddr = 0;
    const int mmu = isa_mmu_check(addr, 1, MEM_TYPE_READ);

    if (mmu == MMU_DIRECT)
    {
        paddr = (paddr_t)addr;
    }
    else if (mmu == MMU_TRANSLATE)
    {
        const paddr_t ret = isa_mmu_translate(addr, 1, MEM_TYPE_READ);

        if ((ret & (paddr_t)AUDIO_PAGE_MASK) != MEM_RET_OK)
        {
            return false;
        }

        paddr = (ret & ~(paddr_t)AUDIO_PAGE_MASK) | (paddr_t)(addr & AUDIO_PAGE_MASK);
    }
    else
    {
        return false;
    }

    if (!in_pmem(paddr))
    {
        return false;
    }

    size_t chunk = AUDIO_PAGE_SIZE - (size_t)(addr & AUDIO_PAGE_MASK);
    const paddr_t pmem_end = (paddr_t)CONFIG_MBASE + (paddr_t)CONFIG_MSIZE;

    if ((paddr_t)(paddr + chunk) > pmem_end)
    {
        chunk = (size_t)(pmem_end - paddr);
    }

    if (chunk > wanted)
    {
        chunk = wanted;
    }

    *host = guest_to_host(paddr);
    *len = chunk;
    return chunk > 0;
}
#endif

static void append_audio_bytes(vaddr_t src, uint32_t len)
{
    if (len == 0)
    {
        return;
    }

#ifdef CONFIG_AUDIO_DUMMY
    Assert(len <= CONFIG_SB_SIZE, "Dummy audio append is larger than the stream buffer: append=%u size=%u", len, CONFIG_SB_SIZE);
    stats.appends++;
    stats.append_bytes += len;
    audio_count = 0;
    publish_audio_count();
#else
    /*
     * The count register is a delta-commit interface.  NEMU, not AM, owns the
     * live count because the host callback can consume bytes between two guest
     * instructions.  Copy the whole guest chunk and publish the new count while
     * the SDL audio lock is held, so producer and consumer never resurrect a
     * stale occupancy value.
     */
    lock_audio_counter();
    Assert(audio_count <= CONFIG_SB_SIZE, "Audio stream buffer count is invalid: count=%u size=%u", audio_count, CONFIG_SB_SIZE);
    Assert(len <= CONFIG_SB_SIZE - audio_count, "Audio stream buffer overflow: count=%u append=%u size=%u", audio_count, len, CONFIG_SB_SIZE);

    uint32_t writeIndex = (sbufReadIndex + audio_count) % CONFIG_SB_SIZE;
    size_t done = 0;

    while (done < len)
    {
        uint8_t *host = NULL;
        size_t src_chunk = 0;
        Assert(audio_guest_read_chunk(src + (vaddr_t)done, (size_t)len - done, &host, &src_chunk),
               "audio: cannot translate bulk source vaddr=" FMT_WORD, (word_t)(src + (vaddr_t)done));

        size_t dst_chunk = CONFIG_SB_SIZE - writeIndex;

        if (dst_chunk > src_chunk)
        {
            dst_chunk = src_chunk;
        }

        memcpy(sbuf + writeIndex, host, dst_chunk);
        writeIndex = (writeIndex + dst_chunk) % CONFIG_SB_SIZE;
        done += dst_chunk;
    }

    audio_count += len;
    stats.appends++;
    stats.append_bytes += len;
    audio_note_count();
    publish_audio_count();
    unlock_audio_counter();
#endif

    audio_stats_print(false);
}

static void audio_io_handler(uint32_t offset, int len, bool is_write)
{
    const int reg = offset / sizeof(uint32_t);
    Assert(reg >= reg_freq && reg < nr_reg,
           "The audio register is out size the bound. It should be %" PRIu32 " and %" PRIu32 ", but the value is %" PRIu32 ".\n", reg_freq, nr_reg,
           reg);

    if (is_write)
    {
        // The value has already been written into the mapped memory.
        const uint32_t val = audio_base[reg];

        switch (reg)
        {
        case reg_freq:
        {
            break;
        }

        case reg_channels:
        {
            break;
        }

        case reg_samples:
        {
            break;
        }

        case reg_bulk_src:
        case reg_bulk_len:
        {
            break;
        }

        case reg_count:
        {
#ifdef CONFIG_AUDIO_DUMMY
            /*
             * The dummy backend accepts the guest's MMIO protocol but has
             * no SDL callback thread to consume samples later.  Treat each
             * commit as immediately drained; otherwise a headless run would
             * fill the emulated stream buffer and block forever.
             */
            Assert(val <= CONFIG_SB_SIZE, "Dummy audio append is larger than the stream buffer: append=%u size=%u", val, CONFIG_SB_SIZE);
            audio_count = 0;
            publish_audio_count();
#else
            /*
             * AM writes a delta: the number of bytes just copied into the
             * stream buffer.  Keeping the real occupancy in audio_count
             * avoids a race where the SDL callback drains bytes between a
             * guest count read and a later guest count write.  The mapped
             * register cell is only the public view returned to reads.
             */
            lock_audio_counter();
            Assert(audio_count <= CONFIG_SB_SIZE, "Audio stream buffer count is invalid: count=%u size=%u", audio_count, CONFIG_SB_SIZE);
            Assert(val <= CONFIG_SB_SIZE - audio_count, "Audio stream buffer overflow: count=%u append=%u size=%u", audio_count, val, CONFIG_SB_SIZE);
            audio_count += val;
            stats.appends++;
            stats.append_bytes += val;
            audio_note_count();
            publish_audio_count();
            unlock_audio_counter();
            audio_stats_print(false);
#endif
            break;
        }

        case reg_bulk_cmd:
        {
            /*
             * Bulk append keeps the stream-buffer protocol but avoids the
             * historical byte-at-a-time MMIO path.  Large PAL/ONScripter
             * callbacks can otherwise spend so long crossing MMIO that the
             * host audio callback drains the queue faster than the guest can
             * refill it.
             */
            Assert(val == AUDIO_BULK_CMD_APPEND, "Unsupported audio bulk command: %u", val);
            append_audio_bytes((vaddr_t)audio_base[reg_bulk_src], audio_base[reg_bulk_len]);
            audio_base[reg_bulk_cmd] = 0;
            break;
        }

        // Do init and ignore write value.
        case reg_init:
        {
            Assert(val == 1, "The write value is not 1 in audio init, please check Abstract Machine.");

#ifndef CONFIG_AUDIO_DUMMY
            /* A seek or a foreground switch can reuse the SDL callback.
             * Reset both indices under its lock so the next AM write starts
             * at byte zero and cannot expose stale samples to the new owner. */
            if (audio_opened && (uint32_t)spec.freq == audio_base[reg_freq] && spec.channels == audio_base[reg_channels])
            {
                lock_audio_counter();
                reset_audio_stream();
                unlock_audio_counter();
                break;
            }
#endif

            close_audio_if_open();
            reset_audio_stream();

#ifndef CONFIG_AUDIO_DUMMY
            memset(&spec, 0, sizeof(spec));
            spec.freq = audio_base[reg_freq];
            spec.format = AUDIO_S16SYS;
            spec.channels = audio_base[reg_channels];
            spec.samples = audio_callback_frames(audio_base[reg_freq], audio_base[reg_samples]);
            spec.callback = sdlAudioCallback;
            spec.userdata = NULL;

            /*
             * NEMU stores guest PCM bytes exactly as they were written to
             * /dev/audio.  There is no conversion layer between the guest ring
             * buffer and this callback, so the callback stream must stay in
             * the same S16SYS/frequency/channel layout requested by the
             * guest.  Passing a non-NULL obtained spec lets SDL change the
             * callback format on some hosts; copying guest S16 bytes into
             * that changed format can make PAL audio sound warped or
             * distorted.  With obtained == NULL, SDL keeps the callback
             * format as requested and converts to the real hardware format
             * internally when needed.
             */
            if (SDL_OpenAudio(&spec, NULL) < 0)
            {
                printf("SDL_OpenAudio error: %s\n", SDL_GetError());
                exit(1);
            }

            if (audio_stats_enabled)
            {
                Log("audio: opened output at %d Hz, %u channels, %u frames per host callback", spec.freq, spec.channels, spec.samples);
            }

            // Unpause and start audio playback.
            audio_opened = true;
            SDL_PauseAudio(0);
#endif

            break;
        }

        default:
        {
            Assert(false, "Write to a wrong audio register, the value is %" PRIu32 ".\n", offset);
            break;
        }
        }

        return;
    }

    // Read operations for registers.
    switch (reg)
    {
    case reg_sbuf_size:
    {
        break;
    }

    case reg_count:
    {
        lock_audio_counter();
        publish_audio_count();
        unlock_audio_counter();
        break;
    }

    default:
    {
        break;
    }
    }
}

void init_audio()
{
    audio_stats_enabled = audio_env_flag_enabled("NEMU_AUDIO_STATS");
    audio_stats_last_us = get_time();

    if (audio_stats_enabled)
    {
        Log("audio: host stats enabled, print interval = %" PRIu64 " us", (uint64_t)AUDIO_STATS_INTERVAL_US);
    }

    uint32_t space_size = sizeof(uint32_t) * nr_reg;
    audio_base = (uint32_t *)new_space(space_size);

#ifdef CONFIG_HAS_PORT_IO
    add_pio_map("audio", CONFIG_AUDIO_CTL_PORT, audio_base, space_size, audio_io_handler);
#else
    add_mmio_map("audio", CONFIG_AUDIO_CTL_MMIO, audio_base, space_size, audio_io_handler);
#endif

    sbuf = (uint8_t *)new_space(CONFIG_SB_SIZE);
    add_mmio_map("audio-sbuf", CONFIG_SB_ADDR, sbuf, CONFIG_SB_SIZE, NULL);

    // Write out the stream buffer size to the register.
    // In AM, it will run as: init -> config -> ctrl.
    audio_base[reg_sbuf_size] = CONFIG_SB_SIZE;
    reset_audio_stream();

#ifndef CONFIG_AUDIO_DUMMY
    // Init subsystem in here before open device.

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0)
    {
        printf("SDL_InitSubSystem error: %s\n", SDL_GetError());
        exit(1);
    }
#endif
}
