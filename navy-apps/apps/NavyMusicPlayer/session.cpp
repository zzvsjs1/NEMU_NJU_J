#include "session.h"
#include <SDL.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

Session::Session()
{
    player_init(&player);
    unmuted = player.volume;
}

Session::~Session()
{
    player_destroy(&player);
    music_directory_free(&files);
}

const char *Session::title() const
{
    return song[0] ? strrchr(song, '/') + 1 : "";
}

bool Session::browsing_song_folder() const
{
    if (!song[0])
    {
        return false;
    }

    size_t length = strrchr(song, '/') - song;

    if (!length)
    {
        length = 1;
    }

    return strlen(files.path) == length && !strncmp(files.path, song, length);
}

static int first_file(const MusicDirectory &list)
{
    int index = 0;

    while (index < list.count && list.entries[index].directory)
    {
        ++index;
    }

    return index;
}

void Session::browse(const char *path, const char *highlight)
{
    /* The highlight can refer to the listing about to be replaced. */
    char name[MUSIC_PATH_MAX] = {};

    if (highlight)
    {
        snprintf(name, sizeof(name), "%s", highlight);
    }

    if (!music_directory_read(&files, path))
    {
        error = "Cannot read folder";
        return;
    }

    ++revision;
    error = nullptr;

    int first = first_file(files);
    selected = first < files.count ? first : 0;

    if (!name[0] && browsing_song_folder())
    {
        highlight = title();
    }
    else
    {
        highlight = name;
    }

    /* FAT accepts ASCII case variants. Prefer the exact spelling when a
     * case-sensitive native directory contains more than one match. */
    for (int i = 0; i < files.count; ++i)
    {
        if (!strcasecmp(files.entries[i].name, highlight))
        {
            selected = i;

            if (!strcmp(files.entries[i].name, highlight))
            {
                break;
            }
        }
    }
}

void Session::start(const char *path)
{
    if (!path || !*path)
    {
        browse("/share/music");

        if (error)
        {
            browse("/");
        }

        return;
    }

    char full[MUSIC_PATH_MAX], parent[MUSIC_PATH_MAX];

    while (*path == '/')
    {
        ++path;
    }

    if (music_path(full, "/", path))
    {
        browse(full);

        if (!error)
        {
            return;
        }

        const char *name = strrchr(full, '/') + 1;

        if (music_format(name) && music_path(parent, full, ".."))
        {
            browse(parent, name);

#ifndef __ISA_NATIVE__
            /* The flat Nanos filesystem accepts exact paths but has no
             * directory iterator. Native paths must stay under fsimg. */
            if (error && !files.path[0])
            {
                play_file(parent, name);
                return;
            }
#endif

            if (!error && files.count && !files.entries[selected].directory && !strcasecmp(files.entries[selected].name, name))
            {
                open_selected();
                return;
            }
        }
    }

    if (!files.path[0])
    {
        start(nullptr);
    }

    error = "Cannot open requested path";
}

void Session::play_file(const char *directory, const char *name)
{
    char path[MUSIC_PATH_MAX];

    if (!music_path(path, directory, name))
    {
        error = "Path too long";
        return;
    }

    error = player_load(&player, path);

    if (!error)
    {
        strcpy(song, path);
        ++revision;
        error = player_play(&player);
    }
}

void Session::open_selected()
{
    if (!files.count)
    {
        return;
    }

    const MusicEntry &item = files.entries[selected];

    if (!item.directory)
    {
        play_file(files.path, item.name);
        return;
    }

    char path[MUSIC_PATH_MAX];

    if (!music_path(path, files.path, item.name))
    {
        error = "Path too long";
    }
    else
    {
        browse(path, !strcmp(item.name, "..") ? strrchr(files.path, '/') + 1 : nullptr);
    }
}

void Session::advance(int step, bool automatic)
{
    if (automatic && mode == REPEAT_ONE)
    {
        error = player_play(&player);
        return;
    }

    if (!files.path[0])
    {
        if (!automatic)
        {
            error = "Folder playback requires FAT32";
        }

        return;
    }

    /* Browsing elsewhere must not change the playing folder. Read that
     * folder only on demand instead of keeping a second permanent copy. */
    MusicDirectory other = {};
    const MusicDirectory *list = &files;

    if (song[0] && !browsing_song_folder())
    {
        char parent[MUSIC_PATH_MAX];

        if (!music_path(parent, song, "..") || !music_directory_read(&other, parent))
        {
            error = "Cannot read playing folder";
            return;
        }

        list = &other;
    }

    int first = first_file(*list);
    int index = first;

    while (index < list->count && strcmp(list->entries[index].name, title()))
    {
        ++index;
    }

    if (index < list->count)
    {
        index += step;
    }
    else
    {
        index = step > 0 ? first : list->count - 1;
    }

    if (first == list->count)
    {
        error = "No MIDI, WAV or FLAC files in folder";
    }
    else if (!automatic || mode == REPEAT_ALL || index < list->count)
    {
        if (index < first)
        {
            index = list->count - 1;
        }

        if (index == list->count)
        {
            index = first;
        }

        if (list == &files)
        {
            selected = index;
        }

        play_file(list->path, list->entries[index].name);
    }

    music_directory_free(&other);
}

static int clamp(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

bool Session::key(int symbol, int rows)
{
    if (symbol == SDLK_H || (help && symbol == SDLK_ESCAPE))
    {
        help = !help;
        return true;
    }

    if (symbol == SDLK_ESCAPE || symbol == SDLK_Q)
    {
        return false;
    }

    if (help)
    {
        return true;
    }

    error = nullptr;

    switch (symbol)
    {
    case SDLK_UP:
    {
        --selected;
        break;
    }

    case SDLK_DOWN:
    {
        ++selected;
        break;
    }

    case SDLK_PAGEUP:
    {
        selected -= rows;
        break;
    }

    case SDLK_PAGEDOWN:
    {
        selected += rows;
        break;
    }

    case SDLK_HOME:
    {
        selected = 0;
        break;
    }

    case SDLK_END:
    {
        selected = files.count - 1;
        break;
    }

    case SDLK_RETURN:
    {
        open_selected();
        break;
    }

    case SDLK_BACKSPACE:
    {
        if (files.count && !strcmp(files.entries[0].name, ".."))
        {
            selected = 0;
            open_selected();
        }

        break;
    }

    case SDLK_F6:
    {
        if (files.path[0])
        {
            browse(files.path, files.count ? files.entries[selected].name : nullptr);
        }
        else
        {
            start(nullptr);
        }

        break;
    }

    case SDLK_SPACE:
    {
        if (!player.duration)
        {
            open_selected();
        }
        else if (player.state == PLAYING)
        {
            player_pause(&player);
        }
        else
        {
            error = player_play(&player);
        }

        break;
    }

    case SDLK_S:
    {
        player_stop(&player);
        break;
    }

    case SDLK_1:
    case SDLK_2:
    case SDLK_3:
    case SDLK_D:
    {
        /* The top-row digits follow the model IDs in miniSDL. Selecting
         * one directly avoids starting any intermediate synth. */
        uint32_t model = symbol == SDLK_D ? (player.model + 1) % SYNTH_MODEL_COUNT : (uint32_t)(symbol - SDLK_1);
        bool was_playing = player.state == PLAYING;
        error = player_set_model(&player, model);

        if (meter_base >= player_channels(&player))
        {
            meter_base = 0;
        }

        /* A model change during the release tail can finish the track
         * here, before pump() gets a chance to apply the repeat mode. */
        if (!error && was_playing && player.state == FINISHED)
        {
            advance(1, true);
        }

        break;
    }

    case SDLK_B:
    {
        if (!player.pcm && player_channels(&player) > MIDI_CHANNEL_COUNT)
        {
            meter_base = meter_base ? 0 : MIDI_CHANNEL_COUNT;
        }

        break;
    }

    case SDLK_C:
    {
        if (!player.pcm)
        {
            error = player_set_muted(&player, 0);
        }
        break;
    }

    case SDLK_P:
    {
        advance(-1, false);
        break;
    }

    case SDLK_N:
    {
        advance(1, false);
        break;
    }

    case SDLK_LEFT:
    {
        error = player_seek(&player, player.position > 5 * player_second(&player) ? player.position - 5 * player_second(&player) : 0);
        break;
    }

    case SDLK_RIGHT:
    {
        error = player_seek(&player, player.position + 5 * player_second(&player));
        break;
    }

    case SDLK_R:
    {
        mode = mode == ORDER ? REPEAT_ONE : mode == REPEAT_ONE ? REPEAT_ALL : ORDER;
        break;
    }

    case SDLK_MINUS:
    {
        player.volume = clamp(player.volume - 5, 0, 100);
        break;
    }

    case SDLK_EQUALS:
    {
        player.volume = clamp(player.volume + 5, 0, 100);
        break;
    }

    case SDLK_M:
    {
        if (player.volume)
        {
            unmuted = player.volume;
            player.volume = 0;
        }
        else
        {
            player.volume = unmuted;
        }

        break;
    }

    case SDLK_LEFTBRACKET:
    {
        player.speed = clamp(player.speed - 10, 50, 200);
        break;
    }

    case SDLK_RIGHTBRACKET:
    {
        player.speed = clamp(player.speed + 10, 50, 200);
        break;
    }

    case SDLK_0:
    {
        player.speed = 100;
        break;
    }
    }

    selected = files.count ? clamp(selected, 0, files.count - 1) : 0;
    return true;
}

bool Session::pump()
{
    if (player.state != PLAYING)
    {
        return false;
    }

    if (const char *problem = player_pump(&player))
    {
        error = problem;
    }
    else if (player.state == FINISHED)
    {
        advance(1, true);

        if (const char *problem = player_pump(&player))
        {
            error = problem;
        }
    }
    else
    {
        return false;
    }

    return true;
}
