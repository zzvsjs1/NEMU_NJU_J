/* Exercise the Doom module contract with a deterministic, ROM-free PCM sink. */
#include "i_sound.h"
#include <SDL_mixer.h>
#include <assert.h>
#include <string.h>

static void (*hook)(void *, Uint8 *, int);
static int device_open, device_closes, synth_open, events;
static unsigned queue_blocks;
int snd_samplerate = 44100;

int Mix_QuerySpec(int *rate, Uint16 *format, int *channels)
{
    if (rate)
        *rate = snd_samplerate;

    if (format)
        *format = AUDIO_S16SYS;

    if (channels)
        *channels = 2;

    return device_open;
}

int Mix_OpenAudio(int rate, Uint16 format, int channels, int chunk)
{
    assert(rate == snd_samplerate && format == AUDIO_S16SYS && channels == 2 && chunk > 0);

    device_open = 1;

    return 0;
}

void Mix_CloseAudio(void)
{
    device_open = 0;
    device_closes++;
}

char *Mix_GetError(void)
{
    return "mock";
}

void Mix_HookMusic(void (*cb)(void *, Uint8 *, int), void *userdata)
{
    (void)userdata;
    hook = cb;
}

void SDL_LockAudio(void)
{
}

void SDL_UnlockAudio(void)
{
}

void SDL_SetAudioQueueTarget(unsigned callbacks)
{
    assert(device_open);

    queue_blocks = callbacks;
}

int navy_sc55_open(int rate)
{
    assert(rate == snd_samplerate);

    synth_open = 1;

    return 1;
}

void navy_sc55_close(void)
{
    synth_open = 0;
}

void navy_sc55_midi(const unsigned char *data, int len)
{
    if (len == 3 && data[0] == 0x90)
        events++;
}

void navy_sc55_render(short *stereo, int frames)
{
    assert(synth_open);

    for (int i = 0; i < 2 * frames; ++i)
        stereo[i] = 1270;
}

int main(void)
{
    /* One note with an exact one-tick duration at the MUS clock (140 Hz). */
    static unsigned char mus[] = {'M', 'U', 'S', 26, 4, 0, 16, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0x90, 60, 1, 0x60};
    short samples[400 * 2] = {0};
    music_module_t *m = &DG_music_module;

    assert(m->Init() && device_open && synth_open && hook && queue_blocks == 16);

    void *song = m->RegisterSong(mus, sizeof(mus));
    assert(song);

    m->PlaySong(song, 1);
    m->SetMusicVolume(64);
    hook(NULL, (Uint8 *)samples, sizeof(samples));

    assert(m->MusicIsPlaying() && events == 2 && samples[0] == 640);

    m->PauseMusic();
    memset(samples, 0, sizeof(samples));
    hook(NULL, (Uint8 *)samples, sizeof(samples));

    assert(!samples[0] && events == 2);

    m->ResumeMusic();
    m->StopSong();
    assert(!m->MusicIsPlaying());

    m->UnRegisterSong(song);
    m->Shutdown();
    assert(!synth_open && !hook && device_closes == 1 && queue_blocks == 0);

    device_open = 1; /* Already opened by the SFX module. */
    assert(m->Init() && queue_blocks == 16);

    m->Shutdown();
    assert(device_open && device_closes == 1 && queue_blocks == 0);
}
