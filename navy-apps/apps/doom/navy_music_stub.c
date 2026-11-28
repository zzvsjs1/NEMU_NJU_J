#include "i_sound.h"
#include <stdio.h>

/* The portable SFX-only build still needs the complete Doom module vtable. */
static boolean init(void)
{
    fprintf(stderr, "Doom: music disabled in this build (prepare SC-55 and rebuild for riscv64)\n");

    return false;
}

static void noop(void)
{
}

static void volume(int level)
{
    (void)level;
}

static void *register_song(void *data, int len)
{
    (void)data;
    (void)len;

    return NULL;
}

static void unregister_song(void *song)
{
    (void)song;
}

static void play(void *song, boolean looping)
{
    (void)song;
    (void)looping;
}

static boolean playing(void)
{
    return false;
}

music_module_t DG_music_module = {NULL, 0, init, noop, volume, noop, noop, register_song, unregister_song, play, noop, playing, NULL};
