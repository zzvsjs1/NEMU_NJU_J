#ifndef NMIDI_PLAYER_H
#define NMIDI_PLAYER_H

#include <navy_score.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    /* NMidi requests 32 kHz PCM from the SC-55. The score clock counts hundredths of a
     * frame, so one output frame advances position by speed units (100 at normal
     * speed). This changes event spacing without resampling or shifting pitch. */
    enum
    {
        MIDI_RATE = 32000,
        MIDI_SECOND = MIDI_RATE * 100
    };

    typedef enum
    {
        STOPPED,
        PLAYING,
        PAUSED,
        FINISHED
    } Playback;

    typedef struct
    {
        NavyScore *score;
        Playback state;
        uint64_t position, duration; // In score clock units. Position includes PCM already in the queue.
        uint16_t tracks, division;
        uint8_t format;
        int volume, speed;                 // Percentages
        uint8_t level[MIDI_CHANNEL_COUNT]; // Decaying peak Note On velocity on each channel.
        uint16_t muted_channels;           // Bit 0 corresponds to display channel 1.

        size_t next; // Index of the first event still to be sent to the synth.
        int synth, audio;
        int capacity; // Audio queue capacity in bytes.
        int tail;     // -1 during the score, then remaining release frames. Zero waits for the queue to drain.
    } Player;

    void player_init(Player *p);
    void player_destroy(Player *p);
    void player_pause(Player *p);
    void player_stop(Player *p);

    /* Return NULL on success or a diagnostic suitable for the status line.
     * A failed load keeps the current track and its playback state intact. */
    const char *player_load(Player *p, const char *path);
    const char *player_play(Player *p);
    const char *player_seek(Player *p, uint64_t position);
    const char *player_set_muted(Player *p, uint16_t channels);
    const char *player_pump(Player *p);

#ifdef __cplusplus
}
#endif

#endif
