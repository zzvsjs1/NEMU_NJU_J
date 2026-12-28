#ifndef NAVY_SCORE_H
#define NAVY_SCORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    typedef struct NavyScore NavyScore;

    /* Channel messages use one status byte followed by seven-bit data bytes.
     * For example, 0x91 means Note On (0x90) on channel index 1 (displayed as 2).
     * SysEx delimiters are complete bytes and carry no channel number. */
    enum
    {
        MIDI_CHANNEL_MASK = 0x0f,
        MIDI_CHANNEL_COUNT = MIDI_CHANNEL_MASK + 1,
        MIDI_TYPE_MASK = 0xf0,
        MIDI_DATA_MASK = 0x7f,

        MIDI_NOTE_OFF = 0x80,
        MIDI_NOTE_ON = 0x90,
        MIDI_KEY_PRESSURE = 0xa0,
        MIDI_CONTROL_CHANGE = 0xb0,
        MIDI_PROGRAM_CHANGE = 0xc0,
        MIDI_CHANNEL_PRESSURE = 0xd0,
        MIDI_PITCH_BEND = 0xe0,
        MIDI_SYSEX_START = 0xf0,
        MIDI_SYSEX_END = 0xf7
    };

    /* Bit 15 of the SMF time division selects SMPTE frame timing. A clear bit
     * means the entire field counts ticks per quarter note (PPQN). */
    enum
    {
        SMF_SMPTE_FLAG = 0x8000
    };

    /* Decodes a MUS or Standard MIDI File into owned events. The source buffer
     * may be released after this call. Invalid or unsupported input returns NULL. */
    NavyScore *navy_score_load(const void *data, int length);
    void navy_score_free(NavyScore *score);
    void navy_score_rewind(NavyScore *score);

    /* Random access leaves the streaming renderer's cursor untouched. The score
     * owns the returned bytes. SysEx packets include the leading F0, whereas F7
     * continuation/escape packets contain only their payload, as sent on the wire.
     * An escape carrying a single, complete channel message is reported as
     * that message (sysex == 0). All other packets retain their raw bytes.
     * The MIDI Port meta event selects the subsequent messages' output within
     * its track. All tracks and MUS scores default to port zero.
     * Both frame and duration round up to the first unit at or after the
     * exact score time, using the caller's rate in units per second. */
    typedef struct
    {
        uint64_t frame;
        const unsigned char *data;
        int length;
        int sysex;
        uint8_t port;
    } NavyScoreEvent;

    uint64_t navy_score_duration(const NavyScore *score, int rate);
    int navy_score_event(const NavyScore *score, size_t index, int rate, NavyScoreEvent *event);

    /* Use one sample rate between rewinds. This legacy streaming API rounds
     * down to whole frames. The callbacks receive MIDI channel messages
     * and spans of interleaved stereo frames up to the next event.
     * A short return means the score ended; unwritten frames are untouched. */
    int navy_score_render(NavyScore *score, int rate, short *stereo, int frames, void (*midi)(const unsigned char *, int),
                          void (*render)(short *, int));

#ifdef __cplusplus
}
#endif

#endif
