#include <NDL.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sdl-audio.h>
#include <sdl-general.h>
#include "internal.h"

#include <sched.h>
#include <stdbool.h>

#ifdef __NAVY_PTHREAD__
#include <navy/mutex.h>
#endif

static _Thread_local char sdl_error_message[256] = "No SDL error recorded";

pthread_mutex_t SDL_QueueMutex;
pthread_mutex_t SDL_AudioMutex;

static int reserve_mutexes(void)
{
    /* Navy recycles idle static mutexes. Reserve both explicitly before
     * publishing either, even when an entry point precedes SDL_Init.
     * Keep them for the process lifetime so SDL_Quit cannot destroy a
     * lock underneath a late event post or an audio operation. */
    enum
    {
        EMPTY,
        INITIALISING,
        READY
    };

    static unsigned state;
    while (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != READY)
    {
        unsigned expected = EMPTY;
        if (!__atomic_compare_exchange_n(&state, &expected, INITIALISING, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        {
            sched_yield();
            continue;
        }

        /* pthread_once cannot report failure and allow another attempt. */
        int error = pthread_mutex_init(&SDL_QueueMutex, NULL);
        if (!error)
        {
            error = pthread_mutex_init(&SDL_AudioMutex, NULL);
            if (error)
                pthread_mutex_destroy(&SDL_QueueMutex);
        }

        __atomic_store_n(&state, error ? EMPTY : READY, __ATOMIC_RELEASE);
        return error;
    }

    return 0;
}

int SDL_LockInternal(pthread_mutex_t *mutex, int *previous)
{
    int error = pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, previous);
    if (error)
        return SDL_SetError("miniSDL: cannot disable cancellation (%d)", error);

    error = reserve_mutexes();
    if (!error)
        error = pthread_mutex_lock(mutex);

    if (error)
    {
        pthread_setcancelstate(*previous, NULL);
        return SDL_SetError("miniSDL: mutex unavailable (%d)", error);
    }

    return 0;
}

void SDL_UnlockInternal(pthread_mutex_t *mutex, int previous)
{
    int error = pthread_mutex_unlock(mutex);
    if (error)
        SDL_SetError("miniSDL: mutex unlock failed (%d)", error);

    pthread_setcancelstate(previous, NULL);
}

int SDL_Init(uint32_t flags)
{
    if (SDL_InitEvents() < 0)
        return -1;

    return NDL_Init(flags);
}

void SDL_Quit()
{
    if (!SDL_RequireGuiThread())
        return;

    /* The callback can post an event. Join before closing either the wake
     * pipe or any descriptors and mappings owned by NDL. */
    if (SDL_ShutdownAudio() < 0)
        return;

    SDL_ResetTimers();
    SDL_QuitEvents();

    NDL_Quit();
}

void SDL_QuitSubSystem(uint32_t flags)
{
    /*
     * miniSDL has a process-wide NDL initialisation model rather than independent
     * SDL subsystems.  Keep this SDL 1.2 entry point as a source-compatible no-op;
     * concrete resources such as audio devices are closed by their own APIs.
     *
     * This matters for old SDL ports that call SDL_QuitSubSystem(SDL_INIT_AUDIO)
     * after Mix_CloseAudio().  Returning here preserves their shutdown sequence
     * without tearing down framebuffer or event state that may still be owned by
     * the rest of the Navy process.
     */
    (void)flags;
}

char *SDL_GetError()
{
    return sdl_error_message;
}

int SDL_SetError(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(sdl_error_message, sizeof(sdl_error_message), fmt, ap);
    va_end(ap);

    sdl_error_message[sizeof(sdl_error_message) - 1] = '\0';
    return -1;
}

struct SDL_mutex
{
#ifdef __NAVY_PTHREAD__
    NavyMutex handle;
#else
    pthread_mutex_t handle;
#endif
};

SDL_mutex *SDL_CreateMutex(void)
{
    SDL_mutex *mutex = calloc(1, sizeof(*mutex));
    if (!mutex)
    {
        SDL_SetError("SDL_CreateMutex: allocation failed");
        return NULL;
    }

    /* Zero-initialisation suffices on Navy. The host needs an explicit
     * recursive mutex attribute to provide the same SDL semantics. */
#ifndef __NAVY_PTHREAD__
    pthread_mutexattr_t attributes;
    int error = pthread_mutexattr_init(&attributes);

    if (!error)
    {
        error = pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
        if (!error)
            error = pthread_mutex_init(&mutex->handle, &attributes);

        pthread_mutexattr_destroy(&attributes);
    }

    if (error)
    {
        SDL_SetError("SDL_CreateMutex: pthread error %d", error);
        free(mutex);
        return NULL;
    }
#endif

    return mutex;
}

void SDL_DestroyMutex(SDL_mutex *mutex)
{
    if (!mutex)
        return;

#ifdef __NAVY_PTHREAD__
    int error = navy_mutex_destroy(&mutex->handle);
#else
    int error = pthread_mutex_destroy(&mutex->handle);
#endif

    if (error)
    {
        SDL_SetError("SDL_DestroyMutex: mutex is still in use");
        return;
    }

    free(mutex);
}

int SDL_mutexP(SDL_mutex *mutex)
{
    if (!mutex)
        return SDL_SetError("SDL_LockMutex: null mutex");

#ifdef __NAVY_PTHREAD__
    int error = navy_mutex_lock(&mutex->handle);
#else
    int error = pthread_mutex_lock(&mutex->handle);
#endif

    if (error)
        return SDL_SetError("SDL_LockMutex: error %d", error);

    return 0;
}

int SDL_mutexV(SDL_mutex *mutex)
{
    if (!mutex)
        return SDL_SetError("SDL_UnlockMutex: null mutex");

#ifdef __NAVY_PTHREAD__
    int error = navy_mutex_unlock(&mutex->handle);
#else
    int error = pthread_mutex_unlock(&mutex->handle);
#endif

    if (error)
        return SDL_SetError("SDL_UnlockMutex: error %d", error);

    return 0;
}

int SDL_ShowCursor(int toggle)
{
    return 0;
}

void SDL_WM_SetCaption(const char *title, const char *icon)
{
    // Do nothing.
}
