#include "../session.h"
#include "wav_fixture.h"
#include "flac_fixture.h"
#include <SDL.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Leave device acquisition to the transport test. All file reads, navigation,
 * track changes and key handling here use the actual application code. */
extern "C" const char *__wrap_player_play(Player *)
{
    return "Device offline";
}

static bool flat_image;
extern "C" DIR *__real_opendir(const char *);

extern "C" DIR *__wrap_opendir(const char *path)
{
    if (!flat_image)
    {
        return __real_opendir(path);
    }

    errno = ENOSYS;
    return nullptr;
}

static void save_file(const char *name, bool valid)
{
    const unsigned char file[] = {
        'M', 'T',  'h',  'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96, // Format 0, one track at 96 PPQN
        'M', 'T',  'r',  'k', 0, 0, 0, 4,                    // Track header
        96,  0xff, 0x2f, 0                                   // End of track after one beat
    };

    FILE *fp = fopen(name, "wb");
    assert(fp);

    if (valid)
    {
        assert(fwrite(file, 1, sizeof(file), fp) == sizeof(file));
    }

    assert(!fclose(fp));
}

static void check_model_switch_during_release(const char *dir)
{
    Session s;
    s.start(dir);
    s.key(SDLK_RETURN, 3);
    assert(!strcmp(s.title(), "A.MID"));

    auto release = [&]()
    {
        s.player.state = PLAYING;
        s.player.position = s.player.duration;
        s.player.tail = 512;
    };

    release();
    unsigned revision = s.revision;
    assert(s.key(SDLK_1, 3) && s.player.state == PLAYING && s.revision == revision);
    assert(s.key(SDLK_D, 3) && s.player.model == SYNTH_MODEL_SC88PRO && !strcmp(s.title(), "B.mid"));
    assert(!s.pump() && s.revision == revision + 1);

    /* Ordered playback stops at the last file. A later device change
     * must not restart an already finished playlist, even in loop mode. */
    release();
    assert(s.key(SDLK_3, 3) && s.player.state == FINISHED && !s.error);
    s.mode = REPEAT_ALL;
    assert(s.key(SDLK_1, 3) && s.player.state == FINISHED && !strcmp(s.title(), "B.mid"));

    release();
    assert(s.key(SDLK_3, 3) && !strcmp(s.title(), "A.MID") && s.player.duration == 2205000);
    s.mode = REPEAT_ONE;
    release();
    /* Replaying the same file reaches the offline device without a reload. */
    revision = s.revision;
    assert(s.key(SDLK_D, 3) && s.error && s.revision == revision && !strcmp(s.title(), "A.MID"));
}

int main()
{
    char dir[] = "/tmp/NavyMusicPlayer-session-XXXXXX";
    assert(mkdtemp(dir) && !chdir(dir) && !mkdir("set", 0700));

    save_file("A.MID", true);
    save_file("B.mid", true);
    save_file("set/Broken.mid", false);
    check_model_switch_during_release(dir);

    Session s;
    s.start(dir);
    assert(!s.error && s.files.count == 4 && s.selected == 2);
    assert(s.player.volume == 100);
    assert(s.key(SDLK_M, 3) && !s.player.volume);
    assert(s.key(SDLK_M, 3) && s.player.volume == 100);
    assert(s.key(SDLK_MINUS, 3) && s.player.volume == 95);

    /* A model can be chosen before the first song. Switching a paused
     * score between 32 kHz and 44.1 kHz must keep its musical position. */
    assert(s.player.model == SYNTH_MODEL_SC55);
    assert(s.key(SDLK_D, 3) && !s.error && s.player.model == SYNTH_MODEL_SC88PRO);
    s.key(SDLK_RETURN, 3);
    assert(!strcmp(s.title(), "A.MID") && s.player.duration == MIDI_SECOND / 2);
    assert(s.player.model == SYNTH_MODEL_SC88PRO && !player_seek(&s.player, MIDI_SECOND / 4));
    assert(s.key(SDLK_D, 3) && !s.error && s.player.model == SYNTH_MODEL_SD90);
    assert(s.player.duration == 2205000 && s.player.position == 1102500 && s.player.state == PAUSED);
    assert(s.player.volume == 95);
    assert(s.key(SDLK_M, 3) && !s.player.volume);
    assert(s.key(SDLK_M, 3) && s.player.volume == 95);
    assert(s.key(SDLK_B, 3) && s.player.position == 1102500 && s.player.state == PAUSED);
    assert(s.key(SDLK_D, 3) && !s.error && s.player.model == SYNTH_MODEL_SC55);
    assert(s.player.duration == MIDI_SECOND / 2 && s.player.position == MIDI_SECOND / 4 && s.player.state == PAUSED);

    s.key(SDLK_N, 3);
    assert(!strcmp(s.title(), "B.mid") && s.selected == 3);

    s.key(SDLK_N, 3);
    assert(!strcmp(s.title(), "A.MID"));

    s.key(SDLK_UP, 3);
    s.key(SDLK_RETURN, 3);
    assert(s.files.count == 2 && s.selected == 1);

    s.key(SDLK_RETURN, 3);
    assert(s.error && !strcmp(s.title(), "A.MID"));

    s.key(SDLK_P, 3);
    assert(!strcmp(s.title(), "B.mid") && s.files.count == 2);

    s.key(SDLK_BACKSPACE, 3);
    assert(!mkdir("extra", 0700));
    s.key(SDLK_F6, 3);
    assert(s.files.count == 5 && s.selected == 2);

    assert(!rmdir("extra"));
    s.key(SDLK_F6, 3);
    assert(!strcmp(s.files.path, dir) && s.selected == 1);

    s.advance(1, true);
    assert(!strcmp(s.title(), "B.mid"));

    s.key(SDLK_R, 3);
    s.advance(1, true);
    assert(!strcmp(s.title(), "B.mid"));

    s.key(SDLK_R, 3);
    s.advance(1, true);
    assert(!strcmp(s.title(), "A.MID"));

    for (int i = 0; i < 40; ++i)
    {
        s.key(SDLK_EQUALS, 3);
        s.key(SDLK_LEFTBRACKET, 3);
    }

    assert(s.player.volume == 100 && s.player.speed == 50);

    s.key(SDLK_M, 3);
    assert(!s.player.volume);

    s.key(SDLK_M, 3);
    s.key(SDLK_0, 3);
    assert(s.player.volume == 100 && s.player.speed == 100);

    assert(s.key(SDLK_H, 3) && s.help);
    assert(s.key(SDLK_ESCAPE, 3) && !s.help);
    assert(!s.key(SDLK_ESCAPE, 3));

    /* Native directories can contain both spellings. An explicit argument
     * must choose the exact file even when another name sorts first. */
    save_file("a.mid", true);
    char filename[MUSIC_PATH_MAX];
    assert(music_path(filename, dir, "a.mid"));

    Session direct;
    direct.start(filename);
    assert(direct.player.score && !strcmp(direct.title(), "a.mid"));

    flat_image = true;
    Session flat;
    flat.start(filename);
    assert(flat.player.score && !strcmp(flat.title(), "a.mid") && !flat.files.count);
    flat_image = false;

    save_wav("C.WaV");
    save_flac("D.FLAC");
    assert(music_path(filename, dir, "C.WaV"));
    Session mixed;
    mixed.start(filename);
    assert(!strcmp(mixed.title(), "C.WaV") && mixed.player.duration);
    mixed.key(SDLK_UP, 3);
    mixed.player.state = PLAYING;
    PcmStream *stream = mixed.player.pcm;
    uint64_t duration = mixed.player.duration;
    assert(mixed.key(SDLK_3, 3) && mixed.player.model == SYNTH_MODEL_SD90 && !mixed.error);
    assert(mixed.player.pcm == stream && mixed.player.duration == duration && mixed.player.state == PLAYING);
    mixed.key(SDLK_SPACE, 3);
    assert(mixed.player.state == PAUSED && !strcmp(mixed.title(), "C.WaV"));
    mixed.key(SDLK_P, 3);
    assert(!strcmp(mixed.title(), "B.mid") && mixed.player.score);
    assert(mixed.player.model == SYNTH_MODEL_SD90 && mixed.player.duration == 2205000);
    mixed.advance(1, true);
    assert(!strcmp(mixed.title(), "C.WaV") && !mixed.player.score);
    mixed.advance(1, true);
    assert(!strcmp(mixed.title(), "D.FLAC") && !mixed.player.score && mixed.player.duration == 310100);
    mixed.key(SDLK_N, 3);
    assert(!strcmp(mixed.title(), "A.MID") && mixed.player.score);
    assert(!unlink("D.FLAC") && !unlink("C.WaV"));

    assert(!unlink("a.mid"));
    assert(!unlink("set/Broken.mid") && !rmdir("set") && !unlink("A.MID") && !unlink("B.mid"));
    assert(!chdir("..") && !rmdir(dir));
    puts("MIDI/WAV/FLAC folder playback, navigation and shortcuts passed");
}
