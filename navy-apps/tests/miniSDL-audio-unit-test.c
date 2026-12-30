#include <NDL.h>
#include <SDL.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(cond) \
    do \
    { \
        if (!(cond)) \
        { \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
            exit(1); \
        } \
    } while (0)

static int fake_open_audio_calls = 0;
static int fake_close_audio_calls = 0;
static int fake_audio_freq = 0;
static int fake_audio_channels = 0;
static int fake_audio_samples = 0;
static int fake_audio_capacity = 0;
static int fake_audio_free = 0;
static int fake_audio_play_calls = 0;
static int fake_audio_played = 0;
static int first_write_bytes;
static int16_t last_samples[18];

void NDL_OpenAudio(int freq, int channels, int samples)
{
    fake_open_audio_calls++;
    fake_audio_freq = freq;
    fake_audio_channels = channels;
    fake_audio_samples = samples;
    fake_audio_free = fake_audio_capacity;
}

void NDL_CloseAudio(void)
{
    fake_close_audio_calls++;
}

int NDL_PlayAudio(void *buf, int len)
{
    CHECK(buf != NULL);
    CHECK(len >= 0);

    int accepted = len;
    if (accepted > fake_audio_free)
        accepted = fake_audio_free;

    if ((size_t)accepted <= sizeof(last_samples))
        memcpy(last_samples, buf, (size_t)accepted);

    fake_audio_free -= accepted;
    if (!fake_audio_play_calls)
        first_write_bytes = accepted;

    fake_audio_play_calls++;
    fake_audio_played += accepted;
    return accepted;
}

int NDL_QueryAudio(void)
{
    return fake_audio_free;
}

#include "../libs/libminiSDL/src/audio.c"

static int callback_calls = 0;
static int callback_bytes = 0;

static void fill_audio(void *userdata, uint8_t *stream, int len)
{
    (void)userdata;
    callback_calls++;
    callback_bytes += len;
    memset(stream, 0x5a, (size_t)len);
}

static void reset_fake_audio(int capacity)
{
    CHECK(fake_open_audio_calls == fake_close_audio_calls);
    fake_open_audio_calls = 0;
    fake_close_audio_calls = 0;
    fake_audio_freq = 0;
    fake_audio_channels = 0;
    fake_audio_samples = 0;
    fake_audio_capacity = capacity;
    fake_audio_free = capacity;
    fake_audio_play_calls = 0;
    fake_audio_played = 0;
    first_write_bytes = 0;
    callback_calls = 0;
    callback_bytes = 0;
}

/* The device starts paused. Hold the worker's lock across each scenario
 * and step its real refill loop explicitly, without racing wall time. */
static void open_test_device(SDL_AudioSpec *spec, SDL_AudioSpec *obtained)
{
    CHECK(SDL_OpenAudio(spec, obtained) == 0);
    SDL_LockAudio();
}

static void start_playback(void)
{
    SDL_PauseAudio(0);
    refill_audio();
}

static void close_test_device(void)
{
    SDL_PauseAudio(1);
    SDL_UnlockAudio();
    CHECK(SDL_ShutdownAudio() == 0);
}

static SDL_AudioSpec valid_spec(void)
{
    SDL_AudioSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.freq = 44100;
    spec.format = AUDIO_S16SYS;
    spec.channels = 2;
    spec.samples = 1024;
    spec.callback = fill_audio;
    return spec;
}

static void test_open_audio_rejects_invalid_runtime_inputs(void)
{
    reset_fake_audio(65536);

    SDL_AudioSpec spec = valid_spec();
    SDL_AudioSpec obtained;
    memset(&obtained, 0, sizeof(obtained));

    spec.format = 0x9999;
    CHECK(SDL_OpenAudio(&spec, &obtained) == -1);
    CHECK(fake_open_audio_calls == 0);

    spec = valid_spec();
    spec.channels = 0;
    CHECK(SDL_OpenAudio(&spec, &obtained) == -1);
    CHECK(fake_open_audio_calls == 0);

    spec = valid_spec();
    spec.channels = 9;
    CHECK(SDL_OpenAudio(&spec, &obtained) == -1);
    CHECK(fake_open_audio_calls == 0);

    spec = valid_spec();
    spec.samples = 0;
    CHECK(SDL_OpenAudio(&spec, &obtained) == -1);
    CHECK(fake_open_audio_calls == 0);
}

static void test_open_audio_fills_obtained_transfer_size(void)
{
    reset_fake_audio(65536);

    SDL_AudioSpec spec = valid_spec();
    SDL_AudioSpec obtained;
    memset(&obtained, 0, sizeof(obtained));

    open_test_device(&spec, &obtained);
    CHECK(fake_open_audio_calls == 1);
    CHECK(fake_audio_freq == 44100);
    CHECK(fake_audio_channels == 2);
    CHECK(fake_audio_samples == 1024);
    CHECK(obtained.size == 4096);
    close_test_device();
}

static void fill_unsigned_audio(void *userdata, uint8_t *stream, int len)
{
    (void)userdata;
    const uint8_t samples[] = {0, 128, 255, 1, 127, 129};
    CHECK(len > 0 && (size_t)len <= sizeof(samples));
    memcpy(stream, samples, (size_t)len);
    callback_calls++;
    callback_bytes += len;
}

static void test_unsigned_samples_use_signed_device_frames(void)
{
    SDL_AudioSpec spec = valid_spec();
    SDL_AudioSpec obtained;
    spec.format = AUDIO_U8;
    spec.callback = fill_unsigned_audio;
    spec.freq = 1000;
    spec.samples = 3;

    /* Three stereo frames use six callback bytes and twelve device bytes.
     * A second block fits, but a one-block target must leave that space free. */
    reset_fake_audio(24);
    open_test_device(&spec, &obtained);
    CHECK(obtained.size == 6 && obtained.silence == 128 && obtained.format == AUDIO_U8);
    SDL_SetAudioQueueTarget(1);
    start_playback();
    CHECK(callback_calls == 1 && callback_bytes == 6 && fake_audio_free == 12);
    const int16_t expected[] = {-32768, 0, 32512, -32512, -256, 256};
    CHECK(memcmp(last_samples, expected, sizeof(expected)) == 0);
    close_test_device();

    /* A device smaller than one callback can only take complete S16
     * frames. Its refill deadline follows the frames that actually fit. */
    reset_fake_audio(11);
    open_test_device(&spec, NULL);
    start_playback();
    CHECK(callback_calls == 1 && callback_bytes == 4 && fake_audio_free == 3);
    CHECK(memcmp(last_samples, expected, 4 * sizeof(int16_t)) == 0);
    CHECK(callback_period_ms() == 1);
    close_test_device();
}

static void test_short_queue_refills_before_empty(void)
{
    SDL_AudioSpec spec = valid_spec();
    spec.freq = 8000;
    spec.samples = 80;

    const int block = spec.samples * spec.channels * (int)sizeof(int16_t);
    reset_fake_audio(4 * block);
    open_test_device(&spec, NULL);
    SDL_SetAudioQueueTarget(1);
    start_playback();
    CHECK(callback_bytes == block);

    /* A low-latency request leaves no second block to cover the time
     * spent scheduling and filling the next callback. */
    fake_audio_free += block / 2;
    refill_audio();
    CHECK(callback_bytes == block + block / 2 && fake_audio_free == 3 * block);
    CHECK(callback_period_ms() == 5);

    /* Restore the ordinary cadence when multiple blocks fit again. */
    SDL_SetAudioQueueTarget(2);
    refill_audio();
    CHECK(fake_audio_free == 2 * block && callback_period_ms() == 10);
    close_test_device();

    /* With five milliseconds of capacity, only the worker should wake
     * halfway through the block, rounded up to three milliseconds. */
    reset_fake_audio(block / 2);
    open_test_device(&spec, NULL);
    start_playback();
    CHECK(callback_bytes == block / 2 && callback_period_ms() == 3);
    close_test_device();
}

static void fill_numbered_block(void *userdata, uint8_t *stream, int len)
{
    CHECK(len == 6);
    memset(stream, 128 + ++callback_calls, (size_t)len);

    if (userdata && callback_calls == *(const int *)userdata)
        SDL_PauseAudio(1);
}

static void test_empty_queue_submits_a_complete_prefill(void)
{
    SDL_AudioSpec spec = valid_spec();
    spec.format = AUDIO_U8;
    spec.samples = 3;
    spec.callback = fill_numbered_block;
    reset_fake_audio(sizeof(last_samples));
    open_test_device(&spec, NULL);
    start_playback();

    /* A focus switch can discard the queue without reopening the device.
     * The first write must preserve callback boundaries and sample order,
     * including when the next block expands in the same staging buffer. */
    CHECK(callback_calls == 3 && fake_audio_play_calls == 1);
    CHECK(fake_audio_free == 0);
    fake_audio_free = fake_audio_capacity;
    refill_audio();
    CHECK(callback_calls == 6 && fake_audio_play_calls == 2);

    for (int i = 0; i < 18; ++i)
    {
        CHECK(last_samples[i] == (4 + i / 6) * 256);
    }

    close_test_device();

    /* A callback can pause a device before the prefill reaches its target.
     * Deliver the rendered samples exactly once and stop calling the mixer. */
    int pause_at = 2;
    spec.userdata = &pause_at;
    reset_fake_audio(sizeof(last_samples));
    open_test_device(&spec, NULL);
    start_playback();
    refill_audio();
    CHECK(callback_calls == 2 && fake_audio_play_calls == 1 && fake_audio_played == 24);
    close_test_device();

    /* Three-channel frames do not divide the staging area evenly. Send
     * two complete callbacks before rendering beyond the scratch buffer. */
    spec = valid_spec();
    spec.freq = 192000;
    spec.channels = 3;
    spec.samples = 4000;
    reset_fake_audio(96000);
    open_test_device(&spec, NULL);
    start_playback();
    CHECK(callback_calls == 4 && fake_audio_play_calls == 3 && fake_audio_free == 0);
    close_test_device();
}

static void test_prefill_avoids_waiting_for_large_callbacks(void)
{
    /* At 44.1 kHz four 1024-frame blocks and one 4096-frame block give
     * the same initial reserve. Do not wait for the rest of a large queue
     * before starting playback, or shorten the requested queue target. */
    for (int frames = 1024; frames <= 4096; frames *= 4)
    {
        reset_fake_audio(65536);
        SDL_AudioSpec spec = valid_spec();
        spec.samples = frames;
        open_test_device(&spec, NULL);
        start_playback();
        CHECK(first_write_bytes == 16384);
        CHECK(fake_audio_played == (frames == 1024 ? 32768 : 65536));
        close_test_device();
    }
}

static void test_unpause_prefill_uses_watermark_not_whole_device(void)
{
    reset_fake_audio(65536);

    SDL_AudioSpec spec = valid_spec();
    open_test_device(&spec, NULL);
    start_playback();

    /*
     * A 1024-sample stereo S16 callback is 4096 bytes.  The low-underrun
     * watermark keeps eight callbacks queued, not the full 64 KiB device.
     */
    CHECK(callback_calls == 8);
    CHECK(callback_bytes == 32768);
    CHECK(fake_audio_played == 32768);
    CHECK(fake_audio_free == 32768);

    refill_audio();
    CHECK(callback_calls == 8);
    CHECK(fake_audio_played == 32768);
    close_test_device();
}

static void try_replacing_device(void *userdata, uint8_t *stream, int len)
{
    fill_audio(NULL, stream, len);

    if (callback_calls == 2)
    {
        CHECK(SDL_ShutdownAudio() < 0);
        CHECK(SDL_OpenAudio(userdata, NULL) < 0);
    }
}

static void test_callback_cannot_replace_device(void)
{
    SDL_AudioSpec next = valid_spec();
    SDL_AudioSpec spec = valid_spec();
    spec.format = AUDIO_U8;
    spec.callback = try_replacing_device;
    spec.userdata = &next;

    /* Both requests fail under the callback lock. Complete the original
     * U8 prefill and expand it once into S16 device frames. */
    reset_fake_audio(65536);
    open_test_device(&spec, NULL);
    start_playback();
    CHECK(fake_open_audio_calls == 1 && fake_close_audio_calls == 0);
    CHECK(callback_calls == 8 && callback_bytes == 16384 && fake_audio_played == 32768);
    close_test_device();

    reset_fake_audio(65536);
    open_test_device(&next, NULL);
    start_playback();
    CHECK(callback_bytes == 32768 && fake_audio_played == 32768);
    close_test_device();
}

static void fill_audio_while_device_plays(void *userdata, uint8_t *stream, int len)
{
    int *drains_remaining = userdata;

    if (*drains_remaining > 0)
    {
        CHECK(len <= fake_audio_capacity - fake_audio_free);
        fake_audio_free += len;
        --*drains_remaining;
    }

    fill_audio(NULL, stream, len);
}

static void test_refill_accounts_for_device_consumption_during_render(void)
{
    reset_fake_audio(65536);

    int drains_remaining = 0;
    SDL_AudioSpec spec = valid_spec();
    SDL_AudioSpec obtained;
    spec.callback = fill_audio_while_device_plays;
    spec.userdata = &drains_remaining;

    open_test_device(&spec, &obtained);
    start_playback();

    const int chunk_bytes = (int)obtained.size;
    const int free_at_watermark = fake_audio_free;

    // One block starts the refill. The device consumes two more during rendering.
    int calls_before = callback_calls;
    fake_audio_free += chunk_bytes;
    drains_remaining = 2;

    refill_audio();

    CHECK(drains_remaining == 0);
    CHECK(callback_calls - calls_before == 3);
    CHECK(fake_audio_free == free_at_watermark);

    // A device consuming every newly rendered block must still let the game regain control.
    calls_before = callback_calls;
    fake_audio_free += chunk_bytes;
    drains_remaining = MAX_CALLBACKS_PER_REFILL + 1;

    refill_audio();

    CHECK(callback_calls - calls_before == MAX_CALLBACKS_PER_REFILL);
    CHECK(drains_remaining == 1);
    CHECK(fake_audio_free == free_at_watermark + chunk_bytes);

    close_test_device();
}

static void drain_during_callback(void *userdata, uint8_t *stream, int len)
{
    int *drain = userdata;
    fake_audio_free += *drain;
    CHECK(fake_audio_free <= fake_audio_capacity);
    *drain = 0;
    fill_audio(NULL, stream, len);
}

static void test_refill_observes_a_focus_change_during_render(void)
{
    const int block = 4096;
    int drain = 0;
    SDL_AudioSpec spec = valid_spec();
    spec.callback = drain_during_callback;
    spec.userdata = &drain;
    reset_fake_audio(4 * block);
    open_test_device(&spec, NULL);
    start_playback();
    CHECK(fake_audio_free == 0);

    /* The old virtual queue had three blocks when rendering started.
     * A focus change clears it before we submit the new block. */
    fake_audio_free = block;
    drain = 3 * block;
    fake_audio_play_calls = 0;
    refill_audio();
    CHECK(fake_audio_play_calls == 1 && first_write_bytes == 4 * block);

    /* The virtual device advances throughout rendering. Do not chase
     * the last few bytes with a succession of tiny callbacks. */
    fake_audio_free = block;
    drain = 376;
    int before = callback_calls;
    refill_audio();
    CHECK(callback_calls == before + 1 && fake_audio_free == 376);
    close_test_device();
}

static void test_queue_target_changes_take_effect_on_the_next_refill(void)
{
    reset_fake_audio(65536);
    SDL_AudioSpec spec = valid_spec();
    SDL_AudioSpec obtained;

    open_test_device(&spec, &obtained);
    const int chunk = (int)obtained.size;

    SDL_SetAudioQueueTarget(12);
    CHECK(callback_calls == 0);

    start_playback();
    CHECK(callback_calls == 8); // Unpause still respects the per-refill limit.

    refill_audio();
    CHECK(fake_audio_free == fake_audio_capacity - 12 * chunk);

    SDL_SetAudioQueueTarget(0);
    refill_audio();

    CHECK(callback_calls == 12);
    CHECK(fake_audio_free == fake_audio_capacity - 12 * chunk);

    // The old queue drains naturally. At seven blocks one refill restores eight.
    fake_audio_free += 5 * chunk;
    refill_audio();

    CHECK(callback_calls == 13);
    CHECK(fake_audio_free == fake_audio_capacity - 8 * chunk);

    SDL_SetAudioQueueTarget(UINT_MAX);
    refill_audio();
    CHECK(fake_audio_free == 0);

    close_test_device();

    SDL_SetAudioQueueTarget(2); // A closed device cannot configure the next open.
    open_test_device(&spec, NULL);
    start_playback();
    refill_audio();
    CHECK(fake_audio_free == fake_audio_capacity - 8 * chunk);

    close_test_device();
}

static void test_queue_target_honours_small_or_late_capacity(void)
{
    reset_fake_audio(0);
    SDL_AudioSpec spec = valid_spec();
    SDL_AudioSpec obtained;

    open_test_device(&spec, &obtained);
    SDL_SetAudioQueueTarget(12);
    start_playback();

    CHECK(callback_calls == 0);

    const int chunk = (int)obtained.size;
    fake_audio_capacity = fake_audio_free = 16 * chunk;

    refill_audio();
    refill_audio();

    CHECK(fake_audio_free == fake_audio_capacity - 12 * chunk);

    close_test_device();

    // Capacity can be smaller than one normal callback. Keep frames intact.
    reset_fake_audio(chunk / 2 + 1);
    open_test_device(&spec, NULL);
    SDL_SetAudioQueueTarget(UINT_MAX);
    start_playback();

    CHECK(callback_bytes == chunk / 2);
    CHECK(fake_audio_free == 1);

    close_test_device();
}

static void test_legacy_pump_cannot_drive_callbacks(void)
{
    reset_fake_audio(65536);

    SDL_AudioSpec spec = valid_spec();
    open_test_device(&spec, NULL);
    SDL_PauseAudio(0);
    SDL_PumpAudio();
    CHECK(callback_calls == 0 && fake_audio_played == 0);

    refill_audio();
    CHECK(callback_calls == 8 && fake_audio_played == 32768);
    close_test_device();
}

static void write_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;

    while (len > 0)
    {
        ssize_t written = write(fd, p, len);
        CHECK(written > 0);
        p += written;
        len -= (size_t)written;
    }
}

static void write_u16le(int fd, uint16_t value)
{
    uint8_t b[2];
    b[0] = (uint8_t)(value & 0xff);
    b[1] = (uint8_t)(value >> 8);
    write_all(fd, b, sizeof(b));
}

static void write_u32le(int fd, uint32_t value)
{
    uint8_t b[4];
    b[0] = (uint8_t)(value & 0xff);
    b[1] = (uint8_t)(value >> 8);
    b[2] = (uint8_t)(value >> 16);
    b[3] = (uint8_t)(value >> 24);
    write_all(fd, b, sizeof(b));
}

static char *make_pcm_wav(uint16_t channels, uint16_t bits_per_sample, uint16_t block_align, uint32_t data_size, int include_pad)
{
    char template[] = "/tmp/minisdl-audio-XXXXXX";
    int fd = mkstemp(template);
    CHECK(fd >= 0);

    const uint32_t fmt_size = 16;
    const uint32_t riff_size = 4 + 8 + fmt_size + 8 + data_size;
    const uint32_t sample_rate = 44100;
    const uint32_t byte_rate = sample_rate * block_align;

    write_all(fd, "RIFF", 4);
    write_u32le(fd, riff_size);
    write_all(fd, "WAVE", 4);
    write_all(fd, "fmt ", 4);
    write_u32le(fd, fmt_size);
    write_u16le(fd, 1);
    write_u16le(fd, channels);
    write_u32le(fd, sample_rate);
    write_u32le(fd, byte_rate);
    write_u16le(fd, block_align);
    write_u16le(fd, bits_per_sample);
    write_all(fd, "data", 4);
    write_u32le(fd, data_size);

    for (uint32_t i = 0; i < data_size; i++)
    {
        uint8_t byte = (uint8_t)i;
        write_all(fd, &byte, 1);
    }

    if ((data_size & 1) && include_pad)
    {
        uint8_t pad = 0;
        write_all(fd, &pad, 1);
    }

    CHECK(close(fd) == 0);
    return strdup(template);
}

static void test_load_wav_rejects_bad_block_align(void)
{
    char *path = make_pcm_wav(2, 16, 2, 8, 1);
    SDL_AudioSpec spec;
    uint8_t *audio = NULL;
    uint32_t len = 0;

    CHECK(SDL_LoadWAV(path, &spec, &audio, &len) == NULL);
    CHECK(audio == NULL);
    CHECK(len == 0);

    unlink(path);
    free(path);
}

static void test_load_wav_truncates_partial_frame_data(void)
{
    char *path = make_pcm_wav(2, 16, 4, 5, 1);
    SDL_AudioSpec spec;
    uint8_t *audio = NULL;
    uint32_t len = 0;

    CHECK(SDL_LoadWAV(path, &spec, &audio, &len) == &spec);
    CHECK(audio != NULL);
    CHECK(len == 4);
    CHECK(spec.freq == 44100);
    CHECK(spec.channels == 2);
    CHECK(spec.format == AUDIO_S16SYS);

    SDL_FreeWAV(audio);
    unlink(path);
    free(path);
}

static void test_load_wav_rejects_missing_odd_chunk_pad(void)
{
    char *path = make_pcm_wav(2, 16, 4, 5, 0);
    SDL_AudioSpec spec;
    uint8_t *audio = NULL;
    uint32_t len = 0;

    CHECK(SDL_LoadWAV(path, &spec, &audio, &len) == NULL);
    CHECK(audio == NULL);
    CHECK(len == 0);

    unlink(path);
    free(path);
}

static void test_mix_audio_ignores_unknown_format(void)
{
    uint8_t dst[4] = {1, 2, 3, 4};
    uint8_t src[4] = {100, 100, 100, 100};
    uint8_t before[4];
    memcpy(before, dst, sizeof(before));

    g_spec.format = 0x9999;
    SDL_MixAudio(dst, src, sizeof(dst), SDL_MIX_MAXVOLUME);
    CHECK(memcmp(dst, before, sizeof(dst)) == 0);
}

int main(void)
{
    test_open_audio_rejects_invalid_runtime_inputs();
    test_open_audio_fills_obtained_transfer_size();
    test_short_queue_refills_before_empty();
    test_empty_queue_submits_a_complete_prefill();
    test_prefill_avoids_waiting_for_large_callbacks();
    test_callback_cannot_replace_device();
    test_unsigned_samples_use_signed_device_frames();
    test_unpause_prefill_uses_watermark_not_whole_device();
    test_refill_accounts_for_device_consumption_during_render();
    test_refill_observes_a_focus_change_during_render();
    test_queue_target_changes_take_effect_on_the_next_refill();
    test_queue_target_honours_small_or_late_capacity();
    test_legacy_pump_cannot_drive_callbacks();
    test_load_wav_rejects_bad_block_align();
    test_load_wav_truncates_partial_frame_data();
    test_load_wav_rejects_missing_odd_chunk_pad();
    test_mix_audio_ignores_unknown_format();
    puts("miniSDL audio unit tests passed");
    return 0;
}
