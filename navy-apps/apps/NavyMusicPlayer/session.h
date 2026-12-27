#ifndef NAVY_MUSIC_PLAYER_SESSION_H
#define NAVY_MUSIC_PLAYER_SESSION_H

#include "browser.h"
#include "player.h"

enum PlayMode
{
    ORDER,
    REPEAT_ONE,
    REPEAT_ALL
};

struct Session
{
    Player player;
    MusicDirectory files = {};
    unsigned revision = 0; // New listing or song, including a refresh at the same path.
    int selected = 0;
    PlayMode mode = ORDER;
    bool help = false;
    const char *error = nullptr;

    Session();
    ~Session();
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    void start(const char *path);
    const char *title() const;
    bool browsing_song_folder() const;
    void advance(int step, bool automatic);
    bool key(int symbol, int rows);
    bool pump(); // True when playback changed the controls or the file list.

  private:
    char song[MUSIC_PATH_MAX] = {};
    int unmuted; // Volume to restore after toggling mute.

    void browse(const char *path, const char *highlight = nullptr);
    void open_selected();
    void play_file(const char *directory, const char *name);
};

#endif
