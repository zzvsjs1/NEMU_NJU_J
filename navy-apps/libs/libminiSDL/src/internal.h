#ifndef MINISDL_INTERNAL_H
#define MINISDL_INTERNAL_H

/* Only the GUI thread may consume input, run timers or publish a canvas.
 * Worker threads post events through the synchronised queue. */
#include <pthread.h>

extern pthread_mutex_t SDL_QueueMutex;
extern pthread_mutex_t SDL_AudioMutex;
int SDL_LockInternal(pthread_mutex_t *mutex, int *previous);
void SDL_UnlockInternal(pthread_mutex_t *mutex, int previous);
int SDL_InitEvents(void);
void SDL_QuitEvents(void);
void SDL_ResetTimers(void);
int SDL_IsGuiThread(void);
int SDL_RequireGuiThread(void);

void SDL_CheckTimers(void);
int SDL_NextWaitMs(void);

#endif
