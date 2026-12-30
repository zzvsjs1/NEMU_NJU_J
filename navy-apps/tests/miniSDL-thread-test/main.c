#include <SDL.h>
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#if defined(__NAVY__) && !defined(__ISA_NATIVE__)
#include "pthread/internal.h"
#include <sched.h>
#endif

static pthread_t gui;
static pthread_mutex_t observed = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t progress = PTHREAD_COND_INITIALIZER;
static unsigned callbacks;
static int locked;

static uint32_t unlock_worker(uint32_t interval, void *argument)
{
    (void)interval;
    assert(pthread_equal(gui, pthread_self()));
    assert(SDL_mutexV(argument) == 0);
    return 0;
}

static uint32_t timeout_event(uint32_t interval, void *argument)
{
    (void)interval;
    (void)argument;
    SDL_Event event = {.user = {.type = SDL_USEREVENT, .code = -1}};
    assert(SDL_PushEvent(&event) == 0);
    return 0;
}

#if defined(__NAVY__) && !defined(__ISA_NATIVE__)
enum
{
    WORKERS = 3,
    UPDATES = 32
};

static unsigned workers_ready;
static unsigned updates;

static void update_counter(SDL_mutex *gate)
{
    for (unsigned i = 0; i < UPDATES; ++i)
    {
        assert(SDL_mutexP(gate) == 0 && SDL_mutexP(gate) == 0);
        const unsigned before = updates;
        assert(SDL_mutexV(gate) == 0);
        sched_yield();
        updates = before + 1;
        assert(SDL_mutexV(gate) == 0);
    }
}

static void *contend(void *argument)
{
    __atomic_fetch_add(&workers_ready, 1, __ATOMIC_RELEASE);
    update_counter(argument);
    return NULL;
}

static void *lock_independent_mutexes(void *argument)
{
    SDL_mutex **locks = argument;
    assert(SDL_mutexV(locks[0]) == -1);

    /* Every other lock must be usable while the main thread owns the
     * first one. Sharing a backing lock would deadlock here. */
    for (size_t i = 1; i <= NAVY_SYNC_LIMIT; ++i)
        assert(SDL_mutexP(locks[i]) == 0);

    for (size_t i = 1; i <= NAVY_SYNC_LIMIT; ++i)
        assert(SDL_mutexV(locks[i]) == 0);

    return contend(locks[0]);
}

static void test_independent_mutexes(void)
{
    /* As in ONScripter, create the locks before SDL_Init. Keep a recursive
     * acquisition across the transition to the first worker thread. */
    static SDL_mutex *locks[NAVY_SYNC_LIMIT + 1];
    for (size_t i = 0; i <= NAVY_SYNC_LIMIT; ++i)
    {
        locks[i] = SDL_CreateMutex();
        assert(locks[i]);
    }

    assert(SDL_mutexV(locks[0]) == -1);
    assert(SDL_mutexP(locks[0]) == 0 && SDL_mutexP(locks[0]) == 0);

    pthread_t workers[WORKERS];
    assert(pthread_create(&workers[0], NULL, lock_independent_mutexes, locks) == 0);

    for (size_t i = 1; i < WORKERS; ++i)
        assert(pthread_create(&workers[i], NULL, contend, locks[0]) == 0);

    while (__atomic_load_n(&workers_ready, __ATOMIC_ACQUIRE) != WORKERS)
        sched_yield();

    assert(SDL_mutexV(locks[0]) == 0);
    SDL_DestroyMutex(locks[0]);
    assert(strstr(SDL_GetError(), "in use"));
    assert(SDL_mutexV(locks[0]) == 0);
    update_counter(locks[0]);

    for (size_t i = 0; i < WORKERS; ++i)
        assert(pthread_join(workers[i], NULL) == 0);

    assert(updates == (WORKERS + 1) * UPDATES);

    SDL_SetError("idle");
    for (size_t i = 0; i <= NAVY_SYNC_LIMIT; ++i)
        SDL_DestroyMutex(locks[i]);

    assert(!strcmp(SDL_GetError(), "idle"));
}

static void pressure_callback(void *data, uint8_t *stream, int length)
{
    memset(stream, 0, length);
    int *sent = data;
    if (!*sent)
    {
        SDL_Event event = {.user = {.type = SDL_USEREVENT, .code = 29}};
        assert(SDL_PushEvent(&event) == 0);
        *sent = 1;
    }
}

static void test_mutex_exhaustion(void)
{
    /* Fill the pthread table independently of SDL's public mutexes.
     * Keep the first held while the table grows to its Navy limit. */
    static pthread_mutex_t occupied[NAVY_SYNC_LIMIT];
    assert(pthread_mutex_init(&occupied[0], NULL) == 0);
    assert(pthread_mutex_lock(&occupied[0]) == 0);

    for (size_t i = 1; i < NAVY_SYNC_LIMIT; ++i)
        assert(pthread_mutex_init(&occupied[i], NULL) == 0);

    pthread_mutex_t spare;
    assert(pthread_mutex_init(&spare, NULL) == EAGAIN);
    assert(pthread_mutex_unlock(&occupied[0]) == 0);
    test_independent_mutexes();

    const uint32_t flags = SDL_INIT_AUDIO | SDL_INIT_VIDEO | SDL_INIT_TIMER;
    assert(SDL_Init(flags) == -1 && strstr(SDL_GetError(), "mutex"));

    /* With one slot, the second allocation fails. The first must be
     * returned to the pool and a subsequent SDL_Init must be retryable. */
    size_t count = NAVY_SYNC_LIMIT;
    assert(pthread_mutex_destroy(&occupied[--count]) == 0);
    assert(SDL_Init(flags) == -1 && strstr(SDL_GetError(), "mutex"));
    assert(pthread_mutex_init(&spare, NULL) == 0 && pthread_mutex_destroy(&spare) == 0);
    assert(pthread_mutex_destroy(&occupied[--count]) == 0);
    assert(SDL_Init(flags) == 0 && pthread_mutex_init(&spare, NULL) == EAGAIN);

    /* The per-open condition requires one more slot. Once open, neither
     * the audio worker nor a wake-pipe post may require another one. */
    int sent = 0;
    SDL_AudioSpec spec = {.freq = 16000, .format = AUDIO_S16SYS, .channels = 1, .samples = 128, .callback = pressure_callback, .userdata = &sent};
    assert(SDL_OpenAudio(&spec, NULL) == -1 && strstr(SDL_GetError(), "condition"));
    assert(pthread_mutex_destroy(&occupied[--count]) == 0);
    assert(SDL_OpenAudio(&spec, NULL) == 0 && pthread_mutex_init(&spare, NULL) == EAGAIN);
    SDL_TimerID timeout = SDL_AddTimer(10000, timeout_event, NULL);
    assert(timeout != NULL);
    SDL_LockAudio();
    SDL_PauseAudio(0);
    SDL_UnlockAudio();
    SDL_Event event;
    assert(SDL_WaitEvent(&event) == 1 && event.type == SDL_USEREVENT && event.user.code == 29);
    assert(SDL_RemoveTimer(timeout) == 1);
    SDL_CloseAudio();
    assert(sent && pthread_mutex_init(&spare, NULL) == 0 && pthread_mutex_destroy(&spare) == 0);
    SDL_Quit();

    for (size_t i = 0; i < count; ++i)
        assert(pthread_mutex_destroy(&occupied[i]) == 0);
}
#endif

static void *post_event(void *argument)
{
    SDL_mutex *gate = argument;
    assert(SDL_mutexP(gate) == 0);
    assert(SDL_mutexV(gate) == 0);

    /* A worker may post events. Only the thread that initialised video
     * may poll devices or establish a hardware canvas. */
    SDL_Event event = {0};
    assert(SDL_PollEvent(&event) == 0);
    assert(SDL_SetVideoMode(8, 8, 32, SDL_HWSURFACE) == NULL);

    /* Reject the hardware update before modifying even the local palette.
     * A worker can still update a software surface it owns. */
    SDL_Color colours[256] = {0}, replacement = {.val = 0x12345678};
    SDL_Palette palette = {.ncolors = 1, .colors = colours};
    SDL_PixelFormat format = {.palette = &palette};
    SDL_Surface surface = {.flags = SDL_HWSURFACE, .format = &format};
    SDL_SetPalette(&surface, 0, &replacement, 0, 1);
    assert(!colours[0].val && palette.ncolors == 1);
    surface.flags = 0;
    SDL_SetPalette(&surface, 0, &replacement, 0, 1);
    assert(colours[0].val == replacement.val && palette.ncolors == 256);

    SDL_SetError("worker");
    event.user.type = SDL_USEREVENT;
    event.user.code = 42;
    assert(SDL_PushEvent(&event) == 0);
    return NULL;
}

static void test_events(void)
{
    SDL_mutex *gate = SDL_CreateMutex();
    assert(gate != NULL);
    assert(SDL_mutexP(gate) == 0 && SDL_mutexP(gate) == 0 && SDL_mutexV(gate) == 0);
    SDL_SetError("main");
    pthread_t worker;
    assert(pthread_create(&worker, NULL, post_event, gate) == 0);
    assert(SDL_AddTimer(5, unlock_worker, gate) != NULL);
    SDL_TimerID timeout = SDL_AddTimer(10000, timeout_event, NULL);
    assert(timeout != NULL);
    SDL_Event event;
    assert(SDL_WaitEvent(&event) == 1);
    assert(event.type == SDL_USEREVENT && event.user.code == 42);
    assert(SDL_RemoveTimer(timeout) == 1 && SDL_PollEvent(&event) == 0);
    assert(pthread_join(worker, NULL) == 0);
    assert(!strcmp(SDL_GetError(), "main"));
    SDL_DestroyMutex(gate);
}

static void fill_silence(void *data, uint8_t *stream, int length)
{
    (void)data;
    assert(!pthread_equal(gui, pthread_self()));
    assert(length > 0 && !(length % 2));
    memset(stream, 0, length);
    assert(pthread_mutex_lock(&observed) == 0);
    assert(!locked);

    /* Joining the current worker must fail without stopping playback. */
    if (callbacks == 0)
    {
        assert(SDL_ShutdownAudio() < 0);
        assert(strstr(SDL_GetError(), "audio lock") != NULL);
    }

    ++callbacks;
    assert(pthread_cond_signal(&progress) == 0);
    assert(pthread_mutex_unlock(&observed) == 0);
}

static void *cancel_during_push(void *argument)
{
    (void)argument;
    SDL_Event event = {.user = {.type = SDL_USEREVENT, .code = 19}};
    assert(pthread_cancel(pthread_self()) == 0);
    assert(SDL_PushEvent(&event) == 0);
    pthread_testcancel();
    return NULL;
}

static void *cancel_during_close(void *argument)
{
    (void)argument;
    assert(pthread_cancel(pthread_self()) == 0);
    SDL_CloseAudio();
    pthread_testcancel();
    return NULL;
}

static void run_cancelled(void *(*operation)(void *))
{
    pthread_t worker;
    void *result;
    assert(pthread_create(&worker, NULL, operation, NULL) == 0);
    assert(pthread_join(worker, &result) == 0 && result == PTHREAD_CANCELED);
}

static void test_cancellation(void)
{
    /* A fresh queue forces the first post to write to the wake pipe. The
     * token and event must both be committed before cancellation can run. */
    run_cancelled(cancel_during_push);
    SDL_Event event;
    assert(SDL_PollEvent(&event) == 1 && event.type == SDL_USEREVENT && event.user.code == 19);

    /* A cancelled join must not leave the device permanently closing. */
    SDL_AudioSpec spec = {.freq = 16000, .format = AUDIO_S16SYS, .channels = 1, .samples = 128, .callback = fill_silence};
    assert(SDL_OpenAudio(&spec, NULL) == 0);
    run_cancelled(cancel_during_close);
    assert(SDL_OpenAudio(&spec, NULL) == 0);
    SDL_CloseAudio();
}

static void test_audio(int quit_with_audio_open)
{
    SDL_AudioSpec spec = {.freq = 16000, .format = AUDIO_S16SYS, .channels = 1, .samples = 128, .callback = fill_silence};
    assert(SDL_OpenAudio(&spec, NULL) == 0);
    SDL_SetAudioQueueTarget(1);
    SDL_LockAudio();
    SDL_LockAudio();
    locked = 1;
    /* Closing while the caller holds the callback lock would deadlock.
     * Reject that call without partially shutting down the event queue. */
    SDL_Quit();
    assert(strstr(SDL_GetError(), "audio lock") != NULL);
    SDL_Event event = {.user = {.type = SDL_USEREVENT, .code = 7}};
    assert(SDL_PushEvent(&event) == 0);
    assert(SDL_PollEvent(&event) == 1 && event.user.code == 7);
    SDL_PauseAudio(0);
    SDL_UnlockAudio();
    SDL_Delay(10);
    assert(callbacks == 0);
    locked = 0;
    SDL_UnlockAudio();

    /* More callbacks than one refill can supply prove continued playback
     * while the GUI thread is asleep without pumping input or drawing. */
    struct timespec deadline;
    assert(clock_gettime(CLOCK_REALTIME, &deadline) == 0);
    deadline.tv_sec += 10;
    assert(pthread_mutex_lock(&observed) == 0);
    while (callbacks < 12)
        assert(pthread_cond_timedwait(&progress, &observed, &deadline) == 0);

    assert(pthread_mutex_unlock(&observed) == 0);
    if (quit_with_audio_open)
        SDL_Quit();
    else
        SDL_CloseAudio();

    const unsigned stopped = callbacks;
    SDL_Delay(20);
    assert(callbacks == stopped);
    callbacks = 0;

    if (!quit_with_audio_open)
        SDL_Quit();
}

int main(void)
{
    gui = pthread_self();
#if defined(__NAVY__) && !defined(__ISA_NATIVE__)
    test_mutex_exhaustion();
#endif

    for (int cycle = 0; cycle < 3; ++cycle)
    {
        assert(SDL_Init(SDL_INIT_AUDIO | SDL_INIT_VIDEO | SDL_INIT_TIMER) == 0);
        test_cancellation();
        test_events();
        test_audio(cycle == 1);
    }

    puts("MINISDL_THREAD_TEST: PASS");
    return 0;
}
