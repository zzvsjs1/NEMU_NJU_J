#ifndef NMIDI_BROWSER_H
#define NMIDI_BROWSER_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define MIDI_PATH_MAX 512

    typedef struct
    {
        char *name;
        bool directory;
    } MidiEntry;

    typedef struct
    {
        char path[MIDI_PATH_MAX];
        MidiEntry *entries;
        int count;
    } MidiDirectory;

    /* Zero-initialise before first use. A failed refresh leaves the current listing intact. */
    bool midi_directory_read(MidiDirectory *dir, const char *absolute_path);
    void midi_directory_free(MidiDirectory *dir);

    /* Join an absolute directory and a relative name, resolving . and .. within the
     * Navy root. The output buffer needs MIDI_PATH_MAX bytes and may alias either input. */
    bool midi_path(char *out, const char *dir, const char *name);
    bool midi_filename(const char *name);

#ifdef __cplusplus
}
#endif

#endif
