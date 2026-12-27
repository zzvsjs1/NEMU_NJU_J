#define _POSIX_C_SOURCE 200809L
#include "../browser.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void test_paths(void)
{
    char path[MIDI_PATH_MAX];
    assert(midi_path(path, "/", "../../share//./music/"));
    assert(strcmp(path, "/share/music") == 0);
    assert(midi_path(path, path, "..") && strcmp(path, "/share") == 0);
    assert(midi_path(path, path, "../..") && strcmp(path, "/") == 0);

    assert(midi_path(path, "/", "Two words.MiD") && strcmp(path, "/Two words.MiD") == 0);
    assert(midi_path(path, "/音楽/夜空", "../乐曲/テスト.mid") && !strcmp(path, "/音楽/乐曲/テスト.mid"));

    assert(!midi_path(path, "relative", "") && errno == EINVAL);
    assert(!midi_path(path, "/", "/absolute") && errno == EINVAL);

    char name[MIDI_PATH_MAX];
    memset(name, 'a', sizeof(name));
    size_t length = MIDI_PATH_MAX - 2;

#ifdef __ISA_NATIVE__
    length -= strlen(getenv("NAVY_HOME")) + strlen("/fsimg");
#endif

    name[length] = '\0';
    assert(midi_path(path, "/", name) && strlen(path) == length + 1);

    name[length] = 'a';
    name[length + 1] = '\0';
    assert(!midi_path(path, "/", name) && errno == ENAMETOOLONG);
}

static void test_directory(const char *root)
{
    assert(mkdir("music", 0700) == 0 && chdir("music") == 0);
    assert(mkdir("!first", 0700) == 0 && mkdir("Z.mid", 0700) == 0);
    assert(mkfifo("pipe.mid", 0600) == 0);

    const char *files[] = {"Beta.Mid", "a song.mIdI", "backup.mid.bak", "noextension", "x.ogg", "c 空と海.MID", "d 乐曲.midi"};

    for (size_t i = 0; i < sizeof(files) / sizeof(*files); ++i)
    {
        FILE *file = fopen(files[i], "wb");
        assert(file && fclose(file) == 0);
    }

    MidiDirectory dir = {0};
    char path[MIDI_PATH_MAX];
    assert(midi_path(path, root, "music") && midi_directory_read(&dir, path));

    const char *names[] = {"..", "!first", "Z.mid", "a song.mIdI", "Beta.Mid", "c 空と海.MID", "d 乐曲.midi"};
    assert(dir.count == 7 && strcmp(dir.path, path) == 0);

    for (int i = 0; i < dir.count; ++i)
    {
        assert(strcmp(dir.entries[i].name, names[i]) == 0);
        assert(dir.entries[i].directory == (i < 3));
    }

    assert(midi_path(path, dir.path, "missing"));
    assert(!midi_directory_read(&dir, path) && errno == ENOENT);
    assert(dir.count == 7 && strcmp(dir.entries[3].name, "a song.mIdI") == 0);

    assert(midi_directory_read(&dir, dir.path));
    assert(midi_path(path, dir.path, "..") && midi_directory_read(&dir, path));

#ifdef __ISA_NATIVE__
    assert(dir.count == 1 && strcmp(dir.entries[0].name, "music") == 0);
#else
    assert(dir.count == 2 && strcmp(dir.entries[1].name, "music") == 0);
#endif

    midi_directory_free(&dir);
    assert(dir.entries == NULL && dir.count == 0 && dir.path[0] == '\0');

    for (size_t i = 0; i < sizeof(files) / sizeof(*files); ++i)
    {
        assert(unlink(files[i]) == 0);
    }

    assert(unlink("pipe.mid") == 0 && rmdir("!first") == 0 && rmdir("Z.mid") == 0);
    assert(chdir("..") == 0 && rmdir("music") == 0);
}

int main(void)
{
    char home[] = "/tmp/nmidi-browser-XXXXXX";
    assert(mkdtemp(home) && chdir(home) == 0);
    const char *root = home;

#ifdef __ISA_NATIVE__
    assert(setenv("NAVY_HOME", home, 1) == 0);
    assert(mkdir("fsimg", 0700) == 0 && chdir("fsimg") == 0);
    root = "/";
#endif

    test_paths();
    test_directory(root);

#ifdef __ISA_NATIVE__
    assert(chdir("..") == 0 && rmdir("fsimg") == 0);
#endif

    assert(chdir("..") == 0 && rmdir(home) == 0);
    puts("nmidi browser: PASS");
    return 0;
}
