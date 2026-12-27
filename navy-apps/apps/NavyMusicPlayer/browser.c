#define _POSIX_C_SOURCE 200809L
#include "browser.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

MusicFormat music_format(const char *name)
{
    const char *ext = strrchr(name, '.');

    if (!ext)
    {
        return MUSIC_UNKNOWN;
    }

    if (!strcasecmp(ext, ".mid") || !strcasecmp(ext, ".midi"))
    {
        return MUSIC_MIDI;
    }

    if (!strcasecmp(ext, ".wav"))
    {
        return MUSIC_WAV;
    }

    return !strcasecmp(ext, ".flac") ? MUSIC_FLAC : MUSIC_UNKNOWN;
}

#ifdef __ISA_NATIVE__
/* Native libos redirects open/fopen through a 512-byte path buffer, but
 * opendir uses the host namespace. Check that the prefix fits for both. */
static bool native_path(char *out, const char *path)
{
    const char *home = getenv("NAVY_HOME");

    if (!home || !*home)
    {
        errno = EINVAL;
        return false;
    }

    int length = snprintf(out, out ? MUSIC_PATH_MAX : 0, "%s/fsimg%s", home, path);

    if (length >= MUSIC_PATH_MAX)
    {
        errno = ENAMETOOLONG;
        return false;
    }

    return length >= 0;
}
#endif

bool music_path(char *out, const char *dir, const char *name)
{
    if (!out || !dir || dir[0] != '/' || !name || name[0] == '/')
    {
        errno = EINVAL;
        return false;
    }

    /* Resolve components before adding the native fsimg prefix. A parent
     * at the guest root stays there. Building separately also lets callers
     * pass their current path as both dir and out, even if the join fails. */
    char path[MUSIC_PATH_MAX] = "/";
    size_t used = 1;
    const char *parts[] = {dir, name};

    for (int i = 0; i < 2; ++i)
    {
        const char *p = parts[i];

        while (*p)
        {
            p += strspn(p, "/");
            size_t n = strcspn(p, "/");
            const char *component = p;
            p += n;

            if (!n || (n == 1 && component[0] == '.'))
            {
                continue;
            }

            if (n == 2 && memcmp(component, "..", 2) == 0)
            {
                while (used > 1 && path[used - 1] != '/')
                {
                    --used;
                }

                if (used > 1)
                {
                    --used;
                }

                continue;
            }

            if (used > 1)
            {
                path[used++] = '/';
            }

            if (n >= sizeof(path) - used)
            {
                errno = ENAMETOOLONG;
                return false;
            }

            memcpy(path + used, component, n);
            used += n;
        }
    }

    path[used] = '\0';

#ifdef __ISA_NATIVE__
    if (!native_path(NULL, path))
    {
        return false;
    }
#endif

    memcpy(out, path, used + 1);
    return true;
}

void music_directory_free(MusicDirectory *dir)
{
    for (int i = 0; i < dir->count; ++i)
    {
        free(dir->entries[i].name);
    }

    free(dir->entries);
    *dir = (MusicDirectory){0};
}

static bool add_entry(MusicDirectory *dir, size_t *capacity, const char *name, bool directory)
{
    if ((size_t)dir->count == *capacity)
    {
        size_t count = *capacity ? *capacity * 2 : 16;

        if (count > INT_MAX || count > SIZE_MAX / sizeof(MusicEntry))
        {
            errno = ENOMEM;
            return false;
        }

        MusicEntry *entries = realloc(dir->entries, count * sizeof(*entries));

        if (!entries)
        {
            return false;
        }

        dir->entries = entries;
        *capacity = count;
    }

    char *copy = strdup(name);

    if (!copy)
    {
        return false;
    }

    dir->entries[dir->count++] = (MusicEntry){copy, directory};
    return true;
}

static int compare_entries(const void *lhs, const void *rhs)
{
    const MusicEntry *a = lhs, *b = rhs;

    if (a->directory != b->directory)
    {
        return a->directory ? -1 : 1;
    }

    int order = strcasecmp(a->name, b->name);
    return order ? order : strcmp(a->name, b->name);
}

static bool read_entries(MusicDirectory *dir, DIR *stream)
{
    size_t capacity = 0;

    if (strcmp(dir->path, "/") && !add_entry(dir, &capacity, "..", true))
    {
        return false;
    }

    for (;;)
    {
        errno = 0;
        struct dirent *entry = readdir(stream);

        if (!entry)
        {
            return errno == 0;
        }

        const char *name = entry->d_name;

        if (!strcmp(name, ".") || !strcmp(name, ".."))
        {
            continue;
        }

        /* The legacy guest dirent lacks d_type. Check the actual file type
         * even when the name of a directory happens to end in .mid. */
        struct stat info;

#ifdef __ISA_NATIVE__
        int result = fstatat(dirfd(stream), name, &info, AT_SYMLINK_NOFOLLOW);
#else
        char path[MUSIC_PATH_MAX];

        if (!music_path(path, dir->path, name))
        {
            return false;
        }

        int result = stat(path, &info);
#endif

        if (result < 0)
        {
            if (errno == ENOENT)
            {
                continue; // Removed since readdir.
            }

            return false;
        }

        bool directory = S_ISDIR(info.st_mode);

        if (!directory && (!S_ISREG(info.st_mode) || !music_format(name)))
        {
            continue;
        }

        if (!add_entry(dir, &capacity, name, directory))
        {
            return false;
        }
    }
}

bool music_directory_read(MusicDirectory *dir, const char *absolute_path)
{
    /* Build the replacement in isolation. A failed refresh must leave the
     * current listing and its owned filenames available to the view. */
    MusicDirectory next = {0};

    if (!music_path(next.path, absolute_path, ""))
    {
        return false;
    }

#ifdef __ISA_NATIVE__
    char path[MUSIC_PATH_MAX];

    if (!native_path(path, next.path))
    {
        return false;
    }

    DIR *stream = opendir(path);
#else
    DIR *stream = opendir(next.path);
#endif

    if (!stream)
    {
        return false;
    }

    bool ok = read_entries(&next, stream);
    int error = errno;

    if (closedir(stream) < 0 && ok)
    {
        ok = false;
        error = errno;
    }

    if (!ok)
    {
        music_directory_free(&next);
        errno = error;
        return false;
    }

    /* Keep the synthetic parent above every real directory, including dotfiles. */
    int first = strcmp(next.path, "/") != 0;

    if (next.count - first > 1)
    {
        qsort(next.entries + first, next.count - first, sizeof(MusicEntry), compare_entries);
    }

    music_directory_free(dir);
    *dir = next;
    return true;
}
