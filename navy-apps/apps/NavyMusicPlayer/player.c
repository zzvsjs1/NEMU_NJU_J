#include "player.h"
#include "browser.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/audio.h>
#include <sys/ioctl.h>
#include <sys/sc55.h>
#include <sys/stat.h>
#include <unistd.h>

enum
{
    BLOCK = 512, // Stereo frames per callback, 16 ms at 32 kHz.
    PCM_CHANNELS = 2,
    FRAME_BYTES = PCM_CHANNELS * sizeof(int16_t),
    QUEUE_MS = 48, // Three callbacks at the MIDI rate.
    MAX_MIDI_FILE = 2 * 1024 * 1024
};

/* Controller numbers in the first data byte of a MIDI Control Change.
 * 0..119 hold controller values. Channel mode commands start at 120. */
enum
{
    CC_BANK_MSB = 0,
    CC_MODULATION = 1,
    CC_DATA_ENTRY_MSB = 6,
    CC_EXPRESSION = 11,
    CC_BANK_LSB = 32,
    CC_DATA_ENTRY_LSB = 38,
    CC_SUSTAIN = 64,
    CC_DATA_INCREMENT = 96,
    CC_RPN_MSB = 101,
    CC_ALL_SOUND_OFF = 120,
    CC_RESET_CONTROLLERS = 121,
    CC_ALL_NOTES_OFF = 123,
    CC_STATE_COUNT = CC_ALL_SOUND_OFF // Exclude channel mode commands from the saved controller array.
};

void player_init(Player *p)
{
    *p = (Player){.volume = 80, .speed = 100, .synth = -1, .audio = -1};
}

static void close_devices(Player *p)
{
    if (p->synth >= 0)
    {
        close(p->synth);
    }

    if (p->audio >= 0)
    {
        close(p->audio);
    }

    p->synth = p->audio = -1;
    memset(p->level, 0, sizeof(p->level));
}

void player_stop(Player *p)
{
    close_devices(p);
    p->state = STOPPED;
    p->next = p->position = 0;
}

void player_destroy(Player *p)
{
    player_stop(p);
    navy_score_free(p->score);
    pcm_close(p->pcm);

    p->pcm = NULL;
    p->score = NULL;
    p->duration = 0;
    p->format = p->tracks = p->division = 0;
}

void player_pause(Player *p)
{
    /* The SC-55's clock advances only on reads. Keep the device open so
     * sustained notes and the effects engine resume exactly where they left off. */
    if (p->state == PLAYING)
    {
        p->state = PAUSED;
    }
}

const char *player_load(Player *p, const char *path)
{
    MusicFormat format = music_format(path);

    if (format == MUSIC_WAV || format == MUSIC_FLAC)
    {
        PcmStream *stream;
        const char *error = pcm_open(&stream, path, format);

        if (error)
        {
            return error;
        }

        player_destroy(p);
        p->pcm = stream;
        p->duration = stream->frames * 100;
        return NULL;
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC);

    if (fd < 0)
    {
        return "Cannot open MIDI file";
    }

    struct stat info;

    if (fstat(fd, &info) < 0 || !S_ISREG(info.st_mode) || info.st_size < 14 || info.st_size > MAX_MIDI_FILE)
    {
        close(fd);
        return "Invalid MIDI file or larger than 2 MiB";
    }

    size_t length = (size_t)info.st_size;
    unsigned char *data = malloc(length);

    if (!data)
    {
        close(fd);
        return "Not enough memory to open MIDI";
    }

    size_t used = 0;

    while (used < length)
    {
        ssize_t n = read(fd, data + used, length - used);

        if (n < 0 && errno == EINTR)
        {
            continue;
        }

        if (n <= 0)
        {
            break;
        }

        used += (size_t)n;
    }

    close(fd);

    NavyScore *score = NULL;

    if (used == length && !memcmp(data, "MThd", 4))
    {
        score = navy_score_load(data, (int)length);
    }

    uint64_t duration = navy_score_duration(score, MIDI_SECOND);

    if (!duration || duration / MIDI_SECOND > UINT32_MAX)
    {
        free(data);
        navy_score_free(score);
        return used < length ? "MIDI read failed" : "Invalid, empty or unsupported MIDI";
    }

    player_destroy(p);

    p->score = score;
    p->duration = duration;

    /* The MThd tag and length occupy the first eight bytes. Three big-endian
     * words follow. libscore accepts only formats 0 and 1, so their high byte
     * is always zero. Keep the original division for the SMPTE/PPQN display. */
    p->format = data[9];
    p->tracks = (data[10] << 8) | data[11];
    p->division = (data[12] << 8) | data[13];

    free(data);
    return NULL;
}

static const char *fail(Player *p, const char *reason)
{
    player_stop(p);
    return reason;
}

static int available(const Player *p)
{
    int32_t bytes;
    return read(p->audio, &bytes, sizeof(bytes)) == sizeof(bytes) ? bytes : -1;
}

static bool send_midi(Player *p, const uint8_t *bytes, int n)
{
    /* Velocity zero turns Note On into a release. Muted channels must still
     * receive those releases, program changes and controllers to stay in sync. */
    bool note = n == 3 && (bytes[0] & MIDI_TYPE_MASK) == MIDI_NOTE_ON && bytes[2];
    int channel = bytes[0] & MIDI_CHANNEL_MASK;

    if (note && (p->muted_channels & (1u << channel)))
    {
        return true;
    }

    /* Retrying a partially accepted message could corrupt the UART stream. */
    if (write(p->synth, bytes, (size_t)n) != n)
    {
        return false;
    }

    if (note && bytes[2] > p->level[channel])
    {
        p->level[channel] = bytes[2];
    }

    return true;
}

const char *player_set_muted(Player *p, uint16_t channels)
{
    uint16_t disabled = channels & ~p->muted_channels;
    p->muted_channels = channels;

    for (int ch = 0; ch < MIDI_CHANNEL_COUNT; ++ch)
    {
        if (!(disabled & (1u << ch)))
        {
            continue;
        }

        p->level[ch] = 0;

        /* All Sound Off also cuts notes latched by a sustain pedal. */
        if (p->synth >= 0 && !send_midi(p, (uint8_t[]){MIDI_CONTROL_CHANGE | ch, CC_ALL_SOUND_OFF, 0}, 3))
        {
            return fail(p, "SC-55 channel mute failed");
        }
    }

    return NULL;
}

/* A seek starts a fresh SC-55 session. Keep only the most recent values so a
 * long song does not flood the UART with past notes and controller sweeps.
 * For controls, zero means unseen and 1..128 encode MIDI values 0..127.
 * A note's high bit marks a released key still held by the sustain pedal. */
enum
{
    MIDI_KEY_COUNT = MIDI_DATA_MASK + 1,
    PEDAL_HELD = 0x80
};

typedef struct
{
    uint8_t notes[MIDI_KEY_COUNT], cc[CC_STATE_COUNT];
    uint8_t program, bank[2], bend[2], pressure;
} Channel;

static bool sustain_on(const Channel *c)
{
    /* Sustain is on from value 64 upwards. Stored controllers are offset by one. */
    return c->cc[CC_SUSTAIN] > 64;
}

static void release_key(Channel *c, int key)
{
    if (c->notes[key])
    {
        c->notes[key] = sustain_on(c) ? c->notes[key] | PEDAL_HELD : 0;
    }
}

static void remember(Channel *c, const uint8_t *m)
{
    int type = m[0] & MIDI_TYPE_MASK;

    if (type == MIDI_NOTE_OFF || (type == MIDI_NOTE_ON && !m[2]))
    {
        release_key(c, m[1]);
    }
    else if (type == MIDI_NOTE_ON)
    {
        c->notes[m[1]] = m[2];
    }
    else if (type == MIDI_CONTROL_CHANGE)
    {
        int controller = m[1];

        if (controller < CC_STATE_COUNT)
        {
            c->cc[controller] = m[2] + 1;
        }
        else if (controller == CC_ALL_SOUND_OFF)
        {
            memset(c->notes, 0, sizeof(c->notes));
        }
        else if (controller == CC_ALL_NOTES_OFF)
        {
            /* All Notes Off releases keys but still honours the sustain pedal. */
            for (int i = 0; i < MIDI_KEY_COUNT; ++i)
            {
                release_key(c, i);
            }
        }
        else if (controller == CC_RESET_CONTROLLERS)
        {
            c->cc[CC_MODULATION] = c->cc[CC_EXPRESSION] = c->cc[CC_SUSTAIN] = c->pressure = c->bend[1] = 0;
        }

        if ((controller == CC_SUSTAIN || controller == CC_RESET_CONTROLLERS) && !sustain_on(c))
        {
            for (int i = 0; i < MIDI_KEY_COUNT; ++i)
            {
                if (c->notes[i] & PEDAL_HELD)
                {
                    c->notes[i] = 0;
                }
            }
        }
    }
    else if (type == MIDI_PROGRAM_CHANGE)
    {
        c->program = m[1] + 1;
        c->bank[0] = c->cc[CC_BANK_MSB];
        c->bank[1] = c->cc[CC_BANK_LSB];
    }
    else if (type == MIDI_CHANNEL_PRESSURE)
    {
        c->pressure = m[1] + 1;
    }
    else if (type == MIDI_PITCH_BEND)
    {
        /* Pitch bend arrives low seven bits first. Only the high byte needs
         * the offset that distinguishes a saved bend from the initial state. */
        c->bend[0] = m[1];
        c->bend[1] = m[2] + 1;
    }
}

static bool restore_controls(Player *p, int ch, const Channel *c)
{
    /* Bank select takes effect on program change. Its current value may
     * already be preparing the next patch, so send that afterwards. */
    if (c->program)
    {
        for (int i = 0; i < 2; ++i)
        {
            int controller = i == 0 ? CC_BANK_MSB : CC_BANK_LSB;

            if (c->bank[i] && !send_midi(p, (uint8_t[]){MIDI_CONTROL_CHANGE | ch, controller, c->bank[i] - 1}, 3))
            {
                return false;
            }
        }

        if (!send_midi(p, (uint8_t[]){MIDI_PROGRAM_CHANGE | ch, c->program - 1}, 2))
        {
            return false;
        }
    }

    for (int i = 0; i < CC_STATE_COUNT; ++i)
    {
        if (c->cc[i] && !send_midi(p, (uint8_t[]){MIDI_CONTROL_CHANGE | ch, i, c->cc[i] - 1}, 3))
        {
            return false;
        }
    }

    if (c->bend[1] && !send_midi(p, (uint8_t[]){MIDI_PITCH_BEND | ch, c->bend[0], c->bend[1] - 1}, 3))
    {
        return false;
    }

    if (c->pressure && !send_midi(p, (uint8_t[]){MIDI_CHANNEL_PRESSURE | ch, c->pressure - 1}, 2))
    {
        return false;
    }

    return true;
}

static bool restore_notes(Player *p, int ch, const Channel *c)
{
    for (int i = 0; i < MIDI_KEY_COUNT; ++i)
    {
        if (c->notes[i] && !send_midi(p, (uint8_t[]){MIDI_NOTE_ON | ch, i, c->notes[i] & MIDI_DATA_MASK}, 3))
        {
            return false;
        }

        /* Releasing a pedal-held key now lets the restored sustain controller
         * release the sound on the next pedal-up event. */
        if ((c->notes[i] & PEDAL_HELD) && !send_midi(p, (uint8_t[]){MIDI_NOTE_OFF | ch, i, 0}, 3))
        {
            return false;
        }
    }

    return true;
}

/* The firmware consumes MIDI through a serial port, even on a seek. Let
 * it process the settings before re-triggering held notes. Discard these
 * samples without advancing the score or queueing silence for playback. */
static bool drain_controls(Player *p)
{
    uint32_t previous = UINT32_MAX;
    int16_t scratch[BLOCK * PCM_CHANNELS];

    for (;;)
    {
        uint32_t pending;

        if (ioctl(p->synth, SC55_GET_PENDING, &pending) < 0)
        {
            /* Older devices still consume their queue during playback. */
            return errno == ENOTTY;
        }

        if (!pending)
        {
            return true;
        }

        /* No producer runs during this loop. An unresponsive receiver
         * must not trap the UI in an unbounded series of reads. */
        if (pending >= previous || read(p->synth, scratch, sizeof(scratch)) != sizeof(scratch))
        {
            return false;
        }

        previous = pending;
    }
}

static bool parameter_controller(int cc)
{
    /* CC 96/97 increment or decrement the selected parameter. CC 98/99
     * select a non-registered parameter and 100/101 a registered one. */
    return cc == CC_DATA_ENTRY_MSB || cc == CC_DATA_ENTRY_LSB || (cc >= CC_DATA_INCREMENT && cc <= CC_RPN_MSB);
}

static bool restore_position(Player *p)
{
    /* Match complete reset packets. A reset invalidates the accumulated
     * channel state, including notes held across the reset point.
     * GM System On uses the universal non-real-time ID 7E, all devices 7F,
     * and the General MIDI sub-IDs 09 01. */
    static const uint8_t gm_reset[] = {MIDI_SYSEX_START, 0x7e, 0x7f, 0x09, 0x01, MIDI_SYSEX_END};

    /* Roland GS Reset. In hex, 41 10 42 12 selects Roland, device 10, GS, Data Set 1.
     * Write 00 to address 40 00 7F, followed by the Roland checksum 41. */
    static const uint8_t gs_reset[] = {MIDI_SYSEX_START, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7f, 0x00, 0x41, MIDI_SYSEX_END};

    Channel state[MIDI_CHANNEL_COUNT] = {0};
    NavyScoreEvent event;

    /* Leave events exactly at the target for queue_block() to send once. */
    while (navy_score_event(p->score, p->next, MIDI_SECOND, &event) && event.frame < p->position)
    {
        const uint8_t *m = event.data;

        /* RPN/NRPN select, data entry and increment/decrement are a sequence.
         * Sorting them by controller number would write the wrong parameter. */
        bool parameter = !event.sysex && (m[0] & MIDI_TYPE_MASK) == MIDI_CONTROL_CHANGE && parameter_controller(m[1]);

        if (event.sysex || parameter)
        {
            if ((event.length == sizeof(gm_reset) && !memcmp(m, gm_reset, sizeof(gm_reset))) ||
                (event.length == sizeof(gs_reset) && !memcmp(m, gs_reset, sizeof(gs_reset))))
            {
                memset(state, 0, sizeof(state));
            }

            if (!send_midi(p, m, event.length))
            {
                return false;
            }
        }
        else
        {
            remember(&state[m[0] & MIDI_CHANNEL_MASK], m);
        }

        ++p->next;
    }

    for (int ch = 0; ch < MIDI_CHANNEL_COUNT; ++ch)
    {
        if (!restore_controls(p, ch, &state[ch]))
        {
            return false;
        }
    }

    if (!drain_controls(p))
    {
        return false;
    }

    for (int ch = 0; ch < MIDI_CHANNEL_COUNT; ++ch)
    {
        if (!restore_notes(p, ch, &state[ch]))
        {
            return false;
        }
    }

    return true;
}

static const char *open_synth(Player *p)
{
    p->synth = open("/dev/sc55", O_RDWR | O_CLOEXEC);

    if (p->synth < 0)
    {
        return fail(p, errno == EBUSY ? "SC-55 busy" : "No /dev/sc55 - run on NEMU");
    }

    uint32_t rate = MIDI_RATE;

    if (ioctl(p->synth, SC55_SET_SAMPLE_RATE, &rate) < 0)
    {
        return fail(p, "Check SC-55 backend and ROMs");
    }

    p->next = 0;

    if (p->position && !restore_position(p))
    {
        return fail(p, "SC-55 seek failed");
    }

    return NULL;
}

const char *player_play(Player *p)
{
    if (!p->duration)
    {
        return "Select a MIDI, WAV or FLAC file first";
    }

    if (p->audio >= 0)
    {
        p->state = PLAYING;
        return NULL;
    }

    if (p->position >= p->duration)
    {
        p->position = 0;
    }

    if (p->score)
    {
        const char *error = open_synth(p);

        if (error)
        {
            return error;
        }
    }

    AudioConfig config = {player_rate(p), PCM_CHANNELS, BLOCK};
    p->audio = open("/dev/audio", O_RDWR | O_CLOEXEC);

    if (p->audio < 0 || ioctl(p->audio, AUDIO_SET_CONFIG, &config) < 0 || (p->capacity = available(p)) < BLOCK * FRAME_BYTES)
    {
        return fail(p, "Cannot start /dev/audio");
    }

    p->tail = -1;
    p->state = PLAYING;
    return NULL;
}

const char *player_seek(Player *p, uint64_t position)
{
    if (!p->duration)
    {
        return "Select a MIDI, WAV or FLAC file first";
    }

    close_devices(p);
    p->position = position < p->duration ? position : p->duration;

    if (p->state == PLAYING)
    {
        if (p->position == p->duration)
        {
            p->state = FINISHED;
            return NULL;
        }

        return player_play(p);
    }

    p->state = PAUSED;
    return NULL;
}

static bool release_notes(Player *p)
{
    /* Clear the pedal first so All Notes Off can start each envelope's release. */
    for (int ch = 0; ch < MIDI_CHANNEL_COUNT; ++ch)
    {
        uint8_t msg[] = {MIDI_CONTROL_CHANGE | ch, CC_SUSTAIN, 0, MIDI_CONTROL_CHANGE | ch, CC_ALL_NOTES_OFF, 0};

        if (!send_midi(p, msg, sizeof(msg)))
        {
            return false;
        }
    }

    return true;
}

static const char *render_midi(Player *p, int16_t *pcm, int *produced)
{
    /* Tie peak decay to the 16 ms audio blocks. Extra UI events and
     * time spent on the help page must not change the meter response. */
    for (int ch = 0; ch < MIDI_CHANNEL_COUNT; ++ch)
    {
        p->level[ch] = p->level[ch] > 3 ? p->level[ch] - 3 : 0;
    }

    int frames = 0;

    while (frames < BLOCK)
    {
        NavyScoreEvent event;
        bool found = navy_score_event(p->score, p->next, MIDI_SECOND, &event);

        if (found && event.frame <= p->position)
        {
            if (!send_midi(p, event.data, event.length))
            {
                return fail(p, "SC-55 MIDI write failed");
            }

            ++p->next;
            continue;
        }

        int count = BLOCK - frames;

        if (p->position == p->duration)
        {
            if (p->tail < 0)
            {
                if (!release_notes(p))
                {
                    return fail(p, "SC-55 note release failed");
                }

                /* Let envelopes and reverb decay for half a second of real
                 * audio, independent of playback speed and score duration. */
                p->tail = MIDI_RATE / 2;
            }

            if (count > p->tail)
            {
                count = p->tail;
            }

            p->tail -= count;
        }
        else
        {
            /* Split the PCM block at event boundaries. Rounding up retains
             * the fractional overshoot in position for the next event. */
            uint64_t target = found ? event.frame : p->duration;
            uint64_t until = (target - p->position + p->speed - 1) / p->speed;

            if (until < (uint64_t)count)
            {
                count = (int)until;
            }

            p->position += count * p->speed;

            if (p->position > p->duration)
            {
                p->position = p->duration;
            }
        }

        int bytes = count * FRAME_BYTES;

        if (read(p->synth, pcm + PCM_CHANNELS * frames, (size_t)bytes) != bytes)
        {
            return fail(p, "SC-55 PCM read failed");
        }

        frames += count;

        if (!p->tail)
        {
            break;
        }
    }

    *produced = frames;
    return NULL;
}

static const char *queue_block(Player *p)
{
    int16_t pcm[BLOCK * PCM_CHANNELS];
    int frames;

    if (p->pcm)
    {
        /* A drag or speed change can leave a fractional frame. Continuing
         * to blend every sample at 1x would attenuate high frequencies. */
        if (p->speed == 100)
        {
            p->position -= p->position % 100;
        }

        frames = pcm_render(p->pcm, p->position, p->speed, pcm, BLOCK);

        if (frames <= 0)
        {
            return fail(p, p->pcm->format == MUSIC_FLAC ? "FLAC decode or seek failed" : "WAV read failed");
        }

        p->position += frames * p->speed;

        if (p->position >= p->duration)
        {
            p->position = p->duration;
            p->tail = 0; // Wait for the device to play the last, possibly short, block.
        }

        p->level[0] = p->level[1] = 0;
    }
    else
    {
        const char *error = render_midi(p, pcm, &frames);

        if (error)
        {
            return error;
        }
    }

    for (int i = 0; i < frames * PCM_CHANNELS; ++i)
    {
        pcm[i] = (int16_t)((int)pcm[i] * p->volume / 100);

        if (p->pcm)
        {
            unsigned level = abs((int)pcm[i]) * 127 / 32768;

            if (level > p->level[i % PCM_CHANNELS])
            {
                p->level[i % PCM_CHANNELS] = level;
            }
        }
    }

    int bytes = frames * FRAME_BYTES;

    if (write(p->audio, pcm, (size_t)bytes) != bytes)
    {
        return fail(p, "Audio write failed");
    }

    return NULL;
}

const char *player_pump(Player *p)
{
    if (p->state != PLAYING)
    {
        return NULL;
    }

    int space = available(p);

    if (space < 0 || space > p->capacity)
    {
        return fail(p, "Audio queue read failed");
    }

    int queued = p->capacity - space;

    if (!p->tail && !queued)
    {
        close_devices(p);
        p->state = FINISHED;
        return NULL;
    }

    /* Cover redraws for the same amount of time at every sample rate.
     * Round up to whole callbacks and keep a spare at low rates. */
    int blocks = (player_rate(p) * QUEUE_MS + BLOCK * 1000 - 1) / (BLOCK * 1000);
    int target = (blocks < 2 ? 2 : blocks) * BLOCK * FRAME_BYTES;

    if (target > p->capacity)
    {
        target = p->capacity;
    }

    /* A single snapshot bounds the loop even if the host drains the queue
     * as we render. */
    while (p->tail && target - queued >= BLOCK * FRAME_BYTES)
    {
        const char *error = queue_block(p);

        if (error)
        {
            return error;
        }

        queued += BLOCK * FRAME_BYTES;
    }

    return NULL;
}
