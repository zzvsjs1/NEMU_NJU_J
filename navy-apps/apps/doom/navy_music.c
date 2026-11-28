#include <SDL_mixer.h>
#include <stdio.h>

#include "i_sound.h"
#include "navy_score.h"
#include "sc55/navy_sc55.h"

static NavyScore *playing;
static int output_rate, volume = 127;
static boolean ready, owns_device, paused, repeat;
static int release_frames;

static void begin_score(NavyScore *score)
{
    /* A new score may assume the GM power-on patches, controllers and drum kit. */
    static const unsigned char gm_on[] = {0xf0, 0x7e, 0x7f, 0x09, 0x01, 0xf7};

    navy_sc55_midi(gm_on, sizeof(gm_on));
    navy_score_rewind(score);
}

static void release_notes(void)
{
    for (int ch = 0; ch < 16; ++ch)
    {
        unsigned char cc[] = {(unsigned char)(0xb0 + ch), 64, 0};
        navy_sc55_midi(cc, 3); /* Release sustain before the held keys. */

        cc[1] = 123;
        navy_sc55_midi(cc, 3);
    }
}

static void mix_music(void *userdata, Uint8 *stream, int length)
{
    (void)userdata;

    if (!playing || paused)
        return;

    short *pcm = (short *)stream;
    const int frames = length / (2 * (int)sizeof(*pcm));
    int written = 0;
    boolean just_rewound = false;

    while (playing && written < frames)
    {
        int remaining = frames - written;

        if (release_frames > 0)
        {
            int n = remaining < release_frames ? remaining : release_frames;
            navy_sc55_render(pcm + 2 * written, n);
            release_frames -= n;
            written += n;

            if (!release_frames)
                playing = NULL;

            break;
        }

        int n = navy_score_render(playing, output_rate, pcm + 2 * written, remaining, navy_sc55_midi, navy_sc55_render);
        written += n;

        if (n == remaining)
            break;

        if (repeat && (n > 0 || !just_rewound))
        {
            begin_score(playing);
            just_rewound = true;
        }
        else
        {
            /* Let the SC-55 envelopes and reverb decay at a non-looping end.
             * Also terminates a loop whose entire score occupies zero frames. */
            release_notes();
            release_frames = output_rate;
        }
    }

    if (volume != 127)
        for (int i = 0; i < written * 2; ++i)
            pcm[i] = (short)((int)pcm[i] * volume / 127);
}

static boolean init_music(void)
{
    if (ready)
        return true;

    /* With -nosfx, the music module owns the one shared PCM device. */
    if (!Mix_QuerySpec(NULL, NULL, NULL))
    {
        if (Mix_OpenAudio(snd_samplerate, AUDIO_S16SYS, 2, 1024) < 0)
        {
            fprintf(stderr, "Doom music: %s\n", Mix_GetError());
            return false;
        }

        owns_device = true;
    }

    Uint16 format;
    int channels;
    Mix_QuerySpec(&output_rate, &format, &channels);

    if (format != AUDIO_S16SYS || channels != 2)
        fprintf(stderr, "Doom music requires stereo signed 16-bit PCM\n");
    else if (navy_sc55_open(output_rate))
    {
        /* Build the reserve before a dense passage. Sixteen 1024-frame blocks
         * cover about 372 ms at 44.1 kHz, within the NEMU device capacity. */
        SDL_SetAudioQueueTarget(16);
        ready = true;
        Mix_HookMusic(mix_music, NULL);

        return true;
    }

    if (owns_device)
        Mix_CloseAudio();

    owns_device = false;

    return false;
}

static void stop(void)
{
    SDL_LockAudio();
    playing = NULL;
    release_frames = 0;
    paused = false;
    SDL_UnlockAudio();
}

static void shutdown_music(void)
{
    if (!ready)
        return;

    SDL_SetAudioQueueTarget(0);
    Mix_HookMusic(NULL, NULL);
    stop();
    navy_sc55_close();

    if (owns_device)
        Mix_CloseAudio();

    owns_device = ready = false;
}

static void set_volume(int level)
{
    SDL_LockAudio();
    volume = level < 0 ? 0 : (level > 127 ? 127 : level);
    SDL_UnlockAudio();
}

static void pause_music(void)
{
    SDL_LockAudio();
    paused = true;
    SDL_UnlockAudio();
}

static void resume_music(void)
{
    SDL_LockAudio();
    paused = false;
    SDL_UnlockAudio();
}

static void *register_song(void *data, int len)
{
    if (!ready)
        return NULL;

    NavyScore *score = navy_score_load(data, len);

    if (!score)
        fprintf(stderr, "Doom music: invalid or unsupported MUS/MIDI score (%d bytes)\n", len);

    return score;
}

static void unregister_song(void *handle)
{
    SDL_LockAudio();

    if (playing == handle)
        playing = NULL;

    SDL_UnlockAudio();

    navy_score_free(handle);
}

static void play(void *handle, boolean looping)
{
    if (!ready || !handle)
        return;

    SDL_LockAudio();
    playing = handle;
    begin_score(playing);
    repeat = looping;
    paused = false;
    release_frames = 0;
    SDL_UnlockAudio();
}

static boolean is_playing(void)
{
    return playing != NULL;
}

static snddevice_t devices[] = {SNDDEVICE_SB, SNDDEVICE_GENMIDI, SNDDEVICE_SOUNDCANVAS};
music_module_t DG_music_module = {devices,       arrlen(devices), init_music, shutdown_music, set_volume, pause_music, resume_music,
                                  register_song, unregister_song, play,       stop,           is_playing, NULL};
