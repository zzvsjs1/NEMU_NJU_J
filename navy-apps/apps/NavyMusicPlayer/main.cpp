#include "view.h"
#include <NDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/yield.h>

static int run(SDL_Surface *screen, const char *path)
{
    if (screen->w < Canvas::min_width || screen->h < Canvas::min_height)
    {
        fprintf(stderr, "NavyMusicPlayer requires at least %d x %d pixels\n", Canvas::min_width, Canvas::min_height);
        return 1;
    }

    const bool managed = getenv("NWM_APP") != nullptr;
    View view(screen);
    Session session;

    session.start(path);
    session.pump();
    view.draw(session);
    NDL_SetCursor(view.cursor());

    /* Playback and list rebound share a frame clock. Input can update the preview
     * immediately, and audio must be serviced faster than the 30 Hz UI. */
    constexpr uint32_t animation_interval_ms = 1000 / 30;
    constexpr int event_capacity = 32;
    uint32_t last = SDL_GetTicks();

    for (;;)
    {
        /* Drain one bounded batch before servicing audio. Mouse motion is
         * coalesced by miniSDL, and only the final preview needs painting. */
        SDL_Event events[event_capacity];
        int count = SDL_PeepEvents(events, event_capacity, SDL_GETEVENT, ~0u);
        bool button_event = false;

        for (int i = 0; i < count; ++i)
        {
            if (!view.input(session, events[i]))
            {
                return 0;
            }

            button_event |= events[i].type == SDL_MOUSEBUTTONDOWN || events[i].type == SDL_MOUSEBUTTONUP;
        }

        bool changed = count > 0;

        if (session.pump())
        {
            view.cancel_press();
            changed = true;
        }

        uint32_t now = SDL_GetTicks();

        /* Give a release or wheel tick its own frame. Time spent before
         * the event must not shorten the return, even for a batched drag. */
        if (button_event)
        {
            last = now;
        }
        else if (now - last >= animation_interval_ms)
        {
            changed |= view.animate(now - last) || session.player.state == PLAYING;
            last = now;
        }

        if (changed)
        {
            view.draw(session);
            NDL_SetCursor(view.cursor());
        }

        /* miniSDL's delay spins. Give NWM a chance to present the new
         * frame and forward any input before spending time in that loop. */
        if (managed)
        {
            sched_yield();
        }

        SDL_Delay(session.player.state == PLAYING ? 1 : 4);
    }
}

int main(int argc, char **argv)
{
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | NDL_INIT_NWM_MOUSE) < 0)
    {
        return 1;
    }

    SDL_Surface *screen = SDL_SetVideoMode(0, 0, 32, SDL_HWSURFACE);

    if (!screen)
    {
        fprintf(stderr, "NavyMusicPlayer display: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    int result = run(screen, argc > 1 ? argv[1] : nullptr);

    SDL_FreeSurface(screen);
    SDL_Quit();
    return result;
}
