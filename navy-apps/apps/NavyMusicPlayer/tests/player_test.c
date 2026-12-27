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
#include <sys/sc55.h>
#include <unistd.h>

/* Only the two guest devices are simulated. The player opens and parses a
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
static int synth_open, audio_open, busy, fail_config, fail_read, fail_write;
static int queued, frames, note_on, note_off, patch, volume, peak;
static int past_notes, sustained, pedal, silenced;
static int pending, status_error, stalled;
static int parameter_count;
static uint8_t parameters[32];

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

int __wrap_open(const char *path, int flags, ...)
{
    if (!strcmp(path, "/dev/sc55"))
    {
        assert(!synth_open && flags == (O_RDWR | O_CLOEXEC));

        if (busy)
        {
            errno = EBUSY;
            return -1;
        }

        synth_open = 1;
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

    if (fd == SYNTH && op == SC55_GET_PENDING)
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
        assert(synth_open && op == SC55_SET_SAMPLE_RATE && *va_arg(ap, uint32_t *) == 32000);
    }
    else
    {
        AudioConfig *cfg = va_arg(ap, AudioConfig *);
        assert(fd == AUDIO && audio_open && op == AUDIO_SET_CONFIG);
        assert(cfg->channels == 2 && cfg->samples > 0);
        output_rate = cfg->freq;

        if (synth_open)
            assert(output_rate == 32000);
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
            --pending;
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

        if (m[0] == TEST_PROGRAM)
        {
            assert(bytes == 2);
            patch = m[1];
        }

        /* At the end of the track the player batches pedal-up and All
         * Notes Off in one write. Check both messages and their order. */
        if (m[0] == TEST_CONTROL && bytes == 6)
        {
            assert(m[1] == TEST_SUSTAIN && !m[2]);
            assert(m[3] == TEST_CONTROL && m[4] == TEST_ALL_NOTES_OFF && !m[5]);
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
}

static void test_flac(Player *p)
{
    char path[] = "/tmp/NavyMusicPlayer.XXXXXX.FlAc";
    int fd = mkstemps(path, 5);
    assert(fd >= 0 && !close(fd));
    save_flac(path);
    p->volume = p->speed = 100;
    busy = 1;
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

    busy = 0;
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
    busy = 1;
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
    busy = 0;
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

    busy = 1;
    assert(player_play(&p) && p.state == STOPPED && !audio_open);
    busy = 0;

    fail_config = SYNTH;
    assert(player_play(&p) && !synth_open && !audio_open);

    fail_config = AUDIO;
    assert(player_play(&p) && !synth_open && !audio_open);
    fail_config = 0;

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
    assert(!player_load(&p, name) && !player_play(&p) && synth_open);
    player_destroy(&p);
    assert(unlink(name) == 0);
    puts("MIDI/WAV/FLAC transport, timing, seek and device failures passed");
}
