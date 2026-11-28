#include "navy_score.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    const unsigned char *pos, *end;
} Reader;

typedef struct
{
    /* Absolute ticks while decoding, then absolute units of the score clock. */
    uint64_t time;
    uint32_t order;
    unsigned char bytes[4];
} Event;

struct NavyScore
{
    Event *events;
    size_t count, capacity, next;
    uint64_t end_tick, frame;

    /* Units per second = division * scale. PPQN uses scale=1000000 so that
     * tempo changes and fractional tick lengths are represented exactly. */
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

static int variable_length(Reader *r, uint32_t *result, int limit)
{
    uint32_t value = 0;

    for (int i = 0; i < limit; ++i)
    {
        int next = byte(r);

        if (next < 0 || value > (UINT32_MAX >> 7))
            return 0;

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
            return 0;

        size_t n = s->capacity ? 2 * s->capacity : 64;
        Event *events = realloc(s->events, n * sizeof(Event));

        if (!events)
            return 0;

        s->capacity = n;
        s->events = events;
    }

    Event e = {tick, (uint32_t)s->count, {(unsigned char)status, (unsigned char)a, (unsigned char)b, (unsigned char)c}};
    s->events[s->count++] = e;

    return 1;
}

static int read_mus(NavyScore *s, const unsigned char *data, size_t length)
{
    static const unsigned char controller[] = {0, 32, 1, 7, 10, 11, 91, 93, 64, 67, 120, 123, 126, 127, 121};

    if (length < 16)
        return 0;

    unsigned start = le16(data + 6), size = le16(data + 4);

    if (start < 16 + 2 * le16(data + 12) || start > length || size > length - start)
        return 0;

    Reader r = {data + start, data + start + size};
    unsigned char velocity[16];
    memset(velocity, 127, sizeof(velocity));

    s->division = 140;
    s->scale = 1;
    uint64_t tick = 0;
    int desc;

    while ((desc = byte(&r)) >= 0)
    {
        int ch = desc & 15;
        /* MUS reserves channel 15 for drums. MIDI reserves channel 9. */
        int channel = ch == 15 ? 9 : ch >= 9 ? ch + 1 : ch;
        int type = (desc >> 4) & 7;

        if (type == 6)
        {
            s->end_tick = tick;
            return 1;
        }

        int a = byte(&r), b = 0, status;

        if (a < 0)
            return 0;

        switch (type)
        {
        case 0:
            status = 0x80;

            if (a > 127)
                return 0;

            break;

        case 1:
            status = 0x90;

            if (a & 128)
            {
                int v = byte(&r);

                if (v < 0 || v > 127)
                    return 0;

                velocity[ch] = (unsigned char)v;
            }

            a &= 127;
            b = velocity[ch];
            break;

        case 2:
            status = 0xe0;
            b = a >> 1;
            a = (a & 1) << 6;
            break;

        case 3:
            if (a < 10 || a > 14)
                return 0;

            status = 0xb0;
            a = controller[a];
            break;

        case 4:
            if (a > 9 || (b = byte(&r)) < 0)
                return 0;

            /* Some Doom controllers exceed 127. Match mus2mid's clamp. */
            if (b > 127)
                b = 127;

            status = a ? 0xb0 : 0xc0;
            a = a ? controller[a] : b;
            break;

        default:
            return 0;
        }

        if (!add_event(s, tick, status | channel, a, b, 0))
            return 0;

        if (desc & 128)
        {
            uint32_t delay;

            if (!variable_length(&r, &delay, 5))
                return 0;

            tick += delay;
        }
    }

    return 0;
}

static int read_track(NavyScore *s, Reader r)
{
    uint64_t tick = 0;
    int running = 0;

    while (r.pos < r.end)
    {
        uint32_t delay;

        if (!variable_length(&r, &delay, 4) || r.pos == r.end)
            return 0;

        tick += delay;

        int status = *r.pos;

        if (status & 128)
            ++r.pos;
        else
            status = running;

        if (status >= 0x80 && status < 0xf0)
        {
            running = status;
            int a = byte(&r);
            int type = status >> 4;
            int b = type == 12 || type == 13 ? 0 : byte(&r);

            if (a < 0 || a > 127 || b < 0 || b > 127 || !add_event(s, tick, status, a, b, 0))
                return 0;

            continue;
        }

        /* Meta and SysEx events cancel running status. Their length, rather
         * than any delimiter in the payload, establishes the next boundary. */
        running = 0;

        if (status != 0xff && status != 0xf0 && status != 0xf7)
            return 0;

        int meta = status == 0xff ? byte(&r) : -1;
        uint32_t size;

        if ((status == 0xff && meta < 0) || !variable_length(&r, &size, 4) || size > (size_t)(r.end - r.pos))
            return 0;

        if (meta == 0x2f)
        {
            if (tick > s->end_tick)
                s->end_tick = tick;

            return size == 0 && r.pos == r.end;
        }

        if (meta == 0x51)
        {
            if (size != 3 || !(r.pos[0] | r.pos[1] | r.pos[2]))
                return 0;

            if (!add_event(s, tick, 0xff, r.pos[0], r.pos[1], r.pos[2]))
                return 0;
        }

        r.pos += size;
    }

    return 0;
}

static int compare_events(const void *lhs, const void *rhs)
{
    const Event *a = lhs, *b = rhs;

    if (a->time != b->time)
        return a->time < b->time ? -1 : 1;

    return (a->order > b->order) - (a->order < b->order);
}

static int read_smf(NavyScore *s, const unsigned char *data, size_t length, uint32_t *step)
{
    if (length < 14)
        return 0;

    uint32_t header = be32(data + 4);
    unsigned tracks = (unsigned)data[10] << 8 | data[11];

    if (header < 6 || header > length - 8 || data[8] || data[9] > 1 || !tracks || (!data[9] && tracks != 1))
        return 0;

    if (data[12] & 128)
    {
        unsigned fps = 256 - data[12];

        if ((fps != 24 && fps != 25 && fps != 29 && fps != 30) || !data[13])
            return 0;

        /* SMPTE -29 denotes 30000 / 1001 frames per second. */
        s->division = (fps == 29 ? 30000 : fps) * data[13];
        s->scale = 1;
        *step = fps == 29 ? 1001 : 1;
    }
    else
    {
        s->division = (unsigned)data[12] << 8 | data[13];

        if (!s->division)
            return 0;

        s->scale = 1000000;
        *step = 500000;
    }

    size_t pos = 8 + (size_t)header;

    while (tracks)
    {
        if (length - pos < 8)
            return 0;

        uint32_t size = be32(data + pos + 4);

        if (size > length - pos - 8)
            return 0;

        if (!memcmp(data + pos, "MTrk", 4))
        {
            Reader track = {data + pos + 8, data + pos + 8 + size};

            if (!read_track(s, track))
                return 0;

            --tracks;
        }

        pos += 8 + size;
    }

    if (data[9] && s->count > 1)
        qsort(s->events, s->count, sizeof(Event), compare_events);

    return 1;
}

NavyScore *navy_score_load(const void *source, int length)
{
    const unsigned char *data = source;

    if (!data || length < 4)
        return NULL;

    NavyScore *s = calloc(1, sizeof(*s));

    if (!s)
        return NULL;

    uint32_t step = 1;
    int ok = !memcmp(data, "MUS\x1a", 4) ? read_mus(s, data, (size_t)length) : !memcmp(data, "MThd", 4) && read_smf(s, data, (size_t)length, &step);

    /* A sentinel keeps a trailing rest audible even if every note has ended.
     * Tempo events are consumed here, so the mixer only sees channel events. */
    if (!ok || !add_event(s, s->end_tick, 0, 0, 0, 0))
        goto failed;

    size_t kept = 0;
    uint64_t time = 0, last_tick = 0;

    for (size_t i = 0; i < s->count; ++i)
    {
        Event e = s->events[i];
        uint64_t delta = e.time - last_tick;

        if (delta > (UINT64_MAX - time) / step)
            goto failed;

        time += delta * step;
        last_tick = e.time;

        if (e.bytes[0] == 0xff)
        {
            if (s->scale == 1000000)
                step = (uint32_t)e.bytes[1] << 16 | (unsigned)e.bytes[2] << 8 | e.bytes[3];
        }
        else
        {
            e.time = time;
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

static uint64_t event_frame(const NavyScore *s, uint64_t time, unsigned rate)
{
    uint64_t clock = (uint64_t)s->division * s->scale;
    uint64_t seconds = time / clock, fraction = time % clock;

    /* Split before multiplying to keep even high sample rates within 64 bits. */
    uint64_t subframe = ((fraction / s->division) * rate + (fraction % s->division) * rate / s->division) / s->scale;

    if (seconds > (UINT64_MAX - subframe) / rate)
        return UINT64_MAX;

    return seconds * rate + subframe;
}

int navy_score_render(NavyScore *s, int rate, short *stereo, int frames, void (*midi)(const unsigned char *, int), void (*render)(short *, int))
{
    if (!s || rate <= 0 || !stereo || frames <= 0 || !midi || !render)
        return 0;

    int written = 0;

    while (s->next < s->count)
    {
        const Event *e = &s->events[s->next];
        uint64_t target = event_frame(s, e->time, (unsigned)rate);

        if (target > s->frame)
        {
            int count = frames - written;

            if (!count)
                break;

            if ((uint64_t)count > target - s->frame)
                count = (int)(target - s->frame);

            render(stereo + (size_t)written * 2, count);
            written += count;
            s->frame += count;

            if (s->frame < target)
                break;
        }

        if (e->bytes[0])
        {
            unsigned type = e->bytes[0] >> 4;
            midi(e->bytes, type == 12 || type == 13 ? 2 : 3);
        }

        ++s->next;
    }

    return written;
}
