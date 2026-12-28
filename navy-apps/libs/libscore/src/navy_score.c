#include "navy_score.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* These markers belong to the Standard MIDI File (SMF) container. A meta
 * event starts with FF and a subtype, and is never sent to the synth. */
enum
{
    SMF_META = 0xff,
    SMF_ESCAPE = MIDI_SYSEX_END, // F7 has a different role at an SMF event boundary.
    SMF_MIDI_PORT = 0x21,
    SMF_END_OF_TRACK = 0x2f,
    SMF_SET_TEMPO = 0x51,
    USEC_PER_SECOND = 1000000
};

/* Supported event types encoded in bits 4..6 of the MUS descriptor. */
enum
{
    MUS_RELEASE_NOTE = 0,
    MUS_PLAY_NOTE = 1,
    MUS_PITCH_WHEEL = 2,
    MUS_SYSTEM_EVENT = 3,
    MUS_CONTROLLER = 4,
    MUS_SCORE_END = 6
};

typedef struct
{
    const unsigned char *pos, *end;
} Reader;

typedef struct
{
    int length;
    unsigned char data[];
} Packet;

typedef struct
{
    /* Absolute ticks while decoding, then absolute units of the score clock. */
    uint64_t time;
    uint32_t order;         // Preserve file order for simultaneous events when merging tracks.
    unsigned char bytes[4]; // Channel/SysEx status and data, then port. FF uses all three bytes for tempo. Zero ends the score.
    Packet *packet;         // Owned wire bytes for variable-length SysEx and escape events.
} Event;

struct NavyScore
{
    Event *events;
    size_t count, capacity, next;
    uint64_t end_tick, frame;

    /* Units per second = division * scale. PPQN timing keeps the tempo in
     * microseconds per quarter note. Fixed-rate MUS and SMPTE use scale 1. */
    uint32_t division, scale;
};

static uint32_t be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static unsigned le16(const unsigned char *p)
{
    return p[0] | ((unsigned)p[1] << 8);
}

static int byte(Reader *r)
{
    return r->pos == r->end ? -1 : *r->pos++;
}

/* Both formats store delays most significant group first. Each byte contributes
 * seven data bits, with bit 7 set if another byte follows. SMF permits up to
 * four bytes. MUS delays can fill a uint32_t in five bytes. */
static int variable_length(Reader *r, uint32_t *result, int limit)
{
    uint32_t value = 0;

    for (int i = 0; i < limit; ++i)
    {
        int next = byte(r);

        if (next < 0 || value > (UINT32_MAX >> 7))
        {
            return 0;
        }

        value = (value << 7) | (next & 127);

        if (!(next & 128))
        {
            *result = value;
            return 1;
        }
    }

    return 0;
}

static int add_event(NavyScore *s, uint64_t tick, int status, int a, int b, int c)
{
    if (s->count == s->capacity)
    {
        if (s->capacity > SIZE_MAX / sizeof(Event) / 2 || s->count >= UINT32_MAX)
        {
            return 0;
        }

        size_t n = s->capacity ? 2 * s->capacity : 64;
        Event *events = realloc(s->events, n * sizeof(Event));

        if (!events)
        {
            return 0;
        }

        s->capacity = n;
        s->events = events;
    }

    Event e = {tick, (uint32_t)s->count, {(unsigned char)status, (unsigned char)a, (unsigned char)b, (unsigned char)c}, NULL};
    s->events[s->count++] = e;

    return 1;
}

static int read_mus(NavyScore *s, const unsigned char *data, size_t length)
{
    /* Map MUS controller indices to MIDI Control Change numbers. */
    static const unsigned char controller[] = {
        0,                       // 0 is a Program Change, handled separately.
        32,  1,   7,   10,  11,  // 1..5 bank LSB, modulation, volume, pan, expression
        91,  93,  64,  67,       // 6..9 reverb, chorus, sustain, soft pedal
        120, 123, 126, 127, 121, // 10..14 all sound off, all notes off, mono, poly, reset controllers
    };

    if (length < 16)
    {
        return 0;
    }

    /* The 16-byte MUS header is followed by a table of 16-bit instrument IDs.
     * The score offset must skip the entire table, even if padding follows it. */
    unsigned start = le16(data + 6), size = le16(data + 4);

    if (start < 16 + 2 * le16(data + 12) || start > length || size > length - start)
    {
        return 0;
    }

    Reader r = {data + start, data + start + size};
    unsigned char velocity[MIDI_CHANNEL_COUNT];
    memset(velocity, MIDI_DATA_MASK, sizeof(velocity));

    /* Doom MUS uses a fixed clock of 140 ticks per second. */
    s->division = 140;
    s->scale = 1;

    uint64_t tick = 0;
    int desc;

    while ((desc = byte(&r)) >= 0)
    {
        /* Bits 0..3 identify the channel, 4..6 the event type, and bit 7
         * ends a group of simultaneous events. Keep drum indices zero-based
         * when mapping MUS channel 15 to General MIDI channel 9. */
        int ch = desc & MIDI_CHANNEL_MASK;
        int channel = ch == 15 ? 9 : ch >= 9 ? ch + 1 : ch;
        int type = (desc >> 4) & 7;

        /* Score End has no data byte. */
        if (type == MUS_SCORE_END)
        {
            s->end_tick = tick;
            return 1;
        }

        int a = byte(&r), b = 0, status;

        if (a < 0)
        {
            return 0;
        }

        switch (type)
        {
        case MUS_RELEASE_NOTE:
        {
            status = MIDI_NOTE_OFF;

            if (a > MIDI_DATA_MASK)
            {
                return 0;
            }

            break;
        }

        case MUS_PLAY_NOTE:
        {
            status = MIDI_NOTE_ON;

            /* The high bit requests a new velocity. Otherwise reuse the
             * last velocity for this channel, initially the maximum. */
            if (a & 128)
            {
                int v = byte(&r);

                if (v < 0 || v > MIDI_DATA_MASK)
                {
                    return 0;
                }

                velocity[ch] = (unsigned char)v;
            }

            a &= MIDI_DATA_MASK;
            b = velocity[ch];
            break;
        }

        case MUS_PITCH_WHEEL:
        {
            /* Expand the eight-bit MUS wheel value to 14 bits by shifting
             * left six places. MIDI transmits the low seven bits first. */
            status = MIDI_PITCH_BEND;
            b = a >> 1;
            a = (a & 1) << 6;
            break;
        }

        case MUS_SYSTEM_EVENT:
        {
            if (a < 10 || a > 14)
            {
                return 0;
            }

            status = MIDI_CONTROL_CHANGE;
            a = controller[a];
            break;
        }

        case MUS_CONTROLLER:
        {
            if (a > 9 || (b = byte(&r)) < 0)
            {
                return 0;
            }

            /* Some Doom controllers exceed the MIDI range. Match mus2mid's clamp. */
            if (b > MIDI_DATA_MASK)
            {
                b = MIDI_DATA_MASK;
            }

            status = a ? MIDI_CONTROL_CHANGE : MIDI_PROGRAM_CHANGE;
            a = a ? controller[a] : b;
            break;
        }

        default:
        {
            return 0;
        }
        }

        if (!add_event(s, tick, status | channel, a, b, 0))
        {
            return 0;
        }

        if (desc & 128)
        {
            uint32_t delay;

            if (!variable_length(&r, &delay, 5))
            {
                return 0;
            }

            tick += delay;
        }
    }

    return 0;
}

/* Only Program Change and Channel Pressure have a single data byte.
 * Include the status byte in the length, even when the file omitted it. */
static int channel_length(unsigned status)
{
    unsigned type = status & MIDI_TYPE_MASK;
    return type == MIDI_PROGRAM_CHANGE || type == MIDI_CHANNEL_PRESSURE ? 2 : 3;
}

static bool escaped_channel(const Packet *packet)
{
    /* A channel status cannot be part of a SysEx data field. Recognise a
     * complete escaped message only after checking its length and data
     * bytes, as the player indexes its channel history with these values. */
    const uint8_t *data = packet->data;
    return data[0] >= MIDI_NOTE_OFF && data[0] < MIDI_SYSEX_START && packet->length == channel_length(data[0]) &&
           data[1] <= MIDI_DATA_MASK && (packet->length == 2 || data[2] <= MIDI_DATA_MASK);
}

static int read_track(NavyScore *s, Reader r)
{
    uint64_t tick = 0;
    int running = 0;
    uint8_t port = 0;

    while (r.pos < r.end)
    {
        uint32_t delay;

        if (!variable_length(&r, &delay, 4) || r.pos == r.end)
        {
            return 0;
        }

        tick += delay;

        int status = *r.pos;

        /* A leading data byte reuses the last channel status on this track.
         * Leave the reader on that byte so it becomes the first argument. */
        if (status > MIDI_DATA_MASK)
        {
            ++r.pos;
        }
        else
        {
            status = running;
        }

        if (status >= MIDI_NOTE_OFF && status < MIDI_SYSEX_START)
        {
            running = status;
            int a = byte(&r);
            int b = channel_length(status) == 2 ? 0 : byte(&r);

            if (a < 0 || a > MIDI_DATA_MASK || b < 0 || b > MIDI_DATA_MASK || !add_event(s, tick, status, a, b, port))
            {
                return 0;
            }

            continue;
        }

        /* Meta and SysEx events cancel running status. Their length, rather
         * than any delimiter in the payload, establishes the next boundary. */
        running = 0;

        if (status != SMF_META && status != MIDI_SYSEX_START && status != SMF_ESCAPE)
        {
            return 0;
        }

        int meta = status == SMF_META ? byte(&r) : -1;
        uint32_t size;

        if ((status == SMF_META && meta < 0) || !variable_length(&r, &size, 4) || size > (size_t)(r.end - r.pos))
        {
            return 0;
        }

        if (meta == SMF_END_OF_TRACK)
        {
            if (tick > s->end_tick)
            {
                s->end_tick = tick;
            }

            return size == 0 && r.pos == r.end;
        }

        if (meta == SMF_MIDI_PORT)
        {
            if (size != 1)
            {
                return 0;
            }

            port = r.pos[0];
        }
        else if (meta == SMF_SET_TEMPO)
        {
            /* Tempo is a non-zero, big-endian 24-bit count of microseconds
             * per quarter note. Preserve all three bytes until tracks merge. */
            if (size != 3 || !(r.pos[0] | r.pos[1] | r.pos[2]))
            {
                return 0;
            }

            if (!add_event(s, tick, SMF_META, r.pos[0], r.pos[1], r.pos[2]))
            {
                return 0;
            }
        }
        else if (status == MIDI_SYSEX_START || (status == SMF_ESCAPE && size != 0))
        {
            /* A four-byte VLQ limits size to 28 bits. In a file F7 introduces
             * a continuation or escape packet. Only F0 needs to be prepended
             * to the wire data, which carries its own F7 when required. */
            int prefix = status == MIDI_SYSEX_START;

            if (!add_event(s, tick, status, 0, 0, port))
            {
                return 0;
            }

            Packet *packet = malloc(sizeof(*packet) + prefix + size);

            if (!packet)
            {
                return 0;
            }

            packet->length = prefix + (int)size;

            if (prefix)
            {
                packet->data[0] = MIDI_SYSEX_START;
            }

            memcpy(packet->data + prefix, r.pos, size);
            s->events[s->count - 1].packet = packet;
        }

        r.pos += size;
    }

    return 0;
}

static int compare_events(const void *lhs, const void *rhs)
{
    const Event *a = lhs, *b = rhs;

    if (a->time != b->time)
    {
        return a->time < b->time ? -1 : 1;
    }

    return (a->order > b->order) - (a->order < b->order);
}

static int read_smf(NavyScore *s, const unsigned char *data, size_t length, uint32_t *step)
{
    if (length < 14)
    {
        return 0;
    }

    /* MThd has an eight-byte chunk header followed by at least six bytes
     * for format, track count and time division (three big-endian words).
     * Formats 0 and 1 share a timeline. Format 0 contains exactly one track. */
    uint32_t header = be32(data + 4);
    unsigned tracks = (unsigned)data[10] << 8 | data[11];
    unsigned division = (unsigned)data[12] << 8 | data[13];

    if (header < 6 || header > length - 8 || data[8] || data[9] > 1 || !tracks || (!data[9] && tracks != 1))
    {
        return 0;
    }

    if (division & SMF_SMPTE_FLAG)
    {
        /* The high byte encodes negative frames per second in two's
         * complement. The low byte holds ticks per frame. */
        unsigned fps = 256 - data[12];

        if ((fps != 24 && fps != 25 && fps != 29 && fps != 30) || !data[13])
        {
            return 0;
        }

        /* SMPTE -29 denotes 30000 / 1001 frames per second. */
        s->division = (fps == 29 ? 30000 : fps) * data[13];
        s->scale = 1;
        *step = fps == 29 ? 1001 : 1;
    }
    else
    {
        s->division = division;

        if (!s->division)
        {
            return 0;
        }

        /* Before the first Set Tempo event, 120 BPM gives 500000 us per quarter note. */
        s->scale = USEC_PER_SECOND;
        *step = USEC_PER_SECOND / 2;
    }

    size_t pos = 8 + (size_t)header;

    while (tracks)
    {
        if (length - pos < 8)
        {
            return 0;
        }

        uint32_t size = be32(data + pos + 4);

        if (size > length - pos - 8)
        {
            return 0;
        }

        if (!memcmp(data + pos, "MTrk", 4))
        {
            Reader track = {data + pos + 8, data + pos + 8 + size};

            if (!read_track(s, track))
            {
                return 0;
            }

            --tracks;
        }

        pos += 8 + size;
    }

    if (data[9] && s->count > 1)
    {
        qsort(s->events, s->count, sizeof(Event), compare_events);
    }

    return 1;
}

NavyScore *navy_score_load(const void *source, int length)
{
    const unsigned char *data = source;

    if (!data || length < 4)
    {
        return NULL;
    }

    NavyScore *s = calloc(1, sizeof(*s));

    if (!s)
    {
        return NULL;
    }

    uint32_t step = 1;
    int ok = !memcmp(data, "MUS\x1a", 4) ? read_mus(s, data, (size_t)length) : !memcmp(data, "MThd", 4) && read_smf(s, data, (size_t)length, &step);

    /* A sentinel keeps a trailing rest audible even if every note has ended.
     * Resolve tempo events after merging so a tempo in one track governs
     * subsequent ticks in all tracks. */
    if (!ok || !add_event(s, s->end_tick, 0, 0, 0, 0))
    {
        goto failed;
    }

    size_t kept = 0;
    uint64_t time = 0, last_tick = 0;

    for (size_t i = 0; i < s->count; ++i)
    {
        Event e = s->events[i];
        uint64_t delta = e.time - last_tick;

        if (delta > (UINT64_MAX - time) / step)
        {
            goto failed;
        }

        time += delta * step;
        last_tick = e.time;

        if (e.bytes[0] == SMF_META)
        {
            /* A new tempo takes effect after the delta leading up to it.
             * SMPTE time is tied to video frames and ignores tempo changes. */
            if (s->scale == USEC_PER_SECOND)
            {
                step = (uint32_t)e.bytes[1] << 16 | (unsigned)e.bytes[2] << 8 | e.bytes[3];
            }
        }
        else
        {
            e.time = time;

            /* Move ownership when compacting past tempo events. A later
             * overflow may still send the whole array through free(). */
            s->events[i].packet = NULL;
            s->events[kept++] = e;
        }
    }

    s->count = kept;

    return s;

failed:
    navy_score_free(s);

    return NULL;
}

void navy_score_free(NavyScore *s)
{
    if (s)
    {
        for (size_t i = 0; i < s->count; ++i)
        {
            free(s->events[i].packet);
        }

        free(s->events);
        free(s);
    }
}

void navy_score_rewind(NavyScore *s)
{
    if (s)
    {
        s->next = 0;
        s->frame = 0;
    }
}

static uint64_t event_frame(const NavyScore *s, uint64_t time, unsigned rate, bool round_up)
{
    uint64_t clock = (uint64_t)s->division * s->scale;
    uint64_t seconds = time / clock, fraction = time % clock;

    /* ceil(x) = rate - floor(rate - x) within each second. Taking the
     * complement before scaling preserves even a sub-unit remainder. */
    if (round_up)
    {
        fraction = clock - fraction;
    }

    /* Compute floor(fraction * rate / clock) without overflowing 64 bits.
     * Splitting fraction into whole divisions and a remainder bounds the
     * two products. The outer division by scale is the last rounding step. */
    uint64_t subframe = ((fraction / s->division) * rate + (fraction % s->division) * rate / s->division) / s->scale;

    if (round_up)
    {
        subframe = rate - subframe;
    }

    if (seconds > (UINT64_MAX - subframe) / rate)
    {
        return UINT64_MAX;
    }

    return seconds * rate + subframe;
}

uint64_t navy_score_duration(const NavyScore *s, int rate)
{
    return s && rate > 0 ? event_frame(s, s->events[s->count - 1].time, (unsigned)rate, true) : 0;
}

int navy_score_event(const NavyScore *s, size_t index, int rate, NavyScoreEvent *event)
{
    /* The final sentinel carries the duration, never a MIDI message. */
    if (!s || !event || rate <= 0 || index >= s->count - 1)
    {
        return 0;
    }

    const Event *e = &s->events[index];
    event->frame = event_frame(s, e->time, (unsigned)rate, true);
    event->data = e->packet ? e->packet->data : e->bytes;
    event->length = e->packet ? e->packet->length : channel_length(e->bytes[0]);
    event->sysex = e->packet && !(e->bytes[0] == SMF_ESCAPE && escaped_channel(e->packet));
    event->port = e->bytes[3];
    return 1;
}

int navy_score_render(NavyScore *s, int rate, short *stereo, int frames, void (*midi)(const unsigned char *, int), void (*render)(short *, int))
{
    if (!s || rate <= 0 || !stereo || frames <= 0 || !midi || !render)
    {
        return 0;
    }

    int written = 0;

    while (s->next < s->count)
    {
        const Event *e = &s->events[s->next];

        if (e->packet)
        {
            /* The streaming API used by Doom accepts channel messages only. */
            ++s->next;
            continue;
        }

        uint64_t target = event_frame(s, e->time, (unsigned)rate, false);

        if (target > s->frame)
        {
            int count = frames - written;

            if (!count)
            {
                break;
            }

            if ((uint64_t)count > target - s->frame)
            {
                count = (int)(target - s->frame);
            }

            render(stereo + (size_t)written * 2, count);
            written += count;
            s->frame += count;

            if (s->frame < target)
            {
                break;
            }
        }

        if (e->bytes[0])
        {
            midi(e->bytes, channel_length(e->bytes[0]));
        }

        ++s->next;
    }

    return written;
}
