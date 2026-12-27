#ifndef NAVY_MUSIC_PLAYER_BROWSER_H
#define NAVY_MUSIC_PLAYER_BROWSER_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define MUSIC_PATH_MAX 512

    typedef struct
    {
        char *name;
        bool directory;
    } MusicEntry;

    typedef struct
    {
        char path[MUSIC_PATH_MAX];
        MusicEntry *entries;
        int count;
    } MusicDirectory;

    /* Zero-initialise before first use. A failed refresh leaves the current listing intact. */
    bool music_directory_read(MusicDirectory *dir, const char *absolute_path);
    void music_directory_free(MusicDirectory *dir);

    /* Join an absolute directory and a relative name, resolving . and .. within the
     * Navy root. The output buffer needs MUSIC_PATH_MAX bytes and may alias either input. */
    bool music_path(char *out, const char *dir, const char *name);

    typedef enum
    {
        MUSIC_UNKNOWN,
        MUSIC_MIDI,
        MUSIC_WAV,
        MUSIC_FLAC
    } MusicFormat;

    MusicFormat music_format(const char *name);

#ifdef __cplusplus
}
#endif

#endif
