#include "player.h"
#include "browser.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/audio.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

enum
{
    BLOCK = 512, // Stereo frames per callback, 16 ms at 32 kHz.
    PCM_CHANNELS = 2,
    FRAME_BYTES = PCM_CHANNELS * sizeof(int16_t),
    QUEUE_MS = 48, // Three callbacks at 32 kHz.
    /* Each empty input accepts at least 65,440 bytes. Half a queue leaves
     * room for saved controls (<6 KiB) or sustained notes (<=12 KiB) per port. */
    SEEK_BATCH_BYTES = 32 * 1024,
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

const char *player_model_name(uint32_t model)
{
    static const char *const names[] = {
        [SYNTH_MODEL_SC55] = "SC-55",
        [SYNTH_MODEL_SC88PRO] = "SC-88Pro",
        [SYNTH_MODEL_SD90] = "SD-90",
    };
    return model < SYNTH_MODEL_COUNT ? names[model] : "Unknown";
}

void player_init(Player *p)
{
    *p = (Player){.volume = 100, .speed = 100, .synth = -1, .audio = -1};
}

static void close_synth(Player *p)
{
    if (p->synth >= 0)
    {
        close(p->synth);
    }

    p->synth = -1;
    p->deferred_mutes = 0;
    memset(p->sysex_open, 0, sizeof(p->sysex_open));
    memset(p->level, 0, sizeof(p->level));
}

static void close_devices(Player *p)
{
    close_synth(p);

    if (p->audio >= 0)
    {
        close(p->audio);
    }

    p->audio = -1;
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
    /* The synth clock advances only on reads. Keep the device open so
     * sustained notes and the effects engine resume exactly where they left off. */
    if (p->state == PLAYING)
    {
        p->state = PAUSED;
    }
}

static uint64_t midi_duration(const NavyScore *score, uint32_t model)
{
    /* A previous PCM stream may still own the player clock during a load. */
    uint32_t second = synth_model_rate(model) * 100;
    uint64_t duration = navy_score_duration(score, second);
    return duration && duration / second <= UINT32_MAX ? duration : 0;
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

    uint64_t duration = midi_duration(score, p->model);

    if (!duration)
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
    /* A paused model change defers opening the device until Play. Keep
     * the saved point through failed attempts so another model can resume. */
    if (p->score && p->state == PAUSED && p->position)
    {
        close_devices(p);
        p->next = 0;
    }
    else
    {
        player_stop(p);
    }

    return reason;
}

static int available(const Player *p)
{
    int32_t bytes;
    return read(p->audio, &bytes, sizeof(bytes)) == sizeof(bytes) ? bytes : -1;
}

static bool next_event(const Player *p, size_t *index, NavyScoreEvent *event)
{
    while (navy_score_event(p->score, *index, player_second(p), event))
    {
        /* Preserve the original single-input merge. With two inputs, skip
         * messages for other destinations without changing the score clock. */
        if (p->model == SYNTH_MODEL_SC55)
        {
            event->port = 0;
        }

        if (event->port < 2)
        {
            return true;
        }

        ++(*index);
    }

    return false;
}

static bool write_midi(Player *p, uint32_t port, const uint8_t *bytes, int n)
{
    if (p->port != port)
    {
        if (ioctl(p->synth, SYNTH_SET_PORT, &port) < 0)
        {
            return false;
        }

        p->port = port;
    }

    /* Retrying a partially accepted message could corrupt the UART stream. */
    return write(p->synth, bytes, (size_t)n) == n;
}

static bool send_midi(Player *p, uint32_t port, const uint8_t *bytes, int n)
{
    /* Velocity zero turns Note On into a release. Muted channels must still
     * receive those releases, program changes and controllers to stay in sync. */
    bool note = n == 3 && (bytes[0] & MIDI_TYPE_MASK) == MIDI_NOTE_ON && bytes[2];
    int channel = port * MIDI_CHANNEL_COUNT + (bytes[0] & MIDI_CHANNEL_MASK);

    if (note && (p->muted_channels & (1u << channel)))
    {
        return true;
    }

    if (!write_midi(p, port, bytes, n))
    {
        return false;
    }

    if (note && bytes[2] > p->level[channel])
    {
        p->level[channel] = bytes[2];
    }

    return true;
}

static bool flush_mutes(Player *p)
{
    for (int ch = 0; ch < player_channels(p); ++ch)
    {
        if (!(p->deferred_mutes & (1u << ch)))
        {
            continue;
        }

        p->level[ch] = 0;

        if (p->sysex_open[ch / MIDI_CHANNEL_COUNT])
        {
            continue;
        }

        /* All Sound Off also cuts notes latched by a sustain pedal. */
        uint8_t msg[] = {MIDI_CONTROL_CHANGE | (ch & MIDI_CHANNEL_MASK), CC_ALL_SOUND_OFF, 0};

        if (p->synth >= 0 && !send_midi(p, ch / MIDI_CHANNEL_COUNT, msg, sizeof(msg)))
        {
            return false;
        }

        p->deferred_mutes &= ~(1u << ch);
    }

    return true;
}

const char *player_set_muted(Player *p, uint32_t channels)
{
    /* Unmuting before the final SysEx fragment cancels a pending cut. */
    p->deferred_mutes &= channels;
    p->deferred_mutes |= channels & ~p->muted_channels;
    p->muted_channels = channels;
    return flush_mutes(p) ? NULL : fail(p, "MIDI channel mute failed");
}

/* A seek starts a fresh synth session. Keep only the most recent values so a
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

static bool restore_controls(Player *p, int channel, const Channel *c)
{
    uint32_t port = channel / MIDI_CHANNEL_COUNT;
    int ch = channel & MIDI_CHANNEL_MASK;

    /* Bank select takes effect on program change. Its current value may
     * already be preparing the next patch, so send that afterwards. */
    if (c->program)
    {
        for (int i = 0; i < 2; ++i)
        {
            int controller = i == 0 ? CC_BANK_MSB : CC_BANK_LSB;

            if (c->bank[i] && !send_midi(p, port, (uint8_t[]){MIDI_CONTROL_CHANGE | ch, controller, c->bank[i] - 1}, 3))
            {
                return false;
            }
        }

        if (!send_midi(p, port, (uint8_t[]){MIDI_PROGRAM_CHANGE | ch, c->program - 1}, 2))
        {
            return false;
        }
    }

    for (int i = 0; i < CC_STATE_COUNT; ++i)
    {
        if (c->cc[i] && !send_midi(p, port, (uint8_t[]){MIDI_CONTROL_CHANGE | ch, i, c->cc[i] - 1}, 3))
        {
            return false;
        }
    }

    if (c->bend[1] && !send_midi(p, port, (uint8_t[]){MIDI_PITCH_BEND | ch, c->bend[0], c->bend[1] - 1}, 3))
    {
        return false;
    }

    if (c->pressure && !send_midi(p, port, (uint8_t[]){MIDI_CHANNEL_PRESSURE | ch, c->pressure - 1}, 2))
    {
        return false;
    }

    return true;
}

static bool restore_notes(Player *p, int channel, const Channel *c)
{
    uint32_t port = channel / MIDI_CHANNEL_COUNT;
    int ch = channel & MIDI_CHANNEL_MASK;

    for (int i = 0; i < MIDI_KEY_COUNT; ++i)
    {
        if (c->notes[i] && !send_midi(p, port, (uint8_t[]){MIDI_NOTE_ON | ch, i, c->notes[i] & MIDI_DATA_MASK}, 3))
        {
            return false;
        }

        /* Releasing a pedal-held key now lets the restored sustain controller
         * release the sound on the next pedal-up event. */
        if ((c->notes[i] & PEDAL_HELD) && !send_midi(p, port, (uint8_t[]){MIDI_NOTE_OFF | ch, i, 0}, 3))
        {
            return false;
        }
    }

    return true;
}

/* The firmware consumes MIDI through a serial port, even on a seek. Let
 * it process the settings before re-triggering held notes. Discard these
 * samples without advancing the score or queueing silence for playback. */
static bool drain_controls(Player *p, int *history_bytes, int settle_frames)
{
    uint32_t previous = UINT32_MAX;
    int16_t scratch[BLOCK * PCM_CHANNELS];
    *history_bytes = 0;

    for (;;)
    {
        uint32_t pending;

        if (ioctl(p->synth, SYNTH_GET_PENDING, &pending) < 0)
        {
            /* Older SC-55 devices still consume their queue during playback. */
            return p->model == SYNTH_MODEL_SC55 && errno == ENOTTY;
        }

        if (!pending)
        {
            break;
        }

        /* No producer runs during this loop. An unresponsive receiver
         * must not trap the UI in an unbounded series of reads. */
        if (pending >= previous || read(p->synth, scratch, sizeof(scratch)) != sizeof(scratch))
        {
            return false;
        }

        previous = pending;
    }

    /* Mode changes continue in firmware after the last byte leaves the
     * receiver. Advance its clock only, without moving the playback cursor. */
    while (settle_frames > 0)
    {
        int count = settle_frames < BLOCK ? settle_frames : BLOCK;
        int bytes = count * FRAME_BYTES;

        if (read(p->synth, scratch, (size_t)bytes) != bytes)
        {
            return false;
        }

        settle_frames -= count;
    }

    return true;
}

static bool end_sysex(Player *p, uint8_t port)
{
    p->sysex_open[port] = 0;
    return !p->deferred_mutes || flush_mutes(p);
}

static bool send_event(Player *p, const NavyScoreEvent *event, int *history_bytes)
{
    const uint8_t *bytes = event->data;
    int remaining = event->length;
    uint8_t port = event->port;

    while (remaining)
    {
        int count = remaining;

        /* Only a seek may consume discarded PCM. Drain before the next
         * whole message, splitting only SysEx larger than a batch. */
        if (history_bytes)
        {
            if (*history_bytes && count > SEEK_BATCH_BYTES - *history_bytes && !drain_controls(p, history_bytes, 0))
            {
                return false;
            }

            if (count > SEEK_BATCH_BYTES)
            {
                count = SEEK_BATCH_BYTES;
            }

            *history_bytes += count;
        }

        if (!event->sysex)
        {
            /* A new status also terminates a malformed, unterminated packet. */
            if (p->sysex_open[port] && !end_sysex(p, port))
            {
                return false;
            }

            return send_midi(p, port, bytes, count);
        }

        /* libscore has already recognised complete channel messages.
         * A chunk of the remaining raw data must stay intact. */
        if (!write_midi(p, port, bytes, count))
        {
            return false;
        }

        bytes += count;
        remaining -= count;
    }

    if (event->data[event->length - 1] == MIDI_SYSEX_END)
    {
        return end_sysex(p, port);
    }

    if (event->data[0] == MIDI_SYSEX_START)
    {
        p->sysex_open[port] = 1;
    }

    return true;
}

static bool parameter_controller(int cc)
{
    /* CC 96/97 increment or decrement the selected parameter. CC 98/99
     * select a non-registered parameter and 100/101 a registered one. */
    return cc == CC_DATA_ENTRY_MSB || cc == CC_DATA_ENTRY_LSB || (cc >= CC_DATA_INCREMENT && cc <= CC_RPN_MSB);
}

typedef enum
{
    NO_RESET,
    SYSTEM_RESET,
    SINGLE_MODULE,
    DOUBLE_MODULE
} Reset;

static Reset reset_type(uint32_t model, const uint8_t *m, size_t length)
{
    /* Universal broadcast GM1 On. SD-90 also handles GM Off and GM2 On. */
    static const uint8_t gm[] = {MIDI_SYSEX_START, 0x7e, 0x7f, 0x09};

    if (length == 6 && !memcmp(m, gm, sizeof(gm)) && m[5] == MIDI_SYSEX_END)
    {
        return m[4] == 1 || (model == SYNTH_MODEL_SD90 && (m[4] == 2 || m[4] == 3)) ? SYSTEM_RESET : NO_RESET;
    }

    /* Roland GS Data Set 1 for the default device ID 10H. Check the
     * address, data and checksum before discarding any channel history. */
    static const uint8_t gs[] = {MIDI_SYSEX_START, 0x41, 0x10, 0x42, 0x12};

    if (length != 11 || memcmp(m, gs, sizeof(gs)) || m[6] || m[7] != 0x7f || m[10] != MIDI_SYSEX_END)
    {
        return NO_RESET;
    }

    if (m[5] == 0x40 && !m[8] && m[9] == 0x41)
    {
        return SYSTEM_RESET;
    }

    /* SC-88Pro System Mode Set resets both banks and changes how a
     * subsequent GS Reset addresses the two groups of 16 parts. */
    if (model == SYNTH_MODEL_SC88PRO && !m[5] && m[8] <= 1 && m[9] == 1 - m[8])
    {
        return m[8] ? DOUBLE_MODULE : SINGLE_MODULE;
    }

    return NO_RESET;
}

typedef struct
{
    Reset type;
    size_t first, last; // One-based indices of the F0 and final fragment.
} ResetPacket;

static ResetPacket reset_packet(const Player *p, size_t index, const NavyScoreEvent *event, ResetPacket packets[2])
{
    /* A split reset must be kept or skipped as a whole. Look ahead only
     * within this input, up to the longest supported packet (Roland GS).
     * The main cursor still visits every fragment in its original order. */
    ResetPacket *packet = &packets[event->port];

    if (index <= packet->last)
    {
        return *packet;
    }

    if (!event->sysex || event->data[0] != MIDI_SYSEX_START)
    {
        return (ResetPacket){0};
    }

    uint8_t message[11];
    size_t length = 0, next = index;
    NavyScoreEvent fragment = *event;

    for (;;)
    {
        if (fragment.port == event->port)
        {
            if (!fragment.sysex || (length && fragment.data[0] == MIDI_SYSEX_START) || (size_t)fragment.length > sizeof(message) - length)
            {
                return (ResetPacket){0};
            }

            memcpy(message + length, fragment.data, fragment.length);
            length += fragment.length;

            if (message[length - 1] == MIDI_SYSEX_END)
            {
                *packet = (ResetPacket){reset_type(p->model, message, length), index, next};
                return *packet;
            }
        }

        if (length == sizeof(message) || !next_event(p, &next, &fragment) || fragment.frame >= p->position)
        {
            return (ResetPacket){0};
        }

        ++next;
    }
}

typedef struct
{
    size_t mode, bank[2]; // One past each reset's event index. Zero means no reset.
    size_t open[2];       // First fragment of unfinished SysEx, or SIZE_MAX.
} SeekHistory;

static SeekHistory seek_history(const Player *p)
{
    /* A seek needs at most one mode setting and one reset per port.
     * Replaying every earlier reset could require minutes of discarded
     * synthesis. Other SysEx and parameter sequences retain wire order. */
    SeekHistory last = {.open = {SIZE_MAX, SIZE_MAX}};
    ResetPacket packets[2] = {0};
    size_t index = 0;
    bool split = false;
    NavyScoreEvent event;

    while (next_event(p, &index, &event) && event.frame < p->position)
    {
        ++index;

        if (!event.sysex || event.data[event.length - 1] == MIDI_SYSEX_END)
        {
            last.open[event.port] = SIZE_MAX;
        }
        else if (event.data[0] == MIDI_SYSEX_START)
        {
            last.open[event.port] = index;
        }

        if (!event.sysex || p->model == SYNTH_MODEL_SC55)
        {
            continue;
        }

        ResetPacket packet = reset_packet(p, index, &event, packets);

        if (packet.type == NO_RESET || index != packet.last)
        {
            continue;
        }

        if (packet.type == SINGLE_MODULE || packet.type == DOUBLE_MODULE)
        {
            split = packet.type == DOUBLE_MODULE;
            last.mode = index;
        }

        if (split && packet.type == SYSTEM_RESET)
        {
            last.bank[event.port] = index;
        }
        else
        {
            last.bank[0] = last.bank[1] = index;
        }
    }

    return last;
}

static bool restore_position(Player *p, Channel *state)
{
    SeekHistory last = seek_history(p);
    ResetPacket packets[2] = {0};
    NavyScoreEvent event;
    int history_bytes = 0;

    /* Leave events exactly at the target for render_midi() to send once. */
    while (next_event(p, &p->next, &event) && event.frame < p->position)
    {
        size_t index = ++p->next;
        const uint8_t *m = event.data;
        Channel *bank = state + event.port * MIDI_CHANNEL_COUNT;

        if (index >= last.open[event.port])
        {
            continue;
        }

        if (!event.sysex)
        {
            if (index <= last.bank[event.port])
            {
                continue;
            }

            /* RPN/NRPN select, data entry and increment/decrement must be
             * sent in order. Other controls can be reduced to their last value. */
            if ((m[0] & MIDI_TYPE_MASK) != MIDI_CONTROL_CHANGE || !parameter_controller(m[1]))
            {
                remember(&bank[m[0] & MIDI_CHANNEL_MASK], m);
                continue;
            }
        }

        ResetPacket packet = reset_packet(p, index, &event, packets);
        bool reset = packet.type != NO_RESET;

        if (reset && p->model != SYNTH_MODEL_SC55)
        {
            if (packet.last != last.mode && packet.last != last.bank[0] && packet.last != last.bank[1])
            {
                continue;
            }

            /* An earlier burst on the other input must finish before
             * the reset can take effect across both banks. */
            if (index == packet.first && !drain_controls(p, &history_bytes, 0))
            {
                return false;
            }
        }

        if (!send_event(p, &event, &history_bytes))
        {
            return false;
        }

        /* Allow 50 ms after a mode change before sending the next
         * settings. Normal playback follows the file's timing instead. */
        if (reset && index == packet.last)
        {
            if (p->model == SYNTH_MODEL_SC55)
            {
                memset(bank, 0, MIDI_CHANNEL_COUNT * sizeof(*bank));
            }
            else if (!drain_controls(p, &history_bytes, player_rate(p) / 20))
            {
                return false;
            }
        }
    }

    for (int ch = 0; ch < player_channels(p); ++ch)
    {
        if (!restore_controls(p, ch, &state[ch]))
        {
            return false;
        }
    }

    if (!drain_controls(p, &history_bytes, 0))
    {
        return false;
    }

    for (int ch = 0; ch < player_channels(p); ++ch)
    {
        if (!restore_notes(p, ch, &state[ch]))
        {
            return false;
        }
    }

    /* If the seek lands inside a SysEx, finish restoring channels before
     * replaying its prefix. Otherwise a channel status would cancel it.
     * Reuse the original fragments without allocating a packet-sized buffer. */
    size_t first = last.open[0] < last.open[1] ? last.open[0] : last.open[1];
    size_t cursor = first - 1;

    while (cursor < p->next && next_event(p, &cursor, &event) && event.frame < p->position)
    {
        ++cursor;

        if (cursor >= last.open[event.port] && !send_event(p, &event, &history_bytes))
        {
            return false;
        }
    }

    return true;
}

static const char *open_synth(Player *p)
{
    const char *path = synth_model_path(p->model);

    if (!path)
    {
        return fail(p, "Unknown MIDI synthesiser");
    }

    p->synth = open(path, O_RDWR | O_CLOEXEC);

    if (p->synth < 0)
    {
        /* The view detects status changes by comparing message pointers. */
        static const char *const unavailable[] = {
            [SYNTH_MODEL_SC55] = "Cannot open " SYNTH_PATH_SC55 " - run on NEMU",
            [SYNTH_MODEL_SC88PRO] = "Cannot open " SYNTH_PATH_SC88PRO " - run on NEMU",
            [SYNTH_MODEL_SD90] = "Cannot open " SYNTH_PATH_SD90 " - run on NEMU",
        };
        return fail(p, errno == EBUSY ? "MIDI synthesiser busy" : unavailable[p->model]);
    }

    uint32_t rate = player_rate(p);

    if (ioctl(p->synth, SYNTH_SET_SAMPLE_RATE, &rate) < 0)
    {
        return fail(p, "Check MIDI backend and ROMs");
    }

    p->port = 0;
    p->next = 0;

    if (p->position)
    {
        /* The two banks of note and controller history need nearly 8 KiB.
         * Allocate them only during a seek and keep them off the guest stack. */
        Channel *state = calloc(player_channels(p), sizeof(*state));

        if (!state)
        {
            return fail(p, "Not enough memory for MIDI seek");
        }

        bool restored = restore_position(p, state);
        free(state);

        if (!restored)
        {
            return fail(p, "MIDI seek failed");
        }
    }

    return NULL;
}

static bool configure_audio(Player *p)
{
    AudioConfig config = {player_rate(p), PCM_CHANNELS, BLOCK};

    if (ioctl(p->audio, AUDIO_SET_CONFIG, &config) < 0 || (p->capacity = available(p)) < BLOCK * FRAME_BYTES)
    {
        return false;
    }

    p->audio_rate = config.freq;
    return true;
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

    p->audio = open("/dev/audio", O_RDWR | O_CLOEXEC);

    if (p->audio < 0 || !configure_audio(p))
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

const char *player_set_model(Player *p, uint32_t model)
{
    uint32_t rate = synth_model_rate(model);

    if (!rate)
    {
        return "Unknown MIDI synthesiser";
    }

    if (model == p->model || !p->score)
    {
        p->model = model;
        return NULL;
    }

    uint64_t duration = midi_duration(p->score, model);

    if (!duration)
    {
        return "MIDI duration out of range";
    }

    /* Convert hundredths of a frame without multiplying the entire timeline
     * by the new rate. Round once and preserve the exact end sentinel. */
    uint32_t old_rate = player_rate(p);
    uint64_t position = p->position == p->duration ? duration
                                                  : p->position / old_rate * rate + (p->position % old_rate * rate + old_rate / 2) / old_rate;

    p->model = model;
    p->duration = duration;
    p->position = position;

    if (p->state == PLAYING && position < duration)
    {
        /* The rendered position includes all samples in the audio queue.
         * Keep them playing while the new synthesiser starts at that point. */
        close_synth(p);
        const char *error = open_synth(p);

        /* A failed open closes both devices. Keep the converted position
         * for a retry or a switch back to an available model. */
        if (error)
        {
            p->state = PAUSED;
            p->position = position;
        }

        return error;
    }

    if (p->state == PLAYING || p->state == PAUSED)
    {
        return player_seek(p, position);
    }

    return NULL;
}

static bool release_notes(Player *p)
{
    /* Clear the pedal first so All Notes Off can start each envelope's release. */
    for (int ch = 0; ch < player_channels(p); ++ch)
    {
        uint8_t status = MIDI_CONTROL_CHANGE | (ch & MIDI_CHANNEL_MASK);
        uint8_t msg[] = {status, CC_SUSTAIN, 0, status, CC_ALL_NOTES_OFF, 0};

        if (!send_midi(p, ch / MIDI_CHANNEL_COUNT, msg, sizeof(msg)))
        {
            return false;
        }
    }

    return true;
}

static const char *render_midi(Player *p, int16_t *pcm, int *produced)
{
    /* Tie peak decay to the audio blocks. Extra UI events and
     * time spent on the help page must not change the meter response. */
    for (int ch = 0; ch < player_channels(p); ++ch)
    {
        p->level[ch] = p->level[ch] > 3 ? p->level[ch] - 3 : 0;
    }

    int frames = 0;

    while (frames < BLOCK)
    {
        NavyScoreEvent event;
        bool found = next_event(p, &p->next, &event);

        if (found && event.frame <= p->position)
        {
            if (!send_event(p, &event, NULL))
            {
                return fail(p, "MIDI write failed");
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
                    return fail(p, "MIDI note release failed");
                }

                /* Let envelopes and reverb decay for half a second of real
                 * audio, independent of playback speed and score duration. */
                p->tail = player_rate(p) / 2;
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
            return fail(p, "Synthesiser PCM read failed");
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
    int frames = 0;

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

    /* AUDIO_SET_CONFIG clears the device queue. Defer a rate change until
     * the old stream has drained, without blocking input or rendering ahead. */
    if (p->audio_rate != player_rate(p))
    {
        if (queued)
        {
            return NULL;
        }

        if (!configure_audio(p))
        {
            p->state = PAUSED;
            return fail(p, "Cannot change audio sample rate");
        }
    }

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
