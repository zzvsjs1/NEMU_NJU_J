#ifndef NAVY_MUSIC_PLAYER_H
#define NAVY_MUSIC_PLAYER_H

#include "pcm.h"
#include <navy_score.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    /* All clocks count hundredths of a frame. MIDI uses the synthesiser
     * rate, while WAV and FLAC use the source rate for exact positioning. */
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
        /* At most one source is loaded. A valid track always has a non-zero duration. */
        NavyScore *score;
        PcmStream *pcm;
        Playback state;
        uint64_t position, duration; // In hundredths of a frame. Position includes PCM already in the queue.
        uint16_t tracks, division;
        uint8_t format;
        int volume, speed;                 // Percentages
        uint8_t level[MIDI_CHANNEL_COUNT]; // MIDI velocities or PCM output peaks (left, right), 0..127.
        uint16_t muted_channels;           // Bit 0 corresponds to display channel 1.

        size_t next; // Index of the first event still to be sent to the synth.
        int synth, audio;
        int capacity; // Audio queue capacity in bytes.
        int tail;     // -1 during playback, then remaining MIDI release frames. Zero waits for the queue to drain.
    } Player;

    static inline uint32_t player_rate(const Player *p)
    {
        return p->pcm ? p->pcm->rate : (uint32_t)MIDI_RATE;
    }

    static inline uint32_t player_second(const Player *p)
    {
        return player_rate(p) * 100;
    }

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
