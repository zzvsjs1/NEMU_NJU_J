#include <NDL.h>
#include <sdl-timer.h>
#include <stdio.h>
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <limits.h>
#include <string.h>
#include <time.h>
#include "internal.h"

#if defined(__NAVY__) && !defined(__ISA_NATIVE__) && !defined(_POSIX_TIMERS)
/* Nanos provides sleep even with Newlib's optional timer API disabled. */
int nanosleep(const struct timespec *request, struct timespec *remaining);
#endif

#define MAX_TIMERS 32

typedef struct
{
    bool active;
    bool running;
    uint32_t interval;
    uint32_t next_tick;
    SDL_NewTimerCallback callback;
    void *param;
} TimerSlot;

static TimerSlot timers[MAX_TIMERS];

void SDL_ResetTimers(void)
{
    memset(timers, 0, sizeof(timers));
}

static bool tick_reached(uint32_t now, uint32_t target)
{
    /*
     * Ticks are 32-bit milliseconds.  Signed subtraction keeps comparisons
     * correct across wrap-around as long as intervals stay below 2^31 ms.
     */
    return (int32_t)(now - target) >= 0;
}

SDL_TimerID SDL_AddTimer(uint32_t interval, SDL_NewTimerCallback callback, void *param)
{
    if (!SDL_RequireGuiThread() || callback == NULL || interval > INT32_MAX)
        return NULL;

    if (interval == 0)
        interval = 1;

    /*
     * Timers are checked from SDL_Delay() and SDL_PumpEvents(), not from an
     * interrupt or host thread.  Returning the slot address is stable because the
     * fixed table never moves.
     */
    for (int i = 0; i < MAX_TIMERS; i++)
    {
        if (!timers[i].active && !timers[i].running)
        {
            timers[i] = (TimerSlot){
                .active = true,
                .interval = interval,
                .next_tick = SDL_GetTicks() + interval,
                .callback = callback,
                .param = param,
            };
            return &timers[i];
        }
    }

    return NULL;
}

int SDL_RemoveTimer(SDL_TimerID id)
{
    TimerSlot *slot = (TimerSlot *)id;

    if (!SDL_RequireGuiThread() || slot == NULL)
        return 0;

    for (int i = 0; i < MAX_TIMERS; i++)
    {
        if (&timers[i] == slot && timers[i].active)
        {
            timers[i].active = false;
            return 1;
        }
    }

    return 0;
}

void SDL_CheckTimers(void)
{
    const uint32_t now = SDL_GetTicks();

    for (int i = 0; i < MAX_TIMERS; i++)
    {
        TimerSlot *slot = &timers[i];

        if (!slot->active || slot->running || !tick_reached(now, slot->next_tick))
            continue;

        /*
         * A callback can re-enter the event pump or replace its own timer.
         * Reserve this slot until the original callback finishes.
         */
        slot->running = true;
        uint32_t next_interval = slot->callback(slot->interval, slot->param);
        slot->running = false;

        if (!slot->active)
            continue;

        if (next_interval == 0 || next_interval > INT32_MAX)
        {
            slot->active = false;
        }
        else
        {
            slot->interval = next_interval;
            slot->next_tick = SDL_GetTicks() + next_interval;
        }
    }
}

int SDL_NextWaitMs(void)
{
    const uint32_t now = SDL_GetTicks();
    int delay = -1;

    for (int i = 0; i < MAX_TIMERS; ++i)
    {
        const TimerSlot *slot = &timers[i];
        if (!slot->active || slot->running)
            continue;

        if (tick_reached(now, slot->next_tick))
            return 0;

        const int remaining = (int)(slot->next_tick - now);
        if (delay < 0 || remaining < delay)
            delay = remaining;
    }

    return delay;
}

uint32_t SDL_GetTicks()
{
    /*
     * SDL exposes time since library initialisation.  NDL already normalises the
     * host clock to that epoch, so no extra conversion belongs in miniSDL.
     */
    return NDL_GetTicks();
}

void SDL_Delay(uint32_t ms)
{
    const uint32_t start = SDL_GetTicks();
    const bool gui = SDL_IsGuiThread();

    for (;;)
    {
        if (gui)
        {
            SDL_CheckTimers();
        }

        const uint32_t elapsed = SDL_GetTicks() - start;
        if (elapsed >= ms)
            return;

        uint32_t delay = ms - elapsed;
        const int service = gui ? SDL_NextWaitMs() : -1;
        if (service >= 0 && (uint32_t)service < delay)
            delay = service;

        if (delay == 0)
            continue;

        /* Input is deliberately left queued. Waiting on a readable input
         * descriptor here would spin for the rest of the requested delay. */
        const struct timespec duration = {.tv_sec = delay / 1000, .tv_nsec = (long)(delay % 1000) * 1000000};
        if (nanosleep(&duration, NULL) < 0 && errno != EINTR)
        {
            perror("SDL_Delay: nanosleep");
            return;
        }
    }
}
