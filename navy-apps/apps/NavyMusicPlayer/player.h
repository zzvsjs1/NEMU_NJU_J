#ifndef NAVY_MUSIC_PLAYER_H
#define NAVY_MUSIC_PLAYER_H

#include "pcm.h"
#include <navy_score.h>
#include <stdint.h>
#include <sys/synth.h>

#ifdef __cplusplus
extern "C"
{
#endif

    /* Legacy SC-55 clock. Use player_second() for the active source. */
    enum
    {
        MIDI_RATE = 32000,
        MIDI_SECOND = MIDI_RATE * 100,
        PLAYER_MAX_CHANNELS = 2 * MIDI_CHANNEL_COUNT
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
        int volume, speed;                  // Percentages
        uint32_t model;                     // Affects MIDI only. PCM keeps its source rate.
        uint8_t level[PLAYER_MAX_CHANNELS]; // MIDI velocities or PCM output peaks (left, right), 0..127.
        uint32_t muted_channels;            // A1..A16 in bits 0..15, B1..B16 in bits 16..31.

        size_t next;   // Index of the first event still to be sent to the synth.
        uint32_t port; // Current MIDI output port on the open synthesiser.
        int synth, audio;
        uint32_t audio_rate; // Rate of the open queue until its final frames have played.
        int capacity; // Audio queue capacity in bytes.
        int tail;     // -1 during playback, then remaining MIDI release frames. Zero waits for the queue to drain.
        uint32_t deferred_mutes; // All Sound Off cannot interrupt an unfinished SysEx on the same input.
        uint8_t sysex_open[2];
    } Player;

    static inline uint32_t player_rate(const Player *p)
    {
        return p->pcm ? p->pcm->rate : synth_model_rate(p->model);
    }

    static inline uint32_t player_second(const Player *p)
    {
        return player_rate(p) * 100;
    }

    static inline int player_channels(const Player *p)
    {
        return p->model == SYNTH_MODEL_SC55 ? (int)MIDI_CHANNEL_COUNT : (int)PLAYER_MAX_CHANNELS;
    }

    const char *player_model_name(uint32_t model);
    void player_init(Player *p);
    void player_destroy(Player *p);
    void player_pause(Player *p);
    void player_stop(Player *p);

    /* Return NULL on success or a diagnostic suitable for the status line.
     * A failed load keeps the current track and its playback state intact. */
    const char *player_load(Player *p, const char *path);
    const char *player_play(Player *p);
    const char *player_seek(Player *p, uint64_t position);
    /* Keep PCM running. A failed MIDI restart remains paused on the selected model. */
    const char *player_set_model(Player *p, uint32_t model);
    const char *player_set_muted(Player *p, uint32_t channels);
    const char *player_pump(Player *p);

#ifdef __cplusplus
}
#endif

#endif
