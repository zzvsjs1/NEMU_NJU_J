#define _GNU_SOURCE
#include "../player.h"
#include "flac_fixture.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/audio.h>
#include <sys/ioctl.h>
#include <sys/synth.h>
#include <unistd.h>

/* Only the guest devices are simulated. The player opens and parses a
 * real SMF, WAV or FLAC file and uses the same device protocol as on Nanos. */
enum
{
    SYNTH = 300,
    AUDIO,
    CAPACITY = 65536
};

static int16_t output[CAPACITY / sizeof(int16_t)];
static int output_rate;
static bool file_read_error;
static size_t file_bytes;
static int synth_open, audio_open, synth_open_error, fail_config, fail_read, fail_write;
static int queued, frames, note_on, note_off, patch, volume, peak;
static int past_notes, sustained, pedal, silenced;
static int pending, status_error, stalled;
static bool queue_midi;
static uint8_t *history;
static size_t history_size, history_limit;
static int parameter_count;
static uint8_t parameters[32];
static uint32_t model, rate, port, released;
static int fail_port;

/* Capture the wire bytes and the number of frames rendered before each
 * write. No synthesiser samples should be requested to switch ports. */
static struct
{
    int frame;
    uint32_t port;
    size_t length;
    uint8_t data[11];
} wire[128];
static int writes;

static int sent_at(uint32_t output_port, const char *message, size_t length)
{
    for (int i = 0; i < writes; ++i)
    {
        if (wire[i].port == output_port && wire[i].length == length && !memcmp(wire[i].data, message, length))
        {
            return wire[i].frame;
        }
    }

    return -1;
}

/* The fixtures use display channel 2 (wire index 1). Keep the file bytes
 * literal so an incorrect encoder cannot silently change the input too. */
enum
{
    TEST_PROGRAM = MIDI_PROGRAM_CHANGE | 1,
    TEST_CONTROL = MIDI_CONTROL_CHANGE | 1,
    TEST_PRESS = MIDI_NOTE_ON | 1,
    TEST_RELEASE = MIDI_NOTE_OFF | 1,
    TEST_DATA_ENTRY = 6,
    TEST_VOLUME = 7,
    TEST_SUSTAIN = 64,
    TEST_RPN_LSB = 100,
    TEST_RPN_MSB = 101,
    TEST_ALL_SOUND_OFF = 120,
    TEST_ALL_NOTES_OFF = 123
};

int __real_open(const char *, int, ...);
int __real_close(int);
ssize_t __real_read(int, void *, size_t);
ssize_t __real_write(int, const void *, size_t);

/* Device selection is part of open(). Keep these paths independent
 * of the helper used by the player so a swapped mapping is detected. */
static const char *const synth_paths[] = {
    [SYNTH_MODEL_SC55] = "/dev/sc55",
    [SYNTH_MODEL_SC88PRO] = "/dev/sc88pro",
    [SYNTH_MODEL_SD90] = "/dev/sd90",
};

int __wrap_open(const char *path, int flags, ...)
{
    for (uint32_t i = 0; i < SYNTH_MODEL_COUNT; ++i)
    {
        if (strcmp(path, synth_paths[i]))
        {
            continue;
        }

        assert(!synth_open && flags == (O_RDWR | O_CLOEXEC));

        if (synth_open_error)
        {
            errno = synth_open_error;
            return -1;
        }

        synth_open = 1;
        model = i;
        port = rate = released = 0;
        writes = 0;
        frames = peak = 0;
        past_notes = sustained = pedal = silenced = 0;
        parameter_count = 0;
        note_on = note_off = patch = volume = -1;
        return SYNTH;
    }

    if (!strcmp(path, "/dev/audio"))
    {
        assert(!audio_open && flags == (O_RDWR | O_CLOEXEC));
        audio_open = 1;
        return AUDIO;
    }

    return __real_open(path, flags);
}

int __wrap_close(int fd)
{
    if (fd == SYNTH)
    {
        assert(synth_open);
        synth_open = 0;

        if (history)
        {
            pending = 0;
            history_size = 0;
        }
    }
    else if (fd == AUDIO)
    {
        assert(audio_open);
        audio_open = 0;
    }
    else
    {
        return __real_close(fd);
    }

    return 0;
}

int __wrap_ioctl(int fd, unsigned long op, ...)
{
    va_list ap;
    va_start(ap, op);

    if (fd == SYNTH && op == SYNTH_GET_PENDING)
    {
        assert(synth_open);
        *va_arg(ap, uint32_t *) = pending;
        va_end(ap);

        if (status_error)
        {
            errno = status_error;
            return -1;
        }

        return 0;
    }

    if (fd == SYNTH)
    {
        uint32_t value = *va_arg(ap, uint32_t *);
        assert(synth_open);

        if (op == SYNTH_SET_PORT)
        {
            assert(rate && model != SYNTH_MODEL_SC55 && value <= 1);

            if (fail_port)
            {
                va_end(ap);
                return -1;
            }

            port = value;
        }
        else
        {
            assert(op == SYNTH_SET_SAMPLE_RATE && !rate && value == (model == SYNTH_MODEL_SD90 ? 44100u : 32000u));
            rate = value;
        }
    }
    else
    {
        AudioConfig *cfg = va_arg(ap, AudioConfig *);
        assert(fd == AUDIO && audio_open && op == AUDIO_SET_CONFIG);
        assert(cfg->channels == 2 && cfg->samples > 0);
        output_rate = cfg->freq;

        if (synth_open)
            assert(rate && (uint32_t)output_rate == rate);
        queued = 0;
    }

    va_end(ap);
    return fail_config == fd ? -1 : 0;
}

ssize_t __wrap_read(int fd, void *out, size_t bytes)
{
    if (fd == SYNTH)
    {
        assert(synth_open && bytes && bytes % 4 == 0);

        if (pending && !stalled)
        {
            int consumed = history ? 2048 : 1;
            pending = pending > consumed ? pending - consumed : 0;
        }

        if (fail_read)
        {
            return (ssize_t)bytes - 1;
        }

        for (size_t i = 0; i < bytes / 2; ++i)
        {
            ((int16_t *)out)[i] = (i % 2) ? -2000 : 2000;
        }

        frames += (int)(bytes / 4);
    }
    else if (fd == AUDIO)
    {
        assert(audio_open && bytes == sizeof(int32_t));
        *(int32_t *)out = CAPACITY - queued;
    }
    else
    {
        if (file_read_error)
        {
            errno = EIO;
            return -1;
        }

        ssize_t n = __real_read(fd, out, bytes);

        if (n > 0)
        {
            file_bytes += (size_t)n;
        }

        return n;
    }

    return (ssize_t)bytes;
}

/* With optimisation glibc fortifies variable-size reads, including the
 * partial PCM block at a MIDI event boundary. Keep its capacity check. */
ssize_t __wrap___read_chk(int fd, void *out, size_t bytes, size_t capacity)
{
    assert(bytes <= capacity);
    return __wrap_read(fd, out, bytes);
}

ssize_t __wrap_write(int fd, const void *data, size_t bytes)
{
    if (fd == SYNTH)
    {
        assert(synth_open && bytes);

        if (fail_write == SYNTH)
        {
            return (ssize_t)bytes - 1;
        }

        const uint8_t *m = data;

        if (history)
        {
            /* This fixture sends only to B. Enforce the guaranteed empty
             * input capacity and record even packets larger than our log. */
            assert(port == 1 && history_size + bytes <= history_limit);

            if ((size_t)pending + bytes > 65440)
            {
                return -1;
            }

            if ((m[0] & MIDI_TYPE_MASK) == MIDI_CONTROL_CHANGE || m[0] == 0x9f)
            {
                assert(bytes == 3);
            }

            memcpy(history + history_size, m, bytes);
            history_size += bytes;
            pending += (int)bytes;
            return (ssize_t)bytes;
        }

        if (queue_midi)
        {
            pending += (int)bytes;
        }

        assert(rate && writes < (int)(sizeof(wire) / sizeof(wire[0])) && bytes <= sizeof(wire[0].data));
        wire[writes].frame = frames;
        wire[writes].port = port;
        wire[writes].length = bytes;
        memcpy(wire[writes++].data, m, bytes);

        if (m[0] == TEST_PROGRAM)
        {
            assert(bytes == 2);
            patch = m[1];
        }

        /* At the end of the track the player batches pedal-up and All
         * Notes Off in one write. Check both messages and their order. */
        if ((m[0] & MIDI_TYPE_MASK) == MIDI_CONTROL_CHANGE && bytes == 6)
        {
            assert(m[1] == TEST_SUSTAIN && !m[2]);
            assert(m[3] == m[0] && m[4] == TEST_ALL_NOTES_OFF && !m[5]);
            released |= UINT32_C(1) << (port * 16 + (m[0] & MIDI_CHANNEL_MASK));
        }
        else if (m[0] == TEST_CONTROL || m[0] == TEST_PRESS || m[0] == TEST_RELEASE)
        {
            assert(bytes == 3);
        }

        if (m[0] == TEST_CONTROL && m[1] == TEST_VOLUME)
        {
            volume = m[2];
        }

        /* Middle C times the first fixture. Keys 62 and 63 distinguish
         * a completed note from one still latched by the sustain pedal. */
        if (m[0] == TEST_PRESS && m[1] == 60 && m[2] == 100)
        {
            note_on = frames;
        }

        if (m[0] == TEST_RELEASE && m[1] == 60)
        {
            note_off = frames;
        }

        if (m[0] == TEST_PRESS && m[1] == 62 && m[2])
        {
            ++past_notes;
        }

        if (m[0] == TEST_CONTROL && m[1] == TEST_SUSTAIN)
        {
            pedal = m[2];
        }

        if (m[0] == TEST_CONTROL && m[1] == TEST_ALL_SOUND_OFF)
        {
            ++silenced;
        }

        if (m[0] == TEST_CONTROL && (m[1] == TEST_RPN_LSB || m[1] == TEST_RPN_MSB || m[1] == TEST_DATA_ENTRY))
        {
            assert(parameter_count + 2 <= (int)sizeof(parameters));
            parameters[parameter_count++] = m[1];
            parameters[parameter_count++] = m[2];
        }

        /* MIDI switch values 0..63 mean off, 64..127 mean on. */
        if (m[0] == TEST_PRESS && m[1] == 63 && m[2] && pedal >= 64)
        {
            ++sustained;
        }
    }
    else if (fd == AUDIO)
    {
        assert(audio_open && bytes % 4 == 0 && queued + bytes <= CAPACITY);

        if (fail_write == AUDIO)
        {
            return (ssize_t)bytes - 1;
        }

        memcpy((uint8_t *)output + queued, data, bytes);
        queued += (int)bytes;

        if (synth_open)
        {
            const int16_t *pcm = data;
            assert(pcm[0] == -pcm[1]);
            peak = pcm[0];
        }
    }
    else
    {
        return __real_write(fd, data, bytes);
    }

    return (ssize_t)bytes;
}

static void drain(Player *p, int rounds)
{
    while (rounds-- > 0 && p->state == PLAYING)
    {
        queued = 0;
        assert(!player_pump(p));
    }
}

/* Keep an odd-sized metadata chunk before the samples. A fixed 44-byte
 * offset would turn its padding and the data header into audible samples. */
static const uint8_t mono[] = {
    'R', 'I', 'F', 'F', 50, 0, 0, 0, 'W', 'A', 'V', 'E',
    'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0, 0x44, 0xac, 0, 0,
    0x44, 0xac, 0, 0, 1, 0, 8, 0,
    'J', 'U', 'N', 'K', 1, 0, 0, 0, 42, 0,
    'd', 'a', 't', 'a', 4, 0, 0, 0, 0, 128, 192, 255
};

static void save(const char *path, const uint8_t *data, size_t size)
{
    int fd = open(path, O_WRONLY | O_TRUNC);
    assert(fd >= 0 && write(fd, data, size) == (ssize_t)size && !close(fd));
}

static void test_ports(Player *p, const char *path)
{
    /* The same key and channel sound on both ports. The master volume
     * packet goes to B. A third, unsupported port must not alias A or B. */
    const uint8_t midi[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 2, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 19,
        0, 0xcf, 4, 0, 0xbf, 7, 64, 0, 0x9f, 60, 70,
        96, 0x8f, 60, 0, 96, 0xff, 0x2f, 0,
        'M', 'T', 'r', 'k', 0, 0, 0, 48,
        0, 0xff, 0x21, 1, 1,
        0, 0xf0, 7, 0x7f, 0x7f, 4, 1, 0, 64, 0xf7,
        0, 0xcf, 33, 0, 0xbf, 7, 90, 0, 0x9f, 60, 110,
        0, 0xff, 0x21, 1, 2, 0, 0x9f, 60, 127,
        0, 0xff, 0x21, 1, 1, 96, 0x8f, 60, 0, 96, 0xff, 0x2f, 0,
    };
    save(path, midi, sizeof(midi));
    assert(!player_load(p, path) && p->model == SYNTH_MODEL_SC55 && player_channels(p) == 16 && p->duration == MIDI_SECOND);
    assert(!player_play(p) && model == SYNTH_MODEL_SC55 && !player_pump(p));
    assert(sent_at(0, "\x9f\x3c\x46", 3) == 0 && sent_at(0, "\x9f\x3c\x6e", 3) == 0);
    assert(sent_at(0, "\x9f\x3c\x7f", 3) == 0 && p->level[15] && !p->level[31]);
    assert(player_set_model(p, SYNTH_MODEL_COUNT) && p->model == SYNTH_MODEL_SC55 && p->state == PLAYING);

    /* Switching in flight preserves 48 ms of score time. The UART drain
     * precedes both notes, and consumes no time on the score clock. */
    pending = 3;
    assert(!player_set_model(p, SYNTH_MODEL_SD90) && model == SYNTH_MODEL_SD90 && output_rate == 32000);
    assert(p->state == PLAYING && player_channels(p) == 32 && p->duration == 4410000 && p->position == 211680);
    assert(!pending && frames == 3 * 512 && queued == 3 * 512 * 4);
    assert(sent_at(1, "\xf0\x7f\x7f\x04\x01\0\x40\xf7", 8) == 0);
    assert(sent_at(0, "\xcf\x04", 2) == 0 && sent_at(1, "\xcf\x21", 2) == 0);
    assert(sent_at(0, "\xbf\x07\x40", 3) == 0 && sent_at(1, "\xbf\x07\x5a", 3) == 0);
    assert(sent_at(0, "\x9f\x3c\x46", 3) == frames && sent_at(1, "\x9f\x3c\x6e", 3) == frames);
    assert(p->level[15] == 70 && p->level[31] == 110);

    /* Keep the old output rate until the last queued frame has played.
     * A pending rate change must leave the new synthesiser clock still. */
    queued = 512 * 4;
    assert(!player_pump(p) && queued == 512 * 4 && output_rate == 32000 && frames == 3 * 512 && p->position == 211680);
    queued = 0;
    assert(!player_pump(p) && output_rate == 44100 && queued == 5 * 512 * 4 && p->position == 211680 + 5 * 512 * 100);

    const uint32_t last_channel = UINT32_C(1) << 31;
    assert(!player_set_muted(p, last_channel) && p->muted_channels == last_channel);
    assert(p->level[15] && !p->level[31] && sent_at(1, "\xbf\x78\0", 3) == frames && sent_at(0, "\xbf\x78\0", 3) < 0);
    assert(!player_seek(p, 4410000 / 4) && p->level[15] && !p->level[31]);
    assert(sent_at(1, "\xcf\x21", 2) == 0 && sent_at(1, "\x9f\x3c\x6e", 3) < 0);
    drain(p, 256);
    assert(sent_at(0, "\x8f\x3c\0", 3) == 11025 && sent_at(1, "\x8f\x3c\0", 3) == 11025);
    assert(p->state == FINISHED && frames == 33075 + 22050 && released == UINT32_MAX);

    assert(!player_set_muted(p, 0) && !player_set_model(p, SYNTH_MODEL_SC88PRO));
    assert(p->state == FINISHED && p->position == MIDI_SECOND && p->duration == MIDI_SECOND);
    assert(!player_play(p) && !player_pump(p) && model == SYNTH_MODEL_SC88PRO && output_rate == 32000);
    assert(sent_at(1, "\x9f\x3c\x6e", 3) == 0 && sent_at(0, "\x9f\x3c\x7f", 3) < 0 && sent_at(1, "\x9f\x3c\x7f", 3) < 0);
    assert(p->level[15] && p->level[31] > p->level[15]);

    /* Neither a same-rate switch nor cancelling a pending clock change
     * should reconfigure the audio queue and discard its contents. */
    assert(!player_set_model(p, SYNTH_MODEL_SC55) && queued == 3 * 512 * 4);
    assert(!player_set_model(p, SYNTH_MODEL_SD90) && !player_pump(p) && output_rate == 32000 && queued == 3 * 512 * 4);
    assert(!player_set_model(p, SYNTH_MODEL_SC88PRO) && !player_pump(p) && queued == 3 * 512 * 4 && p->position == 153600);

    player_pause(p);
    assert(!player_set_model(p, SYNTH_MODEL_SD90) && p->state == PAUSED && p->position == 211680 && !audio_open && !synth_open);

    /* Paused switches defer both opens. Retrying an unavailable device
     * must leave the same position ready for another model. */
    fail_config = SYNTH;
    assert(player_play(p) && p->state == PAUSED && p->position == 211680 && !audio_open && !synth_open);
    fail_config = AUDIO;
    assert(player_play(p) && p->state == PAUSED && p->position == 211680 && !audio_open && !synth_open);
    fail_config = 0;
    assert(!player_set_model(p, SYNTH_MODEL_SC88PRO) && p->position == 153600 && !player_play(p));
    assert(!player_set_model(p, SYNTH_MODEL_SD90) && p->position == 211680);
    assert(!player_play(p) && rate == 44100 && p->level[15] && p->level[31]);

    /* An unavailable model can be replaced or retried without losing
     * the place in the track. Invalid model IDs leave playback running. */
    fail_config = SYNTH;
    assert(player_set_model(p, SYNTH_MODEL_SC88PRO) && p->model == SYNTH_MODEL_SC88PRO);
    assert(p->state == PAUSED && p->position == 153600 && !audio_open && !synth_open);
    fail_config = 0;
    assert(!player_set_model(p, SYNTH_MODEL_SD90) && !player_play(p) && p->position == 211680);

    fail_port = 1;
    assert(player_seek(p, 4410000 / 4) && p->state == STOPPED && !audio_open && !synth_open);
    fail_port = 0;
    assert(!player_set_model(p, SYNTH_MODEL_SC55) && p->state == STOPPED);

    assert(!player_play(p) && !player_pump(p) && !player_set_model(p, SYNTH_MODEL_SD90));
    queued = 0;
    fail_config = AUDIO;
    assert(player_pump(p) && p->state == PAUSED && p->position == 211680 && !audio_open && !synth_open);
    fail_config = 0;
    assert(!player_play(p) && output_rate == 44100 && p->position == 211680);
    player_stop(p);
    assert(!player_set_model(p, SYNTH_MODEL_SC55));
}

static void test_large_history(Player *p, const char *path)
{
    /* An oversized SysEx followed by a paced parameter sweep and a full
     * bank of ordinary controllers. The last held note must follow them. */
    enum { PAYLOAD = 131072, PARAMETERS = 43000, CONTROLS = 16 * 112 };
    const uint8_t header[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 0,
        0, 0xff, 0x21, 1, 1,
        0, 0xf0, 0x88, 0x80, 0, // Three-byte length of 131072.
    };
    size_t size = sizeof(header) + PAYLOAD + 4 * (PARAMETERS + CONTROLS) + 8;
    uint8_t *midi = malloc(size);
    assert(midi);
    memcpy(midi, header, sizeof(header));

    for (int i = 0; i < 4; ++i)
    {
        midi[21 - i] = (size - 22) >> (8 * i);
    }

    uint8_t *payload = midi + sizeof(header);

    for (int i = 0; i < PAYLOAD - 1; ++i)
    {
        payload[i] = i % 127;
    }

    payload[PAYLOAD - 1] = 0xf7;
    uint8_t *messages = payload + PAYLOAD;
    uint8_t *cursor = messages;

    for (int i = 0; i < PARAMETERS; ++i)
    {
        memcpy(cursor, (uint8_t[]){1, 0xbf, 98 + i % 4, i % 128}, 4);
        cursor += 4;
    }

    for (int channel = 0; channel < 16; ++channel)
    {
        for (int cc = 0; cc < 120; ++cc)
        {
            if (cc != 6 && cc != 38 && (cc < 96 || cc > 101))
            {
                memcpy(cursor, (uint8_t[]){1, 0xb0 | channel, cc, 76}, 4);
                cursor += 4;
            }
        }
    }

    assert(cursor + 8 == midi + size);
    memcpy(cursor, "\x01\x9f\x3c\x64\x60\xff\x2f\0", 8);
    save(path, midi, size);
    assert(!player_set_model(p, SYNTH_MODEL_SC88PRO) && !player_load(p, path));
    assert(!player_seek(p, p->duration - 100));

    history_limit = 1 + PAYLOAD + 3 * (PARAMETERS + CONTROLS + 1);
    history = malloc(history_limit);
    assert(history && !player_play(p) && frames > 0 && !queued && p->position == p->duration - 100);
    assert(history_size == history_limit && pending == 3 && p->level[31] == 100);
    assert(history[0] == 0xf0 && !memcmp(history + 1, payload, PAYLOAD));

    for (int i = 0; i < PARAMETERS + CONTROLS + 1; ++i)
    {
        assert(!memcmp(history + 1 + PAYLOAD + 3 * i, messages + 4 * i + 1, 3));
    }

    assert(!player_set_model(p, SYNTH_MODEL_SD90) && model == SYNTH_MODEL_SD90 && frames > 0 && !queued);
    assert(history_size == history_limit && pending == 3 && p->level[31] == 100);

    free(midi);
    free(history);
    history = NULL;
    assert(!player_pump(p) && !pending);
    player_stop(p);
}

static void test_split_mute(Player *p, const char *path)
{
    /* After the closing F7, a new escape carries a complete channel
     * message. The muted B16 must stay silent when this Note On arrives. */
    const uint8_t midi[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 34,
        0, 0x9f, 60, 70, 0, 0xff, 0x21, 1, 1, 0, 0x9f, 61, 90,
        0, 0xf0, 2, 0x7e, 0x7f, 96, 0xf7, 3, 9, 1, 0xf7,
        0, 0xf7, 3, 0x9f, 62, 100, 96, 0xff, 0x2f, 0,
    };
    save(path, midi, sizeof(midi));
    assert(!player_set_model(p, SYNTH_MODEL_SD90) && !player_load(p, path));

    for (int pass = 0; pass < 3; ++pass)
    {
        /* Repeat after a seek inside the packet, then cancel B's mute
         * before the last fragment. A's mute always takes effect at once. */
        int end = pass ? 11025 : 22050;
        assert(!player_set_muted(p, 0) && !player_seek(p, pass ? 1102500 : 0));
        assert(!player_play(p) && !player_pump(p) && p->level[15] && p->level[31]);
        assert(!player_set_muted(p, UINT32_C(0x80008000)) && !p->level[15] && !p->level[31]);
        assert(sent_at(0, "\xbf\x78\0", 3) == frames && sent_at(1, "\xbf\x78\0", 3) < 0);

        if (pass == 2)
        {
            assert(!player_set_muted(p, UINT32_C(0x8000)));
        }

        int next = writes;
        drain(p, 128);
        assert(wire[next].frame == end && !memcmp(wire[next].data, "\x09\x01\xf7", 3));
        assert(sent_at(1, "\xbf\x78\0", 3) == (pass == 2 ? -1 : end));
        assert(sent_at(1, "\x9f\x3e\x64", 3) == (pass == 2 ? end : -1));
    }

    assert(!player_set_muted(p, 0));
    player_stop(p);
}

static void test_split_reset(Player *p, const char *path)
{
    /* The earlier GM2 reset is superseded by a fragmented GM1 reset on B.
     * An interleaved program change on A must not break B's SysEx. */
    const uint8_t midi[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 70,
        0, 0x9f, 60, 70,
        0, 0xf0, 2, 0x7e, 0x7f, 0, 0xf7, 3, 9, 3, 0xf7,
        0, 0x9f, 61, 80,
        0, 0xf0, 7, 0x7f, 0x7f, 4, 1, 0, 64, 0xf7,
        0, 0xff, 0x21, 1, 1, 0, 0x9f, 62, 90,
        24, 0xf0, 2, 0x7e, 0x7f,
        0, 0xff, 0x21, 1, 0, 0, 0xcf, 33, 0, 0xff, 0x21, 1, 1,
        24, 0xf7, 3, 9, 1, 0xf7,
        0, 0x9f, 63, 110, 48, 0xff, 0x2f, 0,
    };
    save(path, midi, sizeof(midi));
    assert(!player_set_model(p, SYNTH_MODEL_SD90) && !player_load(p, path) && !player_play(p));
    drain(p, 128);
    assert(sent_at(1, "\xf0\x7e\x7f", 3) == 5513 && sent_at(1, "\x09\x01\xf7", 3) == 11025);

    /* One byte clears per simulated PCM read. Drain the earlier 8-byte
     * packet first, and the 6-byte reset only once its last fragment lands. */
    queue_midi = true;
    assert(!player_seek(p, 1653750) && !player_play(p));
    queue_midi = false;
    assert(writes == 4 && sent_at(0, "\xf0\x7f\x7f\x04\x01\0\x40\xf7", 8) == 0);
    assert(sent_at(1, "\xf0\x7e\x7f", 3) == 8 * 512 && sent_at(1, "\x09\x01\xf7", 3) == 8 * 512);
    assert(sent_at(1, "\x9f\x3f\x6e", 3) == 14 * 512 + 2205 && pending == 3);
    assert(!p->level[15] && p->level[31] == 110 && p->position == 1653750);
    assert(!player_pump(p) && !pending);

    /* At the final fragment's exact time, recover the held notes before
     * starting the unfinished SysEx. A note between F0 and F7 cancels it. */
    assert(!player_seek(p, 1102500) && p->level[15] == 80 && p->level[31] == 90);
    int prefix = writes - 1;
    assert(wire[prefix].port == 1 && wire[prefix].length == 3 && !memcmp(wire[prefix].data, "\xf0\x7e\x7f", 3));
    assert(!player_pump(p) && wire[prefix + 1].port == 1 && sent_at(1, "\x09\x01\xf7", 3) == 2205);
    player_stop(p);
    assert(!player_set_model(p, SYNTH_MODEL_SC55));
}

static void test_seek_resets(Player *p, const char *path)
{
    /* SC-88Pro double module mode makes GS Reset local to its port. */
    uint8_t gs[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 47,
        0, 0xf0, 10, 0x41, 0x10, 0x42, 0x12, 0, 0, 0x7f, 1, 0, 0xf7,
        0, 0x9f, 60, 70,
        0, 0xff, 0x21, 1, 1, 0, 0x9f, 61, 80,
        0, 0xf0, 10, 0x41, 0x10, 0x42, 0x12, 0x40, 0, 0x7f, 0, 0x41, 0xf7,
        0, 0x9f, 62, 90, 96, 0xff, 0x2f, 0,
    };
    save(path, gs, sizeof(gs));
    assert(!player_set_model(p, SYNTH_MODEL_SC88PRO) && !player_load(p, path));
    assert(!player_seek(p, MIDI_SECOND / 4) && !player_play(p));
    assert(frames == 3200 && wire[1].frame == 1600 && p->position == MIDI_SECOND / 4);
    assert(sent_at(0, "\x9f\x3c\x46", 3) == 3200 && sent_at(1, "\x9f\x3d\x50", 3) < 0 && sent_at(1, "\x9f\x3e\x5a", 3) == 3200);

    /* A mode command for another device leaves single module mode active.
     * The subsequent GS Reset then discards pre-reset notes on both ports. */
    gs[22 + 4] = 0x11;
    save(path, gs, sizeof(gs));
    assert(!player_load(p, path) && !player_seek(p, MIDI_SECOND / 4) && !player_play(p));
    assert(frames == 1600 && !p->level[15] && p->level[31] == 90);

    /* The SD-90 applies GM2 to both banks. Several superseded resets cost
     * a single 50 ms recovery interval after the MIDI receiver drains. */
    const uint8_t gm[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 55,
        0, 0x9f, 60, 70,
        0, 0xff, 0x21, 1, 1, 0, 0x9f, 61, 80,
        48, 0xf0, 5, 0x7e, 0x7f, 9, 1, 0xf7,
        0, 0xf0, 5, 0x7e, 0x7f, 9, 3, 0xf7,
        0, 0xf0, 5, 0x7e, 0x7f, 9, 3, 0xf7,
        0, 0xf0, 7, 0x7f, 0x7f, 4, 1, 0, 64, 0xf7,
        0, 0x9f, 62, 90, 48, 0xff, 0x2f, 0,
    };
    save(path, gm, sizeof(gm));
    assert(!player_load(p, path) && !player_set_model(p, SYNTH_MODEL_SD90));
    assert(!player_seek(p, 1102500) && !player_play(p) && !frames && writes == 2);
    assert(!player_pump(p) && writes == 7 && wire[6].frame == 0); // Resets at the target belong to normal playback.
    pending = 3;
    assert(!player_seek(p, 1653750) && writes == 3 && frames == 3 * 512 + 2205);
    assert(sent_at(1, "\xf0\x7e\x7f\x09\x03\xf7", 6) == 3 * 512 && sent_at(1, "\xf0\x7f\x7f\x04\x01\0\x40\xf7", 8) == frames);
    assert(!p->level[15] && p->level[31] == 90 && sent_at(1, "\x9f\x3e\x5a", 3) == frames);
    assert(!queued && p->position == 1653750);

    /* A short read during recovery cannot be reported as a valid seek. */
    fail_read = 1;
    assert(player_seek(p, 1653750) && p->state == STOPPED && !synth_open && !audio_open);
    fail_read = 0;
}

static void test_sd90_timing(Player *p, const char *path)
{
    /* At 96 PPQN each tick occupies 229.6875 SD-90 frames. Rounding each
     * delta would drift by 30 frames within the very first quarter note. */
    uint8_t midi[22 + 96 * 4 + 4] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 1, 0x84,
    };

    for (int i = 0; i < 96; ++i)
    {
        memcpy(midi + 22 + i * 4, "\x01\x91\x3c\x64", 4);
    }

    memcpy(midi + sizeof(midi) - 4, "\0\xff\x2f\0", 4);
    save(path, midi, sizeof(midi));
    assert(!player_set_model(p, SYNTH_MODEL_SD90) && !player_load(p, path) && p->duration == 2205000);

    for (int speed = 100; speed <= 150; speed += 50)
    {
        p->speed = speed;
        assert(!player_play(p));
        drain(p, 128);
        int quarter = speed == 100 ? 22050 : 14700;
        assert(p->state == FINISHED && frames == quarter + 22050 && writes == 96 + 32);

        for (int tick = 1; tick <= 96; ++tick)
        {
            assert(wire[tick - 1].frame == (quarter * tick + 95) / 96);
        }
    }

    p->speed = 100;
    assert(!player_seek(p, 1102500) && !player_play(p));
    assert(writes == 1 && !player_pump(p)); // One recovered note, then the event exactly at the seek point.
    assert(wire[1].frame == 0 && wire[2].frame == 230);

    /* 22050 PPQN at 120 BPM makes each tick exactly one SD-90 frame.
     * Switch ports either side of the 512-frame callback boundary. */
    const uint8_t boundary[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x56, 0x22,
        'M', 'T', 'r', 'k', 0, 0, 0, 27,
        0x83, 0x7f, 0x91, 60, 100,
        1, 0xff, 0x21, 1, 1, 0, 0x91, 61, 100,
        1, 0xff, 0x21, 1, 0, 0, 0x91, 62, 100,
        0, 0xff, 0x2f, 0,
    };
    save(path, boundary, sizeof(boundary));
    assert(!player_load(p, path) && !player_play(p) && !player_pump(p));
    assert(sent_at(0, "\x91\x3c\x64", 3) == 511 && sent_at(1, "\x91\x3d\x64", 3) == 512 && sent_at(0, "\x91\x3e\x64", 3) == 513);

    /* The event on the very last tick lies at frame 735 or 735.00147.
     * It must be sent before release and never before its first eligible frame. */
    uint8_t final_tick[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 1, 0xe0,
        'M', 'T', 'r', 'k', 0, 0, 0, 15,
        0, 0xff, 0x51, 3, 7, 0xa1, 0x20,
        16, 0x91, 60, 100, 0, 0xff, 0x2f, 0,
    };

    for (int extra = 0; extra <= 1; ++extra)
    {
        final_tick[22 + 6] = 0x20 + extra;
        save(path, final_tick, sizeof(final_tick));
        assert(!player_load(p, path));

        for (int speed = 100; speed <= 150; speed += 50)
        {
            int expected = (speed == 100 ? 735 : 490) + extra;
            p->speed = speed;
            assert(!player_play(p));
            drain(p, 128);
            assert(note_on == expected && wire[1].frame == expected && frames == expected + 22050);
            assert(p->state == FINISHED && p->position == p->duration);
        }
    }

    p->speed = 100;
    player_stop(p);
    assert(!player_set_model(p, SYNTH_MODEL_SC55));
}

static void put32(uint8_t *dst, uint32_t value)
{
    for (int i = 0; i < 4; ++i)
        dst[i] = value >> (8 * i);
}

static void test_wav_samples(Player *p, const char *path)
{
    /* One stereo frame in each encoding. The extensible variant contains
     * the PCM GUID and 24 valid bits in a 32-bit container. */
    uint8_t stereo[] = {
        'R', 'I', 'F', 'F', 68, 0, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 40, 0, 0, 0, 0xfe, 0xff, 2, 0, 0x80, 0xbb, 0, 0,
        0, 0xdc, 5, 0, 8, 0, 32, 0, 22, 0, 24, 0, 3, 0, 0, 0,
        1, 0, 0, 0, 0, 0, 16, 0, 128, 0, 0, 170, 0, 56, 155, 113,
        'd', 'a', 't', 'a', 8, 0, 0, 0, 0, 0, 0, 0x40, 0, 0, 0, 0x80
    };
    save(path, stereo, sizeof(stereo));
    assert(!player_load(p, path) && !player_play(p) && !player_pump(p));
    assert(output_rate == 48000 && queued == 4 && output[0] == 16384 && output[1] == -32768);

    stereo[59] ^= 1;
    save(path, stereo, sizeof(stereo));
    assert(player_load(p, path));
    stereo[59] ^= 1;
    stereo[44] = 3;
    stereo[38] = 32;
    put32(stereo + 68, 0x3f000000); // 0.5
    put32(stereo + 72, 0xbfc00000); // -1.5, clipped
    save(path, stereo, sizeof(stereo));
    assert(!player_load(p, path) && !player_play(p) && !player_pump(p));
    assert(queued == 4 && output[0] == 16384 && output[1] == -32768);

    static const struct
    {
        uint32_t left, right;
        int expected_l, expected_r;
    } values[] = {
        {0x3f800000, 0xbf800000, 32767, -32768}, // +/-1.0
        {0x7fc00000, 0x00000001, 0, 0},         // NaN and a subnormal
        {0x7f800000, 0xff800000, 32767, -32768}, // Infinities
        {0x38000000, 0xb8000000, 1, -1},         // One S16 unit
        {0x37ffffff, 0x3f7fffff, 0, 32767}       // Immediately below one unit and full scale
    };

    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
    {
        put32(stereo + 68, values[i].left);
        put32(stereo + 72, values[i].right);
        save(path, stereo, sizeof(stereo));
        assert(!player_load(p, path) && !player_play(p) && !player_pump(p));
        assert(output[0] == values[i].expected_l && output[1] == values[i].expected_r);
    }

    stereo[44] = 1;
    stereo[38] = stereo[34] = 24;
    stereo[32] = stereo[64] = 6;
    stereo[4] = 66;
    put32(stereo + 28, 288000);
    memcpy(stereo + 68, "\xff\x00\x40\xff\x00\xc0", 6);
    save(path, stereo, sizeof(stereo) - 2);
    assert(!player_load(p, path) && !player_play(p) && !player_pump(p));
    assert(queued == 4 && output[0] == 16384 && output[1] == -16384);

    /* Invalid alignment, compression, partial frames and oversized chunks. */
    stereo[32] = 4;
    save(path, stereo, sizeof(stereo) - 2);
    assert(player_load(p, path));
    stereo[32] = 6;
    stereo[44] = 7;
    save(path, stereo, sizeof(stereo) - 2);
    assert(player_load(p, path));
    stereo[44] = 1;
    stereo[64] = 5;
    save(path, stereo, sizeof(stereo) - 2);
    assert(player_load(p, path));
    put32(stereo + 64, UINT32_MAX);
    save(path, stereo, sizeof(stereo) - 2);
    assert(player_load(p, path) && p->state == PLAYING);
}

static void test_stream(Player *p, const char *path)
{
    uint8_t header[] = {
        'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0, 0, 0x7d, 0, 0,
        0, 0xf4, 1, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0
    };
    /* A sparse 20-second file crosses the MIDI size limit. Write distinct
     * samples either side of a read boundary and at the very end. */
    const int bytes = 20 * 32000 * 4;
    put32(header + 4, bytes + 36);
    put32(header + 40, bytes);
    save(path, header, sizeof(header));
    int fd = open(path, O_WRONLY);
    const uint8_t samples[] = {0, 4, 0, 8, 0, 12, 0, 16};
    assert(fd >= 0 && pwrite(fd, samples, 8, 44 + 8192 - 4) == 8);
    assert(pwrite(fd, samples, 8, 44 + bytes - 8) == 8 && !close(fd));
    assert(!player_load(p, path) && p->duration == 20 * MIDI_SECOND && !player_play(p));
    p->speed = 50;
    drain(p, 3);
    assert(output[2 * 1023] == 2048 && output[2 * 1023 + 1] == 3072);
    player_pause(p);
    assert(!player_play(p) && p->position == 2304 * 100);
    p->speed = 100;
    assert(!player_seek(p, p->duration - 200) && !player_pump(p));
    assert(queued == 8 && output[0] == 1024 && output[3] == 4096);
    assert(!player_seek(p, 0) && !truncate(path, 44));
    assert(player_pump(p) && p->state == STOPPED && !audio_open);

    /* At 192 kHz three callbacks cover only 8 ms. Cover at least 48 ms
     * during a redraw, without growing the queue on subsequent pumps. */
    put32(header + 24, 192000);
    put32(header + 28, 192000 * 4);
    save(path, header, sizeof(header));
    assert(!truncate(path, 44 + bytes));
    assert(!player_load(p, path) && !player_play(p) && !player_pump(p));
    assert(output_rate == 192000 && queued == 192 * 48 * 4);
    assert(!player_pump(p) && queued == 192 * 48 * 4);

    /* Even slow sources need a second block while the first is playing. */
    put32(header + 24, 8000);
    put32(header + 28, 8000 * 4);
    save(path, header, sizeof(header));
    assert(!truncate(path, 44 + bytes));
    assert(!player_load(p, path) && !player_play(p) && !player_pump(p));
    assert(output_rate == 8000 && queued == 2 * 512 * 4);

    /* Selecting the synth for the next MIDI track leaves live PCM alone. */
    assert(!player_set_model(p, SYNTH_MODEL_SD90) && p->model == SYNTH_MODEL_SD90);
    assert(audio_open && !synth_open && player_rate(p) == 8000 && p->state == PLAYING && p->position == 102400 && queued == 4096);
    assert(!player_set_model(p, SYNTH_MODEL_SC55));
}

static void test_flac(Player *p)
{
    char path[] = "/tmp/NavyMusicPlayer.XXXXXX.FlAc";
    int fd = mkstemps(path, 5);
    assert(fd >= 0 && !close(fd));
    save_flac(path);
    p->volume = p->speed = 100;
    synth_open_error = EBUSY;
    assert(!player_load(p, path) && !p->score && !synth_open);
    assert(p->duration == 3101 * 100 && player_rate(p) == 44100);
    assert(!player_play(p) && !player_pump(p) && output_rate == 44100);
    assert(queued == 5 * 512 * 4);

    for (int i = 0; i < queued / 4; ++i)
    {
        assert(output[2 * i] == i - 1540 && output[2 * i + 1] == 3100 - 2 * i);
    }

    drain(p, 1);
    assert(queued == (3101 - 2560) * 4 && output[2 * 540] == 1560 && p->position == p->duration);
    drain(p, 1);
    assert(p->state == FINISHED && !audio_open);

    /* Seek inside a compressed block and interpolate across its boundary.
     * The next seek runs backwards and the last one visits the final sample. */
    assert(!player_seek(p, 102350) && p->state == PAUSED);
    p->speed = 50;
    assert(!player_play(p) && !player_pump(p));
    assert(output[0] == -517 && output[1] == 1053 && output[2] == -516);
    p->speed = 200;
    assert(!player_seek(p, 1700) && !player_pump(p));
    assert(queued == 1542 * 4 && output[0] == -1523 && output[2] == -1521);
    p->speed = 100;
    assert(!player_seek(p, 310000) && !player_pump(p));
    assert(queued == 4 && output[0] == 1560 && output[1] == -3100);

    /* A temporary input error puts libFLAC into its aborted or seek-error
     * state. Pressing Play again must be able to decode from the start. */
    file_read_error = true;
    assert(!player_seek(p, 0) && player_pump(p) && p->state == STOPPED);
    file_read_error = false;
    assert(!player_play(p) && !player_pump(p) && output[0] == -1540 && output[1] == 3100);

    /* A streaming encoder can leave the 36-bit total sample count unset. */
    uint8_t unknown[sizeof(flac_ramp)];
    memcpy(unknown, flac_ramp, sizeof(unknown));
    unknown[21] &= 0xf0;
    memset(unknown + 22, 0, 4);
    save(path, unknown, sizeof(unknown));
    assert(!player_load(p, path) && p->duration == 310100);
    assert(!player_seek(p, 154000) && !player_play(p) && !player_pump(p));
    assert(output[0] == 0 && output[1] == 20);

    save(path, flac_mono, sizeof(flac_mono));
    assert(!player_load(p, path) && !player_play(p) && !player_pump(p));
    const int16_t expected[] = {-32768, -32768, -1, -1, 0, 0, 16384, 16384, 32767, 32767};
    assert(output_rate == 48000 && queued == sizeof(expected) && !memcmp(output, expected, sizeof(expected)));

    /* A broken replacement leaves the valid track and queue intact. */
    save(path, flac_ramp, 12);
    assert(player_load(p, path) && p->state == PLAYING && p->duration == 500 && audio_open);
    uint8_t corrupt[sizeof(flac_ramp)];
    memcpy(corrupt, flac_ramp, sizeof(corrupt));
    corrupt[100] ^= 1; // First audio frame, after STREAMINFO and the vendor tag.
    save(path, corrupt, sizeof(corrupt));
    assert(player_load(p, path) && p->state == PLAYING && p->duration == 500);
    /* Do not search an entire unrelated file for a sync word once the
     * input has already failed validation. */
    save(path, flac_ramp, 0);
    assert(!truncate(path, 1024 * 1024));
    file_bytes = 0;
    assert(player_load(p, path) && file_bytes > 0 && file_bytes < 65536);

    save(path, flac_ramp, sizeof(flac_ramp) - 10);
    assert(!player_load(p, path) && !player_play(p) && !player_pump(p));
    queued = 0;
    assert(player_pump(p) && p->state == STOPPED && !audio_open);

    synth_open_error = 0;
    assert(!unlink(path));
}

static void test_wav(Player *p)
{
    char path[] = "/tmp/NavyMusicPlayer.XXXXXX.wav";
    int fd = mkstemps(path, 4);
    assert(fd >= 0 && !close(fd));
    save(path, mono, sizeof(mono));

    /* Switch from MIDI while the synth is busy. WAV must release it and
     * use the source sample rate. There is no MIDI release tail. */
    assert(!player_play(p) && synth_open);
    synth_open_error = EBUSY;
    assert(!player_load(p, path) && !p->score && !synth_open);
    p->volume = 50;
    assert(!player_play(p) && output_rate == 44100);
    assert(!player_pump(p) && p->position == p->duration && p->state == PLAYING);
    const int16_t expected[] = {-16384, -16384, 0, 0, 8192, 8192, 16256, 16256};
    assert(queued == sizeof(expected) && !memcmp(output, expected, sizeof(expected)));
    assert(!player_pump(p) && p->state == PLAYING);
    drain(p, 1);
    assert(p->state == FINISHED && !audio_open);

    /* An arbitrary seek (or a return from fractional speed) can land
     * between samples. Normal speed must get back to original PCM. */
    p->volume = 100;
    assert(!player_seek(p, 50) && !player_play(p) && !player_pump(p));
    assert(output[0] == -32768 && output[2] == 0 && output[4] == 16384);
    drain(p, 1);

    p->speed = 50;
    assert(!player_play(p) && !p->position);
    player_pause(p);
    assert(!player_seek(p, p->duration / 2) && p->state == PAUSED);
    assert(!player_play(p) && !player_pump(p));
    const int16_t slow[] = {16384, 16384, 24448, 24448, 32512, 32512, 32512, 32512};
    assert(queued == sizeof(slow) && !memcmp(output, slow, sizeof(slow)));

    /* A truncated replacement must not disturb the buffered track. */
    char broken[] = "/tmp/NavyMusicPlayer-invalid.XXXXXX.wav";
    fd = mkstemps(broken, 4);
    assert(fd >= 0 && !close(fd));
    save(broken, mono, sizeof(mono) - 1);
    assert(player_load(p, broken) && p->state == PLAYING && audio_open);
    assert(!unlink(broken));
    player_stop(p);
    p->speed = 200;
    assert(!player_play(p) && !player_pump(p));
    assert(queued == 8 && output[0] == -32768 && output[2] == 16384);
    p->speed = 100;
    test_wav_samples(p, path);
    test_stream(p, path);
    synth_open_error = 0;
    assert(!unlink(path));
}

int main(void)
{
    /* One isolated note, from 0.5 to 1.0 seconds at 120 BPM. */
    const uint8_t midi[] = {
        'M', 'T',  'h',  'd', 0,    0,    0,  6,  0, 0, 0, 1, 0, 96, // Format 0, one track at 96 PPQN
        'M', 'T',  'r',  'k', 0,    0,    0,  19,                    // Track header
        0,   0xc1, 33,   0,   0xb1, 7,    90,                        // Program and volume
        96,  0x91, 60,   100, 96,   0x81, 60, 0,                     // Note on and release
        0,   0xff, 0x2f, 0                                           // End of track
    };

    char name[] = "/tmp/NavyMusicPlayer-test.XXXXXX";
    int fd = mkstemp(name);
    assert(fd >= 0 && write(fd, midi, sizeof(midi)) == sizeof(midi) && close(fd) == 0);

    Player p;
    player_init(&p);
    assert(!player_load(&p, name) && p.duration == MIDI_SECOND);
    assert(p.format == 0 && p.tracks == 1 && p.division == 96);
    assert(p.state == STOPPED && !synth_open && !audio_open);

    synth_open_error = ENOENT;
    for (uint32_t i = 0; i < SYNTH_MODEL_COUNT; ++i)
    {
        assert(!player_set_model(&p, i));
        const char *error = player_play(&p);
        assert(error && strstr(error, synth_paths[i]) && p.state == STOPPED && !synth_open && !audio_open);
    }

    assert(!player_set_model(&p, SYNTH_MODEL_SC55));
    synth_open_error = EBUSY;
    assert(player_play(&p) && p.state == STOPPED && !audio_open);
    synth_open_error = 0;

    fail_config = SYNTH;
    assert(player_play(&p) && !synth_open && !audio_open);

    fail_config = AUDIO;
    assert(player_play(&p) && !synth_open && !audio_open);
    fail_config = 0;

    assert(!player_play(&p) && !player_pump(&p) && peak == 2000);
    player_stop(&p);
    p.volume = 50;
    assert(!player_play(&p) && p.state == PLAYING);
    drain(&p, 1);
    assert(peak == 1000 && patch == 33 && volume == 90);

    /* A redraw can take longer than a single callback interval. Prime the
     * full 48 ms queue before returning to the UI, but never grow past it. */
    assert(frames == 1536 && queued == frames * 4);
    uint64_t before = p.position;
    assert(!player_pump(&p) && p.position == before);
    queued = CAPACITY;
    assert(!player_pump(&p) && p.position == before);

    player_pause(&p);
    queued = 0;
    assert(!player_pump(&p) && p.position == before && p.state == PAUSED);

    assert(!player_play(&p));
    drain(&p, 256);
    assert(note_on == 16000 && note_off == 32000 && p.state == FINISHED);
    assert(!synth_open && !audio_open && p.position == p.duration);

    /* A user seek to the end must not restart the song. Play explicitly
     * starts a finished track from zero, including after a paused seek. */
    assert(!player_play(&p) && !player_seek(&p, p.duration + 1));
    assert(p.state == FINISHED && p.position == p.duration && !synth_open && !audio_open);
    assert(!player_play(&p) && p.position == 0);

    player_pause(&p);
    assert(!player_seek(&p, p.duration) && p.state == PAUSED && p.position == p.duration);
    assert(!player_play(&p) && p.position == 0);

    drain(&p, 2);
    int change = frames;
    p.speed = 200;
    drain(&p, 256);
    assert(note_on == change + (16000 - change) / 2 && note_off == note_on + 8000);

    p.speed = 200;
    assert(!player_play(&p));
    drain(&p, 256);
    assert(note_on == 8000 && note_off == 16000);

    p.speed = 100;
    assert(!player_play(&p));

    /* Firmware can take many PCM blocks to receive a burst of settings.
     * Restore notes only after this work, without advancing song time. */
    pending = 12;
    assert(!player_seek(&p, 3 * MIDI_SECOND / 4));
    assert(!pending && frames > 0 && note_on == frames && !queued);
    assert(p.position == 3 * MIDI_SECOND / 4);

    status_error = ENOTTY;
    assert(!player_seek(&p, 3 * MIDI_SECOND / 4) && note_on == 0);
    status_error = EIO;
    assert(player_seek(&p, 3 * MIDI_SECOND / 4) && p.state == STOPPED && !synth_open && !audio_open);
    status_error = 0;

    assert(!player_play(&p));
    pending = stalled = 1;
    assert(player_seek(&p, 3 * MIDI_SECOND / 4) && p.state == STOPPED && !synth_open && !audio_open);
    pending = stalled = 0;

    assert(!player_play(&p));
    assert(!player_seek(&p, 3 * MIDI_SECOND / 4));
    drain(&p, 1);
    assert(note_on == 0 && patch == 33 && volume == 90);

    /* Muting must cut an already sounding voice and suppress new notes
     * across a seek without losing patch and controller state. */
    assert(p.level[1] && !player_set_muted(&p, 2));
    assert(!p.level[1] && silenced == 1);
    assert(!player_set_muted(&p, 2) && silenced == 1);
    assert(!player_seek(&p, 3 * MIDI_SECOND / 4));
    assert(note_on == -1 && patch == 33 && volume == 90);

    assert(!player_set_muted(&p, 0));
    assert(!player_seek(&p, 3 * MIDI_SECOND / 4) && note_on == 0);

    /* Level decay follows synthesis, even with the help page covering the meters. */
    int initial_peak = p.level[1];
    drain(&p, 1);
    assert(p.level[1] > 0 && p.level[1] < initial_peak);
    drain(&p, 256);
    assert(note_off == 8000);

    assert(!player_play(&p));
    player_pause(&p);
    assert(!player_seek(&p, MIDI_SECOND / 4) && p.state == PAUSED);
    assert(!player_play(&p));
    drain(&p, 256);
    assert(note_on == 8000 && note_off == 24000);

    assert(!player_play(&p));
    fail_read = 1;
    assert(player_pump(&p) && p.state == STOPPED && !audio_open && !synth_open);
    fail_read = 0;

    assert(!player_play(&p));
    fail_write = SYNTH;
    assert(player_pump(&p) && p.state == STOPPED && !audio_open && !synth_open);

    fail_write = AUDIO;
    assert(!player_play(&p));
    assert(player_pump(&p) && p.state == STOPPED && !audio_open && !synth_open);
    fail_write = 0;

    assert(!player_play(&p));

    /* Seeking skips finished notes, but a released key held by the sustain
     * pedal must be reinstated with the pedal down. */
    const uint8_t sustain[] = {
        'M', 'T',  'h',  'd', 0,  0,    0,  6,  0, 0, 0, 1, 0, 96, // Format 0, one track at 96 PPQN
        'M', 'T',  'r',  'k', 0,  0,    0,  28,                    // Track header
        0,   0x91, 62,   90,  10, 0x81, 62, 0,                     // Released before the pedal goes down
        0,   0xb1, 64,   127,                                      // Sustain on
        10,  0x91, 63,   77,  10, 0x81, 63, 0,                     // Released while sustained
        66,  0xb1, 64,   0,                                        // Sustain off
        96,  0xff, 0x2f, 0                                         // End of track
    };

    fd = open(name, O_WRONLY | O_TRUNC);
    assert(fd >= 0 && write(fd, sustain, sizeof(sustain)) == sizeof(sustain) && close(fd) == 0);

    assert(!player_load(&p, name) && !player_play(&p));
    assert(!player_seek(&p, MIDI_SECOND / 4));
    drain(&p, 1);
    assert(!past_notes && sustained == 1 && pedal == 127);

    assert(!player_seek(&p, MIDI_SECOND * 3 / 4));
    drain(&p, 1);
    assert(!past_notes && !sustained && !pedal);

    /* GM reset discards the preceding note. Data entry must stay between
     * parameter select and deselect, and CC123 respects sustain. */
    const uint8_t reset[] = {
        'M', 'T',  'h',  'd', 0, 0,    0,   6,    0,    0,    0,   1,    0, 96, // Format 0, one track at 96 PPQN
        'M', 'T',  'r',  'k', 0, 0,    0,   52,                                 // Track header
        0,   0x91, 62,   90,  0, 0xf0, 5,   0x7e, 0x7f, 9,    1,   0xf7,        // Note on followed by GM reset
        0,   0xb1, 101,  0,   0, 0xb1, 100, 0,    0,    0xb1, 6,   12,          // Select RPN 0 and set pitch bend range
        0,   0xb1, 101,  127, 0, 0xb1, 100, 127,                                // Deselect RPN
        0,   0xb1, 64,   127, 0, 0x91, 63,  77,   0,    0xb1, 123, 0,           // All Notes Off with sustain down
        96,  0xb1, 64,   0,                                                     // Sustain off
        96,  0xff, 0x2f, 0                                                      // End of track
    };

    fd = open(name, O_WRONLY | O_TRUNC);
    assert(fd >= 0 && write(fd, reset, sizeof(reset)) == sizeof(reset) && close(fd) == 0);

    assert(!player_load(&p, name) && !player_play(&p));
    assert(!player_seek(&p, MIDI_SECOND / 4));
    assert(!past_notes && sustained == 1 && pedal == 127);

    const uint8_t rpn[] = {101, 0, 100, 0, 6, 12, 101, 127, 100, 127};
    assert(parameter_count == sizeof(rpn) && !memcmp(parameters, rpn, sizeof(rpn)));

    assert(!truncate(name, 10));
    assert(player_load(&p, name) && p.state == PLAYING && p.duration == MIDI_SECOND);
    assert(p.tracks == 1 && p.division == 96);

    player_stop(&p);
    assert(p.state == STOPPED && !p.position && !synth_open && !audio_open);

    /* A three-byte delta of 24,576 ticks is a 128-second rest at 96 PPQN.
     * Seeking into the rest must preserve the remaining time, even when
     * no channel shows activity for many consecutive audio blocks. */
    const uint8_t long_rest[] = {
        'M',  'T',  'h',  'd',  0,  0,   0, 6,  0, 0, 0, 1, 0, 96, // Format 0, one track at 96 PPQN
        'M',  'T',  'r',  'k',  0,  0,   0, 14,                    // Track header
        0x81, 0xc0, 0,    0x91, 60, 100,                           // Note on after a 128-second rest
        96,   0x81, 60,   0,                                       // Note off
        0,    0xff, 0x2f, 0                                        // End of track
    };

    fd = open(name, O_WRONLY | O_TRUNC);
    assert(fd >= 0 && write(fd, long_rest, sizeof(long_rest)) == sizeof(long_rest) && close(fd) == 0);

    assert(!player_load(&p, name) && p.duration == 128 * MIDI_SECOND + MIDI_SECOND / 2);
    assert(!player_seek(&p, 64 * MIDI_SECOND) && !player_play(&p));
    drain(&p, 1000);
    assert(p.state == PLAYING && note_on == -1 && !p.level[1]);

    drain(&p, 512);
    assert(p.state == FINISHED && note_on == 64 * MIDI_RATE && note_off == note_on + MIDI_RATE / 2);

    test_wav(&p);
    test_flac(&p);
    test_ports(&p, name);
    test_large_history(&p, name);
    test_split_mute(&p, name);
    test_split_reset(&p, name);
    test_seek_resets(&p, name);
    test_sd90_timing(&p, name);
    assert(!player_load(&p, name) && !player_play(&p) && synth_open);
    player_destroy(&p);
    assert(unlink(name) == 0);
    puts("MIDI/WAV/FLAC transport, timing, seek and device failures passed");
}
