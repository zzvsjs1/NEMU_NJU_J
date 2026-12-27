#include <navy_score.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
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
