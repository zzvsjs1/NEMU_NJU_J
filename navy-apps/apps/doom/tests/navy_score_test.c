#include "../navy_score.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int frame, event_count;
static int event_frames[32];
static unsigned char messages[32][3];

static void record_event(const unsigned char *message, int length)
{
    assert(event_count < 32 && (length == 2 || length == 3));

    event_frames[event_count] = frame;
    memcpy(messages[event_count++], message, (size_t)length);
}

static void render(short *out, int count)
{
    assert(count > 0);

    for (int i = 0; i < count; ++i)
    {
        out[2 * i] = out[2 * i + 1] = 123;
    }

    frame += count;
}

static void play(NavyScore *score, int rate, int duration)
{
    short samples[2 * 17];
    int written;

    frame = event_count = 0;

    do
    {
        memset(samples, 0, sizeof(samples));
        written = navy_score_render(score, rate, samples, 17, record_event, render);

        assert(written >= 0 && written <= 17);

        for (int i = 0; i < 34; ++i)
            assert(samples[i] == (i < 2 * written ? 123 : 0));
    } while (written == 17);

    assert(frame == duration);
    assert(navy_score_render(score, rate, samples, 17, record_event, render) == 0);
}

static void check_mus(void)
{
    unsigned char mus[] = {'M', 'U',  'S',  26, 20, 0,    16, 0, 1,    0,    0,  0, 0,    0,   0,    0,  0x40, 0,
                           11,  0x90, 0xbc, 44, 2,  0x90, 61, 1, 0x9f, 0xa4, 99, 1, 0x20, 128, 0xb0, 11, 1,    0x60};
    assert(sizeof(mus) - 16 == mus[4]);

    NavyScore *score = navy_score_load(mus, sizeof(mus));
    assert(score);

    for (int pass = 0; pass < 2; ++pass)
    {
        play(score, 44100, 1575);

        assert(event_count == 6);
        assert(!memcmp(messages[0], (unsigned char[]){0xc0, 11}, 2));
        assert(!memcmp(messages[1], (unsigned char[]){0x90, 60, 44}, 3));
        assert(event_frames[2] == 630 && messages[2][2] == 44);
        assert(event_frames[3] == 945 && messages[3][0] == 0x99);
        assert(event_frames[4] == 1260 && messages[4][1] == 0 && messages[4][2] == 64);
        assert(messages[5][1] == 123);

        navy_score_rewind(score);
    }

    play(score, 11025, 393);
    assert(event_frames[2] == 157 && event_frames[3] == 236 && event_frames[4] == 315);

    navy_score_free(score);

    for (size_t n = 0; n < sizeof(mus); ++n)
        assert(!navy_score_load(mus, (int)n));

    mus[4]--; /* Marker lies past declared score. */
    assert(!navy_score_load(mus, sizeof(mus)));
}

static void check_midi(void)
{
    unsigned char midi[] = {'M', 'T', 'h', 'd', 0,    0,    0,  6,    0,    1,    0,  2,    0,    96, 'M',  'T',  'r', 'k', 0,
                            0,   0,   11,  96,  0xff, 0x51, 3,  0x0f, 0x42, 0x40, 96, 0xff, 0x2f, 0,  'M',  'T',  'r', 'k', 0,
                            0,   0,   14,  0,   0x90, 60,   88, 96,   61,   77,   48, 60,   0,    48, 0xff, 0x2f, 0};
    assert(sizeof(midi) - 41 == midi[40]);

    NavyScore *score = navy_score_load(midi, sizeof(midi));
    assert(score);

    play(score, 1000, 1500);

    assert(event_count == 3 && event_frames[1] == 500 && event_frames[2] == 1000);
    assert(!memcmp(messages[1], (unsigned char[]){0x90, 61, 77}, 3));

    navy_score_free(score);

    for (size_t n = 0; n < sizeof(midi); ++n)
        assert(!navy_score_load(midi, (int)n));

    midi[42] = 60; /* Running status without a preceding channel message. */
    assert(!navy_score_load(midi, sizeof(midi)));
}

static void check_smpte_and_skipped_events(void)
{
    unsigned char midi[] = {'M',  'T', 'h',  'd',  0, 0,    0,    6, 0, 0, 0, 1, 0xe3, 1,  'M', 'T',  'r', 'k', 0,  0,    0,    23, 0,
                            0xf0, 2,   0x7e, 0xf7, 0, 0xff, 0x51, 3, 1, 0, 0, 0, 0xd1, 25, 30,  0x82, 64,  1,   30, 0xff, 0x2f, 0};
    assert(sizeof(midi) - 22 == midi[21]);

    NavyScore *score = navy_score_load(midi, sizeof(midi));
    assert(score);

    play(score, 1000, 2002);

    assert(event_count == 2 && event_frames[1] == 1001);
    assert(!memcmp(messages[0], (unsigned char[]){0xd1, 25}, 2));

    navy_score_free(score);

    midi[12] = 0xe5; /* Unsupported SMPTE frame rate. */
    assert(!navy_score_load(midi, sizeof(midi)));
}

static void check_bad_events(void)
{
    unsigned char midi[] = {'M', 'T', 'h', 'd', 0,  0,    0,    6,    0,    0,    0,    1,  0,  96, 'M',  'T',  'r',
                            'k', 0,   0,   0,   12, 0x81, 0x80, 0x80, 0x80, 0x00, 0x90, 60, 80, 0,  0xff, 0x2f, 0};
    assert(!navy_score_load(midi, sizeof(midi))); /* Five-byte MIDI delta. */

    midi[22] = 0;
    midi[23] = 0xff;
    midi[24] = 1;
    midi[25] = 40; /* Truncated meta payload. */
    assert(!navy_score_load(midi, sizeof(midi)));

    unsigned char mus[] = {'M', 'U', 'S', 26, 3, 0, 16, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x30, 9, 0x60};
    assert(!navy_score_load(mus, sizeof(mus))); /* Invalid system controller. */

    mus[16] = 0x10;
    mus[17] = 0x80;
    mus[18] = 0xff; /* Out-of-range note velocity. */
    assert(!navy_score_load(mus, sizeof(mus)));
}

int main(void)
{
    check_mus();
    check_midi();
    check_smpte_and_skipped_events();
    check_bad_events();

    puts("MUS and SMF sequencer checks passed");

    return 0;
}
