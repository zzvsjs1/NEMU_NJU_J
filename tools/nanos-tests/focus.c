#define _GNU_SOURCE
#include <SDL2/SDL.h>
#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

/* Inject complete F2..F5,F1 press/release pairs through the same host input
 * entry point as a physical keyboard. Only the child NEMU process loads us.
 * The first eight seconds allow the five programmes to initialise. */
enum
{
    WARMUP_MS = 8000,
    SLOT_MS = 1200,
    GROUPS = 5,
    SWITCHES = 25,
};

static uint64_t now_us(void)
{
    struct timespec t;
    int rc = clock_gettime(CLOCK_MONOTONIC, &t);
    assert(rc == 0);
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

int SDL_PollEvent(SDL_Event *event)
{
    static int (*next_event)(SDL_Event *);
    static uint64_t next_key;
    static int release;
    static unsigned emitted;

    if (!next_event)
    {
        next_event = dlsym(RTLD_NEXT, "SDL_PollEvent");
        assert(next_event);
        next_key = now_us() + WARMUP_MS * 1000;
    }

    if (event && release)
    {
        *event = (SDL_Event){.type = SDL_KEYUP};
        event->key.keysym.scancode = SDL_SCANCODE_F1 + emitted % GROUPS;
        release = 0;
        return 1;
    }

    uint64_t now = now_us();
    if (event && now >= next_key)
    {
        if (emitted == SWITCHES)
        {
            fprintf(stderr, "GAMES END keys=%u\n", emitted);
            next_key = UINT64_MAX;
            *event = (SDL_Event){.type = SDL_QUIT};
        }
        else
        {
            unsigned group = ++emitted % GROUPS;
            *event = (SDL_Event){.type = SDL_KEYDOWN};
            event->key.keysym.scancode = SDL_SCANCODE_F1 + group;
            fprintf(stderr, "GAMES INPUT group=%u host_us=%llu\n", group, (unsigned long long)now);
            release = 1;
            next_key += SLOT_MS * 1000;
        }

        return 1;
    }

    return next_event(event);
}
