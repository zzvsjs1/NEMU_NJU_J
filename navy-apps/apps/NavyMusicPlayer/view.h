#ifndef NAVY_MUSIC_PLAYER_VIEW_H
#define NAVY_MUSIC_PLAYER_VIEW_H

#include "canvas.h"
#include "session.h"

class View : private Canvas
{
    static constexpr int list_y = 158, row_h = 20, footer_h = 19;
    static constexpr int meter_step = 8, meter_right = 19, meter_y = 49, meter_height = 20;
    static constexpr int seek_y = 88;
    const int seek_margin = unit == 2 ? 51 : 65;

    int meter_x() const
    {
        return w - meter_right - MIDI_CHANNEL_COUNT * meter_step;
    }

    enum Area
    {
        Empty,
        TitleBar,
        Device,
        Transport,
        FolderBar,
        ChannelHeading,
        Meter,
        SeekBar,
        ListRow,
        ScrollBar,
        ListDrag
    };

    struct Target
    {
        Area area = Empty;
        int value = 0; // Shortcut key, channel or absolute file index.

        bool operator==(const Target &other) const
        {
            return area == other.area && value == other.value;
        }
    };

    /* Keep the pointer travel beyond the edge separate from the clamped
     * scroll position. Only the visible offset applies elastic resistance. */
    int scroll_y = 0, pull = 0, active_row = -1;
    int initial_pull = 0;
    uint32_t rebound_ms = 0;
    int press_y = 0, press_scroll = 0, thumb_grab = 0;
    bool reveal = true;
    int mouse_x = -1, mouse_y = -1;
    Target hover, pressed;
    int held_button = 0;
    unsigned press_revision = 0;

    bool held() const
    {
        return held_button && pressed == hover;
    }

    bool in_list(int x, int y) const;
    Target hit(const Session &s) const;
    int seek_offset() const;
    uint64_t seek_time(const Player &p) const;
    struct Thumb
    {
        int y, height;
    };

    int list_height() const
    {
        return rows() * row_h;
    }

    int list_offset() const;

    int row_y(int index) const
    {
        return list_y + index * row_h - list_offset();
    }

    int first_visible() const
    {
        int offset = list_offset();
        return offset > 0 ? offset / row_h : 0;
    }

    int scroll_limit(const Session &s) const;
    Thumb thumb(const Session &s) const;
    void scroll_to(const Session &s, int position, bool elastic = false);
    void drag_list(const Session &s);
    bool release(Session &s, int button);

    /* Only values that affect the pixels. The file browser may free all of
     * its strings on refresh, so retain a revision instead of entry pointers. */
    struct Frame
    {
        unsigned revision;
        Playback state;
        PlayMode mode;
        int selected, offset, volume, speed, fill;
        unsigned seconds;
        uint32_t model, muted;
        int channels, meter_base;
        uint8_t bars[MIDI_CHANNEL_COUNT];
        bool help, pcm;
        const char *error;
        Target hover;
        bool held;
        int cue;  // Physical pixel offset, or -1. The fill uses layout units.
        int wave; // Animation phase of the playing file's icon.

        bool changed(const Frame &previous, Area area) const;
    } last = {};

    bool ready = false;

    struct Button
    {
        Target action;
        int x, y, width, height;
    };

    Button buttons[18];
    int count = 0;

    void target(Area area, int key, int x, int y, int width, int height);

    void header(const Frame &f);
    void track(const Session &s);
    void meters(const Frame &f, bool all);
    void output_levels(const Player &p, const Frame &f, bool all);
    void timeline(const Player &p, const Frame &f);
    void controls(const Session &s);
    void stepper(int x, int width, bool speed, int value);
    void location(const Session &s);
    void counter(int count, int selected);
    uint32_t row_colour(const Session &s, int index) const;
    void wave(int cy, int phase);
    void update_rows(const Session &s, const Frame &f);
    void entry(const Session &s, int index);
    void listing(const Session &s);
    void shortcuts();
    void footer(const Session &s);

  public:
    explicit View(SDL_Surface *surface) : Canvas(surface)
    {
    }

    int rows() const
    {
        return (h - list_y - footer_h) / row_h;
    }

    void draw(const Session &s, bool repaint = false);
    bool input(Session &s, const SDL_Event &e);
    void cancel_press();
    bool animate(uint32_t elapsed_ms);
    uint32_t cursor() const;
};

#endif
