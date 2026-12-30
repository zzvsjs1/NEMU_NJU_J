#include <NDL.h>
#include <SDL.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/audio.h>
#include <unistd.h>
#include "internal.h"

#include <pthread.h>
#include <time.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

static SDL_AudioSpec g_spec;
static int g_paused = 1;          // start paused per spec
static int g_device_frame_bytes;
static int g_device_capacity = 0;
static unsigned g_target_queue_callbacks;
static pthread_cond_t audio_change;
static pthread_t audio_thread;
static bool closing;
static _Thread_local unsigned g_audio_lock_depth;
static _Thread_local int audio_cancel_state;

#define MAX_PUSH_BYTES (64 * 1024)

/* Limit each refill so a busy mixer periodically releases the audio lock. */
#define DEFAULT_QUEUE_CALLBACKS 8
#define MAX_CALLBACKS_PER_REFILL 8

/* The five-game workload showed refill gaps near 67 ms at 60 Hz. Allow
 * another host callback, but start once a complete block covers the gap. */
#define PREFILL_RESERVE_MS 80

static int readExact(int fd, void *buf, size_t n);
static void refill_audio(void);

static int callback_period_ms(void)
{
    /* A small device or the staging buffer can shorten a callback. Use
     * that block's playback time so the worker wakes before the
     * nominal period would leave an empty device waiting for a refill. */
    const int limit = g_device_capacity > 0 && g_device_capacity < MAX_PUSH_BYTES ? g_device_capacity : MAX_PUSH_BYTES;
    const int block_frames = limit / g_device_frame_bytes;
    int frames = block_frames < g_spec.samples ? block_frames : g_spec.samples;

    /* When there is no second block to play during a refill, wake with
     * half a block in reserve. Larger queues can keep the usual cadence. */
    if (g_target_queue_callbacks == 1 || block_frames < 2 * frames)
    {
        frames = (frames + 1) / 2;
    }

    /* Round upwards so a sub-millisecond period still yields the CPU. */
    return 1 + (frames * 1000 - 1) / g_spec.freq;
}

static int lock_audio(void)
{
    /* Hold the underlying mutex once, even if a mixer callback re-enters
     * SDL. The condition wait can then always release it completely. Keep
     * cancellation disabled across device I/O until the outermost unlock. */
    if (!g_audio_lock_depth && SDL_LockInternal(&SDL_AudioMutex, &audio_cancel_state) < 0)
        return -1;

    ++g_audio_lock_depth;
    return 0;
}

static int create_audio_condition(void)
{
    pthread_condattr_t attributes;
    int error = pthread_condattr_init(&attributes);
    if (error)
        return error;

    error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
    if (!error)
        error = pthread_cond_init(&audio_change, &attributes);

    pthread_condattr_destroy(&attributes);
    return error;
}

static void *run_audio(void *argument)
{
    (void)argument;
    if (lock_audio() < 0)
        return NULL;

    /* Both the callback and the device write run under the mixer lock.
     * The wait releases it atomically, so pause, close and target changes
     * cannot be missed between checking the state and going to sleep. */
    while (!closing)
    {
        int error;
        if (g_paused || !g_spec.callback)
        {
            error = pthread_cond_wait(&audio_change, &SDL_AudioMutex);
        }
        else
        {
            refill_audio();
            if (g_paused)
                continue;

            struct timespec deadline;
            if (clock_gettime(CLOCK_MONOTONIC, &deadline) < 0)
            {
                perror("miniSDL: audio clock");
                break;
            }

            const int delay = callback_period_ms();
            deadline.tv_sec += delay / 1000;
            deadline.tv_nsec += (long)(delay % 1000) * 1000000;
            if (deadline.tv_nsec >= 1000000000)
            {
                ++deadline.tv_sec;
                deadline.tv_nsec -= 1000000000;
            }

            error = pthread_cond_timedwait(&audio_change, &SDL_AudioMutex, &deadline);
        }

        if (error && error != ETIMEDOUT)
        {
            fprintf(stderr, "miniSDL: audio wait failed (%d)\n", error);
            break;
        }
    }

    SDL_UnlockAudio();
    return NULL;
}

// very small helper for clamp
static inline int16_t clampS16(int x)
{
    if (x > 32767)
        return 32767;

    if (x < -32768)
        return -32768;
    return (int16_t)x;
}

static int alignDownToFrame(int bytes)
{
    if (bytes <= 0 || g_device_frame_bytes <= 0)
        return 0;
    return (bytes / g_device_frame_bytes) * g_device_frame_bytes;
}

static uint16_t rdLE16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rdLE32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int readLE32(int fd, uint32_t *out)
{
    uint8_t b[4];

    if (!readExact(fd, b, sizeof(b)))
        return 0;

    *out = rdLE32(b);
    return 1;
}

static int readS16Native(const uint8_t *p)
{
    int16_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static void writeS16Native(uint8_t *p, int16_t value)
{
    memcpy(p, &value, sizeof(value));
}

static int readExact(int fd, void *buf, size_t n)
{
    /*
     * WAV chunk headers are tiny but must be complete.  Keep retrying across
     * EINTR so a signal cannot make a valid asset look truncated to the loader.
     */
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;

    while (got < n)
    {
        ssize_t r = read(fd, p + got, n - got);

        if (r == 0)
            return 0; // EOF

        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            return 0;
        }

        got += (size_t)r;
    }

    return 1;
}

static int skipBytes(int fd, uint32_t n)
{
    // Some targets may not have lseek on /proc-like FS, fallback to read+discard
    uint8_t tmp[512];
    uint32_t left = n;

    while (left)
    {
        uint32_t chunk = left > sizeof(tmp) ? sizeof(tmp) : left;
        ssize_t r = read(fd, tmp, chunk);

        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            return 0;
        }

        if (r == 0)
            return 0;
        left -= (uint32_t)r;
    }

    return 1;
}

// Derive bytes_per_sample from SDL_AudioSpec.format for robustness.
static int bytesPerSampleFromFormat(uint16_t fmt)
{
    switch (fmt)
    {
    case AUDIO_S16SYS:
        return 2;
    case AUDIO_U8:
        return 1;
    // case AUDIO_F32SYS: return 4;
    default:
        return 0; // unsupported
    }
}

void SDL_SetAudioQueueTarget(unsigned callbacks)
{
    if (lock_audio() < 0)
        return;

    if (g_device_frame_bytes > 0)
    {
        g_target_queue_callbacks = callbacks ? callbacks : DEFAULT_QUEUE_CALLBACKS;
        pthread_cond_signal(&audio_change);
    }

    SDL_UnlockAudio();
}

static void reset_audio(void)
{
    g_paused = 1;
    NDL_CloseAudio();
    memset(&g_spec, 0, sizeof(g_spec));
    g_device_frame_bytes = 0;
    g_device_capacity = 0;
}

int SDL_OpenAudio(SDL_AudioSpec *desired, SDL_AudioSpec *obtained)
{
    if (!desired)
        return -1;

    const int bytes_per_sample = bytesPerSampleFromFormat(desired->format);
    const AudioConfig config = {.freq = desired->freq, .channels = desired->channels, .samples = desired->samples};

    if (bytes_per_sample == 0 || !audio_config_valid(&config))
    {
        return -1;
    }

    if ((int)desired->channels > INT_MAX / bytes_per_sample)
        return -1;

    const int bytes_per_frame = (int)desired->channels * bytes_per_sample;

    if ((int)desired->samples > INT_MAX / bytes_per_frame)
        return -1;

    if (lock_audio() < 0)
        return -1;

    if (g_device_frame_bytes)
    {
        SDL_UnlockAudio();
        return SDL_SetError("SDL_OpenAudio: device already open");
    }

    int error = create_audio_condition();
    if (error)
    {
        SDL_UnlockAudio();
        return SDL_SetError("SDL_OpenAudio: condition initialisation failed (%d)", error);
    }

    /* Keep the callback in the format requested by the application.
     * Only the transfer to NDL and its queue accounting use S16 frames. */
    memset(&g_spec, 0, sizeof(g_spec));
    g_spec = *desired;
    g_spec.silence = (desired->format == AUDIO_U8) ? 0x80 : 0x00;
    g_spec.padding = 0;
    g_spec.size = (uint32_t)((int)desired->samples * bytes_per_frame);

    g_device_frame_bytes = desired->channels * (int)sizeof(int16_t);
    g_target_queue_callbacks = DEFAULT_QUEUE_CALLBACKS;

    // init device
    NDL_OpenAudio(desired->freq, desired->channels, desired->samples);
    g_device_capacity = alignDownToFrame(NDL_QueryAudio());

    g_paused = 1; // playback starts paused

    error = pthread_create(&audio_thread, NULL, run_audio, NULL);
    if (error)
    {
        reset_audio();
        pthread_cond_destroy(&audio_change);
        SDL_UnlockAudio();
        return SDL_SetError("SDL_OpenAudio: cannot create callback thread (%d)", error);
    }

    if (obtained)
        *obtained = g_spec;

    SDL_UnlockAudio();

    return 0;
}

static int shutdown_audio(void)
{
    /* Joining from the callback or while holding its lock would deadlock. */
    if (g_audio_lock_depth)
        return SDL_SetError("SDL_CloseAudio: release the audio lock before closing");

    if (lock_audio() < 0)
        return -1;

    if (!g_device_frame_bytes)
    {
        SDL_UnlockAudio();
        return 0;
    }

    if (closing)
    {
        SDL_UnlockAudio();
        return SDL_SetError("SDL_CloseAudio: another thread is closing the device");
    }

    closing = true;
    g_paused = 1;
    pthread_cond_signal(&audio_change);
    SDL_UnlockAudio();

    /* Keep both the descriptor and callback state alive until the worker
     * has stopped. It needs the audio mutex once more to observe closing. */
    int error = pthread_join(audio_thread, NULL);
    if (error)
    {
        if (lock_audio() < 0)
            return -1;

        closing = false;
        SDL_UnlockAudio();
        return SDL_SetError("SDL_CloseAudio: cannot join callback thread (%d)", error);
    }

    if (lock_audio() < 0)
        return -1;

    reset_audio();
    pthread_cond_destroy(&audio_change);
    closing = false;
    SDL_UnlockAudio();
    return 0;
}

int SDL_ShutdownAudio(void)
{
    /* Joining releases the lock so the worker can finish. Keep cancellation
     * disabled across that gap until the descriptor and condition are gone. */
    int previous;
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &previous);
    int result = shutdown_audio();
    pthread_setcancelstate(previous, NULL);
    return result;
}

void SDL_CloseAudio(void)
{
    SDL_ShutdownAudio();
}

void SDL_PauseAudio(int pause_on)
{
    if (lock_audio() < 0)
        return;

    if (g_device_frame_bytes && !closing)
    {
        g_paused = pause_on != 0;
        pthread_cond_signal(&audio_change);
    }

    SDL_UnlockAudio();
}

// SDL_MixAudio (support S16 and U8)
void SDL_MixAudio(uint8_t *dst, const uint8_t *src, uint32_t len, int volume)
{
    if (!dst || !src || volume <= 0 || len == 0)
        return;

    if (volume > SDL_MIX_MAXVOLUME)
        volume = SDL_MIX_MAXVOLUME;

    if (lock_audio() < 0)
        return;

    const uint16_t format = g_spec.format;
    SDL_UnlockAudio();

    switch (format)
    {
    case AUDIO_U8:
    {
        // Unsigned 8-bit, 0..255 with midpoint at 128
        for (uint32_t i = 0; i < len; i++)
        {
            int d = (int)dst[i] - 128;
            int s = ((int)src[i] - 128) * volume / SDL_MIX_MAXVOLUME;
            int mixed = d + s;

            if (mixed > 127)
                mixed = 127;

            if (mixed < -128)
                mixed = -128;

            dst[i] = (uint8_t)(mixed + 128);
        }
        break;
    }

    case AUDIO_S16SYS:
    {
        // Native-endian S16SYS, using byte copies so unaligned buffers work.
        uint32_t samples = len / 2;

        for (uint32_t i = 0; i < samples; i++)
        {
            uint8_t *d = dst + i * 2;
            const uint8_t *s = src + i * 2;
            int mixed = readS16Native(d) + (readS16Native(s) * volume) / SDL_MIX_MAXVOLUME;
            writeS16Native(d, clampS16(mixed));
        }
        break;
    }

    default:
        break;
    }
}

SDL_AudioSpec *SDL_LoadWAV(const char *file, SDL_AudioSpec *spec, uint8_t **audio_buf, uint32_t *audio_len)
{
    if (!file || !spec || !audio_buf || !audio_len)
        return NULL;
    *audio_buf = NULL;
    *audio_len = 0;

    int fd = open(file, O_RDONLY | O_CLOEXEC);

    if (fd < 0)
        return NULL;

    // RIFF header: "RIFF" <size> "WAVE"
    char riff[4], wave[4];
    uint32_t riff_size;

    if (!readExact(fd, riff, 4) || !readLE32(fd, &riff_size) || !readExact(fd, wave, 4) || memcmp(riff, "RIFF", 4) != 0 ||
        memcmp(wave, "WAVE", 4) != 0)
    {
        close(fd);
        return NULL;
    }

    (void)riff_size;

    // Parse chunks until we find "fmt " and "data"
    int have_fmt = 0, have_data = 0;
    int parse_ok = 1;

    uint16_t audioFormat = 0;
    uint16_t numChannels = 0;
    uint32_t sampleRate = 0;
    uint16_t blockAlign = 0;
    uint16_t bitsPerSample = 0;

    uint32_t data_size = 0;
    uint8_t *data_ptr = NULL;

    while (1)
    {
        char id[4];
        uint32_t sz;

        /*
         * RIFF chunks may appear in either order and can include metadata that
         * SDL applications do not care about.  Walk the chunk list instead of
         * assuming a fixed 44-byte header layout.
         */
        if (!readExact(fd, id, 4))
            break;

        if (!readLE32(fd, &sz))
        {
            parse_ok = 0;
            break;
        }

        if (memcmp(id, "fmt ", 4) == 0)
        {
            // Expect at least PCM WAVEFORMAT header (16 bytes)
            uint8_t fmtbuf[32] = {0};

            if (sz < 16 || sz > sizeof(fmtbuf))
            {
                // read what we can, skip the rest
                uint32_t toread = sz > sizeof(fmtbuf) ? sizeof(fmtbuf) : sz;

                if (!readExact(fd, fmtbuf, toread))
                {
                    parse_ok = 0;
                    break;
                }

                if (sz > toread && !skipBytes(fd, sz - toread))
                {
                    parse_ok = 0;
                    break;
                }
            }
            else
            {
                if (!readExact(fd, fmtbuf, sz))
                {
                    parse_ok = 0;
                    break;
                }
            }

            audioFormat = rdLE16(&fmtbuf[0]);
            numChannels = rdLE16(&fmtbuf[2]);
            sampleRate = rdLE32(&fmtbuf[4]);
            // byteRate at [8..11]
            blockAlign = rdLE16(&fmtbuf[12]);
            bitsPerSample = rdLE16(&fmtbuf[14]);

            if (audioFormat != 1 /* PCM */)
            {
                // Compressed formats are not supported by this WAV decoder.
                parse_ok = 0;
                break;
            }

            if (numChannels == 0 || numChannels > UINT8_MAX || sampleRate == 0 || sampleRate > INT_MAX || (bitsPerSample != 8 && bitsPerSample != 16))
            {
                parse_ok = 0;
                break;
            }

            const uint32_t expectedAlign = (uint32_t)numChannels * (uint32_t)(bitsPerSample / 8);

            if (blockAlign == 0 || blockAlign != expectedAlign)
            {
                parse_ok = 0;
                break;
            }

            // If chunk size is odd, one padding byte follows

            if (sz & 1)
            {
                if (!skipBytes(fd, 1))
                {
                    parse_ok = 0;
                    break;
                }
            }

            have_fmt = 1;
        }
        else if (memcmp(id, "data", 4) == 0)
        {
            if (have_data)
            {
                if (!skipBytes(fd, sz))
                {
                    parse_ok = 0;
                    break;
                }

                if ((sz & 1) && !skipBytes(fd, 1))
                {
                    parse_ok = 0;
                    break;
                }
                continue;
            }

            // Allocate and read the whole PCM payload
            data_size = sz;
            data_ptr = (uint8_t *)malloc(data_size ? data_size : 1);

            if (!data_ptr)
                break;

            if (data_size && !readExact(fd, data_ptr, data_size))
            {
                free(data_ptr);
                data_ptr = NULL;
                parse_ok = 0;
                break;
            }

            // Pad byte if needed

            if (sz & 1)
            {
                if (!skipBytes(fd, 1))
                {
                    parse_ok = 0;
                    break;
                }
            }

            have_data = 1;
        }
        else
        {
            // Unknown chunk, skip its payload plus pad if odd

            if (!skipBytes(fd, sz))
            {
                parse_ok = 0;
                break;
            }

            if (sz & 1)
            {
                if (!skipBytes(fd, 1))
                {
                    parse_ok = 0;
                    break;
                }
            }
        }

        if (have_fmt && have_data)
            break;
    }

    close(fd);

    if (!parse_ok || !have_fmt || !have_data || !data_ptr)
    {
        if (data_ptr)
            free(data_ptr);
        return NULL;
    }

    if (blockAlign > 0)
        data_size -= data_size % blockAlign;

    // Fill spec from fmt
    memset(spec, 0, sizeof(*spec));
    spec->freq = (int)sampleRate;
    spec->channels = (uint8_t)numChannels;
    spec->format = (bitsPerSample == 8) ? AUDIO_U8 : AUDIO_S16SYS;
    spec->silence = (spec->format == AUDIO_U8) ? 0x80 : 0x00;
    // Choose a reasonable default buffer size for callback-driven playback
    spec->samples = 1024;
    spec->size = (uint32_t)spec->samples * spec->channels * (uint32_t)(bitsPerSample / 8);

    *audio_buf = data_ptr;
    *audio_len = data_size;
    return spec;
}

void SDL_FreeWAV(uint8_t *audio_buf)
{
    if (audio_buf)
        free(audio_buf);
}

void SDL_LockAudio(void)
{
    /* The public SDL 1.2 entry point can report errors only via SDL_GetError. */
    lock_audio();
}

void SDL_UnlockAudio(void)
{
    if (!g_audio_lock_depth)
    {
        SDL_SetError("SDL_UnlockAudio: audio lock not held");
        return;
    }

    if (!--g_audio_lock_depth)
    {
        SDL_UnlockInternal(&SDL_AudioMutex, audio_cancel_state);
    }
}

static void refill_audio(void)
{
    if (g_paused || !g_spec.callback || g_device_frame_bytes <= 0)
        return;

    const int writable_bytes = alignDownToFrame(NDL_QueryAudio());

    if (writable_bytes == 0)
        return;

    // A device may first report its full capacity after opening.
    if (writable_bytes > g_device_capacity)
        g_device_capacity = writable_bytes;

    const int capacity = g_device_capacity;
    const int callback_bytes = g_spec.samples * g_device_frame_bytes;
    const uint64_t requested_bytes = (uint64_t)callback_bytes * g_target_queue_callbacks;
    const int target_bytes = requested_bytes > (uint64_t)capacity ? capacity : (int)requested_bytes;
    int queued_bytes = capacity - writable_bytes;

    static int16_t samples[MAX_PUSH_BYTES / sizeof(int16_t)];
    int staged_bytes = 0;

    for (int calls = 0; calls < MAX_CALLBACKS_PER_REFILL && queued_bytes < target_bytes && !g_paused; ++calls)
    {
        int chunk_bytes = target_bytes - queued_bytes - staged_bytes;

        /* Recheck the watermark after every submission. A virtual stream
         * drains even while rendering and may always have a few bytes free.
         * Allow partial callbacks when less than one block remains. */
        if (queued_bytes >= callback_bytes && chunk_bytes < callback_bytes)
            break;

        if (chunk_bytes > callback_bytes)
            chunk_bytes = callback_bytes;

        if (chunk_bytes > MAX_PUSH_BYTES)
            chunk_bytes = MAX_PUSH_BYTES;

        chunk_bytes = alignDownToFrame(chunk_bytes);

        if (chunk_bytes == 0)
            break;

        int16_t *block = samples + staged_bytes / sizeof(int16_t);
        uint8_t *buffer = (uint8_t *)block;
        const bool expand = g_spec.format == AUDIO_U8;
        const int count = chunk_bytes / (int)sizeof(int16_t);
        g_spec.callback(g_spec.userdata, buffer, expand ? count : chunk_bytes);

        if (expand)
        {
            /* Expand backwards so no store overwrites an unread byte. Bias
             * unsigned silence to zero before scaling to signed PCM. */
            for (int i = count - 1; i >= 0; --i)
            {
                block[i] = (int16_t)((buffer[i] - 128) * 256);
            }
        }

        /* Rendering can span a focus change which discards the old queue.
         * Sample it before committing the block, while we can still rebuild
         * the prefill. The device can only consume samples until we write. */
        if (queued_bytes)
            queued_bytes = capacity - alignDownToFrame(NDL_QueryAudio());

        /* After a focus change the device can be empty. Submit the first
         * blocks together so that pre-emption between callbacks cannot
         * drain a short block. A long block can start on its own. Once
         * playback starts, send each block as soon as it is rendered. */
        staged_bytes += chunk_bytes;
        const bool can_stage = staged_bytes < target_bytes && staged_bytes <= MAX_PUSH_BYTES - callback_bytes;
        if (!queued_bytes && !g_paused && can_stage && calls + 1 < MAX_CALLBACKS_PER_REFILL)
        {
            /* Compare in byte-milliseconds without rounding frame rates. */
            if ((uint64_t)staged_bytes * 1000 < (uint64_t)g_spec.freq * g_device_frame_bytes * PREFILL_RESERVE_MS)
                continue;
        }

        if (NDL_PlayAudio(samples, staged_bytes) != staged_bytes)
            break;

        queued_bytes += staged_bytes;
        staged_bytes = 0;
    }
}

/* Older ports call this while decoding files. Only the worker may refill. */
void SDL_PumpAudio(void)
{
}
