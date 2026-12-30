#include "miniSDL-canvas-stub.h"
#include "../libs/libminiSDL/src/internal.h"
#include <SDL.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(cond) \
    do \
    { \
        if (!(cond)) \
        { \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
            exit(1); \
        } \
    } while (0)

static pthread_mutex_t observation = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t submitted = PTHREAD_COND_INITIALIZER;
static int writes;
static int draw_calls;

/* One complete callback fits. The worker cannot write a second block
 * until the simulated display consumes the first one inside DrawRect. */
static int block_bytes;
static int free_bytes;

void NDL_OpenAudio(int freq, int channels, int samples)
{
    (void)freq;
    block_bytes = channels * samples * (int)sizeof(int16_t);
    free_bytes = block_bytes;
}

void NDL_CloseAudio(void)
{
}

int NDL_PlayAudio(void *buf, int len)
{
    CHECK(buf && len == block_bytes && free_bytes == block_bytes);
    free_bytes = 0;

    CHECK(pthread_mutex_lock(&observation) == 0);
    ++writes;
    CHECK(pthread_cond_signal(&submitted) == 0);
    CHECK(pthread_mutex_unlock(&observation) == 0);

    return len;
}

int NDL_QueryAudio(void)
{
    return free_bytes;
}

static void wait_for_write(int expected)
{
    struct timespec deadline;
    CHECK(clock_gettime(CLOCK_REALTIME, &deadline) == 0);
    deadline.tv_sec += 5;

    CHECK(pthread_mutex_lock(&observation) == 0);
    while (writes < expected)
        CHECK(pthread_cond_timedwait(&submitted, &observation, &deadline) == 0);

    CHECK(writes == expected);
    CHECK(pthread_mutex_unlock(&observation) == 0);
}

void NDL_DrawRect(uint32_t *pixels, int x, int y, int w, int h)
{
    CHECK(SDL_IsGuiThread());
    CHECK(pixels && x == 0 && y == 0 && w == 2 && h == 2);
    ++draw_calls;

    SDL_LockAudio();
    CHECK(free_bytes == 0);
    free_bytes = block_bytes;
    SDL_UnlockAudio();

    /* The GUI is blocked in a draw, with no event or timer pump. */
    wait_for_write(2);
}

static void fill_audio(void *userdata, uint8_t *stream, int len)
{
    (void)userdata;
    CHECK(stream != NULL);
    CHECK(len > 0);
    CHECK(!SDL_IsGuiThread());
    memset(stream, 0, (size_t)len);
}

int main(void)
{
    SDL_AudioSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.freq = 44100;
    spec.format = AUDIO_S16SYS;
    spec.channels = 2;
    spec.samples = 1024;
    spec.callback = fill_audio;

    CHECK(SDL_InitEvents() == 0);
    CHECK(SDL_OpenAudio(&spec, NULL) == 0);
    SDL_PauseAudio(0);

    wait_for_write(1);

    SDL_Surface *surface = SDL_CreateRGBSurface(0, 2, 2, 32, DEFAULT_RMASK, DEFAULT_GMASK, DEFAULT_BMASK, DEFAULT_AMASK);
    CHECK(surface != NULL);
    SDL_UpdateRect(surface, 0, 0, 0, 0);

    CHECK(draw_calls == 1);

    SDL_FreeSurface(surface);
    CHECK(SDL_ShutdownAudio() == 0);
    SDL_QuitEvents();
    puts("miniSDL audio during video drawing passed");
    return 0;
}
