#ifndef NAVY_DOOM_AUDIO_H
#define NAVY_DOOM_AUDIO_H

#include <SDL_mixer.h>

static inline int navy_open_audio(int rate, int frames_per_block)
{
    /* Keep a spare block while Doom's main loop prepares the next refill. */
    return Mix_OpenAudioWithQueueTarget(rate, AUDIO_S16SYS, 2, frames_per_block, 2);
}

#endif
