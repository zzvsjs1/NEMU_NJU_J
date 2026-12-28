#include <navy_score.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int streamed, message_frame;

static void stream_midi(const unsigned char *message, int length)
{
    assert(length == 3 && message[0] == 0x91);
    message_frame = streamed;
}

static void stream_audio(short *samples, int count)
{
    (void)samples;
    streamed += count;
}

static void test_rounding(void)
{
    /* At 480 PPQN a one-microsecond tempo change moves tick 16 from
     * exactly frame 735 to 735.00147, less than a hundredth of a frame. */
    uint8_t midi[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 1, 0xe0,
        'M', 'T', 'r', 'k', 0, 0, 0, 15,
        0, 0xff, 0x51, 3, 7, 0xa1, 0x20,
        16, 0x91, 60, 100, 0, 0xff, 0x2f, 0,
    };

    for (unsigned extra = 0; extra <= 1; ++extra)
    {
        midi[22 + 6] = 0x20 + extra;
        NavyScore *score = navy_score_load(midi, sizeof(midi));
        NavyScoreEvent event;
        assert(score && navy_score_event(score, 0, 44100, &event) && event.frame == 735 + extra);
        assert(navy_score_duration(score, 44100) == 735 + extra);
        assert(navy_score_event(score, 0, 4410000, &event) && event.frame == 73500 + extra);
        assert(navy_score_duration(score, 4410000) == 73500 + extra);

        /* Doom's streaming renderer retains its original floor convention. */
        short samples[2 * 736];
        streamed = message_frame = 0;
        assert(navy_score_render(score, 44100, samples, 736, stream_midi, stream_audio) == 735);
        assert(message_frame == 735);
        navy_score_free(score);
    }

    /* At the largest PPQN a direct product of fractional clock units
     * and rate would overflow 64 bits even for this half-second score. */
    const uint8_t large[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x7f, 0xff,
        'M', 'T', 'r', 'k', 0, 0, 0, 6,
        0x81, 0xff, 0x7f, 0xff, 0x2f, 0,
    };
    NavyScore *score = navy_score_load(large, sizeof(large));
    assert(score && navy_score_duration(score, INT32_MAX) == 1073741824);
    navy_score_free(score);
}

static void test_channel_escapes(void)
{
    const unsigned char file[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 32,
        0, 0xf7, 2, 0xc0, 16,
        0, 0xf7, 3, 0x90, 69, 100,
        0, 0xf7, 3, 0x90, 128, 100, // An invalid key must never index the player's note table.
        0, 0xf7, 2, 0x90, 69,
        0, 0xf7, 3, 9, 1, 0xf7,
        96, 0xff, 0x2f, 0,
    };
    NavyScore *score = navy_score_load(file, sizeof(file));
    NavyScoreEvent event;
    assert(score && navy_score_event(score, 0, 44100, &event) && !event.sysex && event.length == 2);
    assert(navy_score_event(score, 1, 44100, &event) && !event.sysex && event.length == 3);

    for (int i = 2; i < 5; ++i)
    {
        assert(navy_score_event(score, i, 44100, &event) && event.sysex);
    }

    navy_score_free(score);
}

static void test_ports(void)
{
    /* MIDI Port belongs to its track. It survives tempo changes and follows
     * both parts of a split SysEx through the merge at the same tick. */
    unsigned char file[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 2, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 43,
        0,  0xff, 0x21, 1, 1,
        0,  0xf0, 2, 0x7e, 0x7f, 0, 0xf7, 3, 9, 1, 0xf7,
        96, 0xff, 0x51, 3, 0x0f, 0x42, 0x40,
        0,  0x9f, 60, 90,
        48, 0xff, 0x21, 1, 7, 0, 0xcf, 42, // Keep the original port even if a player lacks that output.
        48, 0x8f, 60, 0, 0, 0xff, 0x2f, 0,
        'M', 'T', 'r', 'k', 0, 0, 0, 11,
        96, 0x9f, 64, 77, 96, 64, 0, 0, 0xff, 0x2f, 0,
    };
    NavyScore *score = navy_score_load(file, sizeof(file));
    assert(score && navy_score_duration(score, 44100) == 66150);

    const uint8_t ports[] = {1, 1, 1, 0, 7, 7, 0};
    const int frames[] = {0, 0, 22050, 22050, 44100, 66150, 66150};
    NavyScoreEvent event;

    for (size_t i = 0; i < sizeof(ports); ++i)
    {
        assert(navy_score_event(score, i, 44100, &event));
        assert(event.port == ports[i] && event.frame == (uint64_t)frames[i] && event.sysex == (i < 2));
    }

    assert(!navy_score_event(score, sizeof(ports), 44100, &event));
    navy_score_free(score);

    /* A port meta event has exactly one byte. With no payload the parser
     * must not consume the next event's delta as a port number. */
    const uint8_t invalid[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 8,
        0, 0xff, 0x21, 0, 96, 0xff, 0x2f, 0,
    };
    assert(!navy_score_load(invalid, sizeof(invalid)));
}

int main(void)
{
    test_channel_escapes();
    test_rounding();
    test_ports();
    /* Two tracks at 96 PPQN. The tempo doubles in duration after the first
     * beat. A split SysEx and running status both require decoding. */
    unsigned char file[] = {
        'M', 'T',  'h',  'd',  0,    0,    0,    6,  0,    1,    0,    2, 0, 96, // Format 1, two tracks at 96 PPQN
        'M', 'T',  'r',  'k',  0,    0,    0,    11,                             // Tempo track
        96,  0xff, 0x51, 3,    0x0f, 0x42, 0x40, 96, 0xff, 0x2f, 0,              // Change to 60 BPM, then end the track
        'M', 'T',  'r',  'k',  0,    0,    0,    25,                             // Event track
        0,   0xf0, 2,    0x7e, 0x7f, 0,    0xf7, 3,  9,    1,    0xf7,           // SysEx split across two packets
        0,   0xc0, 40,                                                           // Program change
        96,  0x90, 64,   77,   48,   64,   0,                                    // Note on and running-status release
        48,  0xff, 0x2f, 0,                                                      // End of track
    };

    NavyScore *score = navy_score_load(file, sizeof(file));
    assert(score);

    /* A malformed continuation must release the preceding owned packet. */
    file[sizeof(file) - 25 + 7] = 127;
    assert(!navy_score_load(file, sizeof(file)));
    memset(file, 0, sizeof(file));

    assert(navy_score_duration(score, 32000) == 48000);

    NavyScoreEvent event;
    assert(navy_score_event(score, 0, 32000, &event));
    assert(event.sysex && !event.frame && event.length == 3 && !memcmp(event.data, "\xf0\x7e\x7f", 3));

    assert(navy_score_event(score, 1, 32000, &event));
    assert(event.sysex && !event.frame && event.length == 3 && !memcmp(event.data, "\x09\x01\xf7", 3));

    assert(navy_score_event(score, 2, 32000, &event));
    assert(!event.sysex && !event.frame && event.length == 2 && !memcmp(event.data, "\xc0\x28", 2));

    assert(navy_score_event(score, 3, 32000, &event));
    assert(event.frame == 16000 && event.length == 3 && !memcmp(event.data, "\x90\x40\x4d", 3));

    assert(navy_score_event(score, 4, 32000, &event));
    assert(event.frame == 32000 && event.length == 3 && !memcmp(event.data, "\x90\x40\0", 3));

    assert(!navy_score_event(score, 5, 32000, &event));
    assert(!navy_score_event(score, SIZE_MAX, 32000, &event));

    navy_score_free(score);
    puts("MIDI timing, event access and SysEx passed");
}
