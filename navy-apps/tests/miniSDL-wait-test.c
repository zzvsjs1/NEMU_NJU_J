#include <NDL.h>
#include <SDL.h>
#include "../libs/libminiSDL/src/internal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* A controlled clock advances only when a real wait is requested. This
 * catches both busy loops and oversleeping the earliest service deadline. */
static uint32_t ticks = UINT32_MAX - 4;
static unsigned reads, sleeps, waits;
static int sleep_ms[3], wait_ms;
static int device_capacity = 65536;

uint32_t NDL_GetTicks(void)
{
    assert(++reads < 100 && "elapsed time checked without sleeping");
    return ticks;
}

int nanosleep(const struct timespec *duration, struct timespec *remaining)
{
    (void)remaining;
    assert(sleeps < 3 && duration->tv_sec == 0 && duration->tv_nsec > 0);
    sleep_ms[sleeps++] = duration->tv_nsec / 1000000;
    ticks += duration->tv_nsec / 1000000;
    return 0;
}

int NDL_WaitInput(int timeout, int extra)
{
    assert(!waits && timeout > 0 && extra >= 0);
    ++waits;
    wait_ms = timeout;
    ticks += timeout;
    return 0;
}

int NDL_PollEvent(char *buffer, int size)
{
    (void)buffer;
    (void)size;
    return 0;
}

void NDL_TranslateMouse(int *x, int *y)
{
    (void)x;
    (void)y;
}

void NDL_OpenAudio(int rate, int channels, int samples)
{
    assert(rate == 8000 && channels == 1 && samples == 80);
}

void NDL_CloseAudio(void)
{
}

int NDL_QueryAudio(void)
{
    return device_capacity;
}

int NDL_PlayAudio(void *buffer, int size)
{
    assert(buffer && size > 0 && size <= device_capacity);
    return size;
}

static void fill(void *data, uint8_t *buffer, int size)
{
    (void)data;
    assert(size == (device_capacity < 160 ? device_capacity : 160));
    memset(buffer, 0, size);
}

static uint32_t push_timer(uint32_t interval, void *data)
{
    (void)data;
    SDL_Event event = {.user = {.type = SDL_USEREVENT, .code = interval}};
    assert(SDL_PushEvent(&event) == 0);
    return 0;
}

int main(void)
{
    SDL_Event event;
    assert(SDL_InitEvents() == 0);
    assert(!SDL_PollEvent(&event) && !sleeps && !waits);
    assert(SDL_AddTimer(7, push_timer, NULL));
    SDL_Delay(13);
    assert(sleeps == 2 && sleep_ms[0] == 7 && sleep_ms[1] == 6 && ticks == 8);
    assert(SDL_PollEvent(&event) && event.user.code == 7 && !waits);

    /* The worker services its ten-millisecond blocks independently. The
     * GUI can wait for its timer or an event posted through the wake pipe. */
    SDL_AudioSpec spec = {.freq = 8000, .format = AUDIO_S16SYS, .channels = 1, .samples = 80, .callback = fill};
    assert(SDL_OpenAudio(&spec, NULL) == 0);
    SDL_PauseAudio(0);
    assert(SDL_NextWaitMs() == -1);
    assert(SDL_AddTimer(19, push_timer, NULL));
    assert(SDL_WaitEvent(&event) == 1 && event.user.code == 19);
    assert(waits == 1 && wait_ms == 19);
    assert(SDL_ShutdownAudio() == 0);

    /* Even a device smaller than one block must not split a GUI delay. */
    device_capacity = 80;
    assert(SDL_OpenAudio(&spec, NULL) == 0);
    SDL_PauseAudio(0);
    SDL_Delay(9);
    assert(sleeps == 3 && sleep_ms[2] == 9);
    assert(SDL_ShutdownAudio() == 0);
    SDL_QuitEvents();
    puts("miniSDL deadline and wrap-around test passed");
}
