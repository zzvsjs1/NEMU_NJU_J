#ifndef NAVY_DOOM_AUDIO_H
#define NAVY_DOOM_AUDIO_H

#include <SDL_mixer.h>

static inline int navy_open_audio(int rate, int frames_per_block)
{
    /* At 60 Hz one refill gap can exceed 65 ms. Leave a block in reserve
     * while the game renders the next one and the host drains the queue. */
    return Mix_OpenAudioWithQueueTarget(rate, AUDIO_S16SYS, 2, frames_per_block, 4);
}

#endif
