#include "view.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace
{
/* Opaque 0xRRGGBB colours. Canvas supplies edge coverage separately. */
constexpr uint32_t bg = 0x101119, panel = 0x1c1d2b, well = 0x292a3b, rail = 0x37384a, stroke = 0x282936;
constexpr uint32_t ink = 0xf5f5fc, subtle = 0xb5b6cb, muted = 0x9395b0, accent = 0xb5a4ff;
constexpr uint32_t mint = 0x70e6c4, amber = 0xf5b678, folder_tab = 0xcf8f60, alert = 0xff978e;

constexpr uint32_t rollover = 0x3c3957, pushed = 0x534d77;
constexpr uint32_t selection = 0x302c4a, selection_hover = 0x453f68;
constexpr uint32_t play_hover = 0xd4caff, play_pressed = 0x9685ea;
constexpr uint32_t close_hover = 0x82394e, close_pressed = 0xb34255;

/* The four animated bars sample one repeating envelope at different phases.
 * This is a playback indicator. The channel meters show actual note velocities. */
constexpr int wave_heights[] = {5, 7, 9, 10, 9, 7, 5, 3, 4, 6, 8, 9, 7, 5, 3, 4};
constexpr int wave_period = sizeof(wave_heights) / sizeof(wave_heights[0]);

const char *format_name(MusicFormat format)
{
    switch (format)
    {
    case MUSIC_MIDI: return "MIDI";
    case MUSIC_WAV: return "WAV";
    case MUSIC_FLAC: return "FLAC";
    default: return "";
    }
}

const char *state_name(Playback state)
{
    switch (state)
    {
    case PLAYING:
    {
        return "Playing";
    }

    case PAUSED:
    {
        return "Paused";
    }

    case FINISHED:
    {
        return "Finished";
    }

    default:
    {
        return "Stopped";
    }
    }
}

int wave_phase(const Player &p)
{
    /* Follow the playback clock at 12 steps per second, including rests.
     * A late frame skips directly to the current phase. */
    return (p.position / (player_second(&p) / 12)) % wave_period;
}

void clock_text(char *buf, const Player &p, uint64_t ticks)
{
    unsigned seconds = (unsigned)(ticks / player_second(&p));
    snprintf(buf, 16, "%02u:%02u", seconds / 60, seconds % 60);
}
} // namespace

bool View::Frame::changed(const Frame &previous, Area area) const
{
    /* A pointer crossing a boundary changes both the old and the new area. */
    return (hover.area == area || previous.hover.area == area) && (!(hover == previous.hover) || held != previous.held);
}

void View::target(Area area, int key, int x, int y, int width, int height)
{
    Target action = {area, key};

    /* The hit boxes and the highlighted backgrounds use the same geometry. */
    if (!ready)
    {
        assert(count < (int)(sizeof(buttons) / sizeof(buttons[0])));
        buttons[count++] = {action, x, y, width, height};
    }

    if (hover == action && key != SDLK_SPACE && key != SDLK_BACKSPACE)
    {
        uint32_t colour = held() ? pushed : rollover;

        if (key == SDLK_Q)
        {
            colour = held() ? close_pressed : close_hover;
        }

        rect(x + 1, y + 1, width - 2, height - 2, colour, 6);
    }
}

void View::header(const Frame &f)
{
    rect(0, 0, w, 28, bg);
    const int heights[] = {6, 12, 18, 10, 14, 6};

    for (int i = 0; i < 6; ++i)
    {
        rect(13 + i * 3, 14 - heights[i] / 2, 2, heights[i], accent, 1);
    }

    const int device = w - 213;
    text(36, 14, "NavyMusicPlayer", ink, unit == 2 ? Bold : Label, device - 44);

    if (!f.help)
    {
        rect(device + 1, 5, 108, 18, well, 6);
        target(Device, SDLK_D, device, 4, 110, 20);
        text(device + 7, 14, "MIDI", subtle, small, 25);
        text(device + 32, 14, player_model_name(f.model), accent, normal, 60, true);
        line(device + 98, 11, device + 101, 14, accent);
        line(device + 98, 17, device + 101, 14, accent);
    }

    target(TitleBar, SDLK_H, w - 99, 4, 64, 20);
    int x = w - 93;
    rect(x, 10, 13, 9, muted, 2);
    rect(x + 1, 11, 11, 7, bg, 1);

    for (int i = 0; i < 5; ++i)
    {
        rect(x + 2 + 2 * i, 13, 1, 1, subtle);
    }

    rect(x + 3, 15, 7, 1, subtle);
    text(x + 18, 14, f.help ? "Back" : unit == 2 ? "Shortcuts" : "H  Help", f.help ? accent : subtle, small, 46);

    target(TitleBar, SDLK_Q, w - 29, 4, 20, 20);
    line(w - 23, 10, w - 16, 17, subtle);
    line(w - 16, 10, w - 23, 17, subtle);
}

void View::track(const Session &s)
{
    const Player &p = s.player;
    int start = 71, limit = meter_x() - start - 14;
    rect(start - 1, 34, limit + 3, 48, panel);

    uint32_t highlight = p.state == PLAYING ? mint : accent;
    rect(start, 40, 4, 4, highlight, 2);
    text(start + 8, 42, p.duration ? state_name(p.state) : "Ready", highlight, small, limit - 8);

    char name[MUSIC_PATH_MAX];
    snprintf(name, sizeof(name), "%s", p.duration ? s.title() : "Choose a track");
    char *dot = strrchr(name, '.');

    if (dot && dot != name)
    {
        *dot = 0;
    }

    text(start, 58, name, ink, title, limit);

    char details[64] = "Open a MIDI, WAV or FLAC file";

    if (p.pcm)
    {
        snprintf(details, sizeof(details), "%s   /   %u-bit %s   /   %s", format_name(p.pcm->format), (unsigned)p.pcm->bits,
                 p.pcm->floating ? "float" : "PCM", p.pcm->channels == 1 ? "Mono" : "Stereo");
    }
    else if (p.score)
    {
        char timing[16] = "SMPTE";

        if (!(p.division & SMF_SMPTE_FLAG))
        {
            snprintf(timing, sizeof(timing), "%u PPQN", (unsigned)p.division);
        }

        snprintf(details, sizeof(details), "SMF %u   /   %u track%s   /   %s", (unsigned)p.format, (unsigned)p.tracks, p.tracks == 1 ? "" : "s",
                 timing);
    }

    text(start, 74, details, subtle, small, limit);
}

void View::meters(const Frame &f, bool all)
{
    int start = meter_x();

    if (all)
    {
        rect(start - 2, 34, MIDI_CHANNEL_COUNT * meter_step + 4, 48, panel);

        /* Register both hit boxes once. On a single-port device the reset
         * action still owns the whole heading, including the label. */
        bool dual = f.channels > MIDI_CHANNEL_COUNT;

        if (dual)
        {
            rect(start + 1, 34, 60, 13, well, 6);
        }

        target(ChannelHeading, SDLK_B, start, 33, 62, 15);
        target(ChannelHeading, SDLK_C, start, 33, MIDI_CHANNEL_COUNT * meter_step, 15);

        if (dual)
        {
            text(start + 5, 41, f.meter_base ? "Port B" : "Port A", accent, small, 40, true);
            line(start + 49, 38, start + 52, 41, accent);
            line(start + 49, 44, start + 52, 41, accent);
        }
        else
        {
            text(start, 41, "Channels", subtle, small, 65);
        }

        int enabled = 0;

        for (int ch = 0; ch < f.channels; ++ch)
        {
            if (!(f.muted & (1u << ch)))
            {
                ++enabled;
            }
        }

        char label[20];
        snprintf(label, sizeof(label), "%d / %d", enabled, f.channels);
        text(w - 34 - width(label, small), 41, label, f.muted ? accent : muted, small, 39);
        refresh(w - 24, 41, f.muted ? accent : muted);

        for (uint8_t ch = 0; ch < MIDI_CHANNEL_COUNT; ++ch)
        {
            if (unit == 1 && ch != 0 && ch % 4 != 3)
            {
                continue;
            }

            char number[4];
            snprintf(number, sizeof(number), "%d", ch + 1);
            text(start + ch * meter_step - 2, 76, number, muted, Tiny, 12, true);
        }
    }

    for (int ch = 0; ch < MIDI_CHANNEL_COUNT; ++ch)
    {
        Target channel = {Meter, f.meter_base + ch};
        bool hot = hover == channel;

        if (!all && f.bars[ch] == last.bars[ch] && !(f.changed(last, Meter) && (hot || last.hover == channel)))
        {
            continue;
        }

        int x = start + ch * meter_step + 1;
        uint32_t track = hot ? held() ? accent : pushed : rail;
        rect(x, meter_y, 6, meter_height, hot ? track : panel);

        if (f.muted & (1u << channel.value))
        {
            rect(x + 2, meter_y + 1, 2, meter_height - 2, rail, 1);
            line(x + 1, 57, x + 5, 61, alert);
            line(x + 1, 61, x + 5, 57, alert);
            continue;
        }

        rect(x, meter_y, 6, meter_height, track, 2);
        int level = f.bars[ch];

        if (level)
        {
            /* General MIDI channel 10 carries percussion. Indices start at zero. */
            constexpr int percussion = 9;
            rect(x, meter_y + meter_height - level, 6, level, hot ? ink : ch == percussion ? amber : mint, 2);
        }
    }
}

void View::output_levels(const Player &p, const Frame &f, bool all)
{
    int start = meter_x();
    int length = w - meter_right - start;

    if (all)
    {
        rect(start - 2, 34, length + 4, 48, panel);
        text(start, 41, "Output", subtle, small, 50);
        char rate[20];
        snprintf(rate, sizeof(rate), "%u Hz", (unsigned)p.pcm->rate);
        text(start + length - width(rate, small), 41, rate, muted, small, 70);
        text(start, 53, "L", subtle, small, 12);
        text(start, 65, "R", subtle, small, 12);
    }

    for (int ch = 0; ch < 2; ++ch)
    {
        int y = 50 + ch * 12;
        rect(start + 13, y, length - 13, 6, panel);
        rect(start + 13, y, length - 13, 6, rail, 3);
        rect(start + 13, y, f.bars[ch], 6, mint, 3);
    }
}

void View::timeline(const Player &p, const Frame &f)
{
    rect(17, 82, w - 34, 13, panel);

    char time[16];
    bool hot = hover.area == SeekBar;
    bool dragging = pressed.area == SeekBar;
    clock_text(time, p, dragging ? seek_time(p) : p.position);
    text(20, seek_y, time, dragging ? mint : ink, small, seek_margin - 25);

    clock_text(time, p, p.duration);
    int total_w = width(time, small);

    if (total_w > seek_margin - 25)
    {
        total_w = seek_margin - 25;
    }

    text(w - 20 - total_w, seek_y, time, subtle, small, total_w);

    int half = hot ? 2 : 1;
    int knob = hot ? 5 : 3;
    int x = seek_margin + f.fill;
    rect(seek_margin, seek_y - half, w - 2 * seek_margin, half * 2, rail, half);
    rect(seek_margin, seek_y - half, f.fill, half * 2, dragging ? mint : accent, half);
    rect(x - knob, seek_y - knob, knob * 2, knob * 2, p.duration ? ink : muted, knob);

    if (hot)
    {
        rect(x - 3, seek_y - 3, 6, 6, dragging ? mint : accent, 3);

        /* Place the time on the side with room, clear of the pointer hotspot. */
        int cue = seek_margin + f.cue / unit;
        clock_text(time, p, seek_time(p));
        int label_w = width(time, small) + 10;
        int left = cue + 12;

        if (left + label_w > w - seek_margin || (!dragging && cue - label_w - 12 >= seek_margin && x > cue && x < left + label_w + knob))
        {
            left = cue - label_w - 12;
        }

        rect(left, seek_y - 6, label_w, 13, dragging ? mint : accent, 5);
        text(left, seek_y, time, bg, small, label_w, true);

        if (!dragging && abs(x - cue) > knob)
        {
            rect(cue - 1, seek_y - 4, 2, 8, ink, 1);
        }
    }
}

void View::stepper(int x, int width, bool speed, int value)
{
    int y = 111, cx = x + width / 2;
    rect(x, y - 9, width, 18, well, 9);

    target(Transport, speed ? SDLK_LEFTBRACKET : SDLK_MINUS, x, y - 10, 19, 20);
    target(Transport, speed ? SDLK_RIGHTBRACKET : SDLK_EQUALS, x + width - 19, y - 10, 19, 20);
    target(Transport, speed ? SDLK_0 : SDLK_M, x + 19, y - 10, width - 38, 20);

    line(x + 7, y, x + 13, y, subtle);
    line(x + width - 14, y, x + width - 8, y, subtle);
    line(x + width - 11, y - 3, x + width - 11, y + 3, subtle);

    char label[16];

    if (speed)
    {
        snprintf(label, sizeof(label), "%d.%dx", value / 100, value / 10 % 10);
    }
    else
    {
        snprintf(label, sizeof(label), "%d%%", value);
    }

    int left = cx - (this->width(label, normal) + 15) / 2;

    if (speed)
    {
        triangle(left + 3, y, 3, 1, accent);
        triangle(left + 8, y, 3, 1, accent);
    }
    else
    {
        rect(left, y - 2, 4, 4, value ? accent : muted, 1);

        for (int j = 0; j < 4; ++j)
        {
            rect(left + 2 + j, y - 1 - j, 1, 2 + 2 * j, value ? accent : muted);
        }

        if (value)
        {
            line(left + 8, y - 3, left + 10, y, accent);
            line(left + 10, y, left + 8, y + 3, accent);
        }
        else
        {
            line(left + 7, y - 2, left + 11, y + 2, alert);
            line(left + 7, y + 2, left + 11, y - 2, alert);
        }
    }

    text(left + 15, y, label, ink, normal, 32);
}

void View::controls(const Session &s)
{
    const Player &p = s.player;
    rect(14, 97, w - 28, 28, panel);

    target(Transport, SDLK_P, 13, 100, 19, 22);
    rect(19, 107, 2, 8, ink, 1);
    triangle(25, 111, 4, -1, ink);

    target(Transport, SDLK_SPACE, 34, 98, 26, 26);
    bool play_hot = hover == Target{Transport, SDLK_SPACE};
    uint32_t play_colour = play_hot ? held() ? play_pressed : play_hover : accent;
    int radius = play_hot ? held() ? 11 : 13 : 12;
    rect(47 - radius, 111 - radius, radius * 2, radius * 2, play_colour, radius);

    if (p.state == PLAYING)
    {
        rect(43, 106, 3, 10, bg, 1);
        rect(48, 106, 3, 10, bg, 1);
    }
    else
    {
        triangle(47, 111, 5, 1, bg);
    }

    target(Transport, SDLK_N, 61, 100, 19, 22);
    triangle(69, 111, 4, 1, ink);
    rect(73, 107, 2, 8, ink, 1);

    target(Transport, SDLK_S, 81, 100, 19, 22);
    rect(87, 107, 8, 8, subtle, 2);
    rect(103, 104, 1, 14, rail);

    target(Transport, SDLK_R, 107, 100, 62, 22);
    uint32_t colour = s.mode == ORDER ? subtle : accent;
    line(112, 108, 122, 108, colour);
    line(119, 105, 122, 108, colour);
    line(119, 111, 122, 108, colour);
    line(112, 114, 122, 114, colour);
    line(112, 114, 115, 111, colour);
    line(112, 114, 115, 117, colour);
    text(127, 111, s.mode == ORDER ? "Order" : s.mode == REPEAT_ONE ? "Loop 1" : "Loop all", colour, normal, 44);

    int width = (w - 193) / 2;
    stepper(169, width, false, p.volume);
    stepper(w - 18 - width, width, true, p.speed);
}

void View::location(const Session &s)
{
    const MusicDirectory &files = s.files;
    rect(8, 130, w - 16, 28, bg);

    target(FolderBar, SDLK_BACKSPACE, 10, 133, 22, 22);
    bool back_hot = hover == Target{FolderBar, SDLK_BACKSPACE};
    rect(11, 135, 19, 18, back_hot ? held() ? pushed : rollover : panel, 6);
    line(20, 140, 20, 148, ink);
    line(16, 144, 20, 140, ink);
    line(20, 140, 24, 144, ink);

    const char *path = files.path[0] ? files.path : "Files";
    int limit = w - 131;

    if (width(path, normal) > limit)
    {
        path = suffix(path, normal, limit - 12);
        text(37, 144, "...", muted, normal, 12);
        text(49, 144, path, ink, normal, limit - 12);
    }
    else
    {
        text(37, 144, path, ink, normal, limit);
    }

    target(FolderBar, SDLK_F6, w - 32, 133, 22, 22);
    refresh(w - 21, 144, subtle);

    rect(11, list_y - 2, w - 22, 1, stroke);
    counter(s.files.count, s.selected);
}

void View::counter(int count, int selected)
{
    rect(w - 90, 137, 55, 14, bg);
    char pos[32];
    snprintf(pos, sizeof(pos), "%d / %d", count ? selected + 1 : 0, count);
    text(w - 89, 144, pos, muted, small, 53, true);
}

uint32_t View::row_colour(const Session &s, int index) const
{
    if (hover == Target{ListRow, index})
    {
        return held() ? pushed : index == s.selected ? selection_hover : rollover;
    }

    return index == s.selected ? selection : bg;
}

void View::wave(int cy, int phase)
{
    static constexpr int offset[] = {0, 3, 5, 8};
    int x = 19;

    for (int shift : offset)
    {
        int height = wave_heights[(phase + shift) % wave_period];
        rect(x, cy + 5 - height, 2, height, mint, 1);
        x += 3;
    }
}

void View::entry(const Session &s, int index)
{
    const MusicEntry &item = s.files.entries[index];
    int y = row_y(index), cy = y + row_h / 2;
    bool selected = index == s.selected;
    bool active = !item.directory && s.browsing_song_folder() && !strcmp(s.title(), item.name);
    bool parent = item.directory && !strcmp(item.name, "..");

    uint32_t colour = row_colour(s, index);

    if (colour != bg)
    {
        rect(10, y + 1, w - 22, row_h - 2, colour, 5);
    }

    if (parent)
    {
        line(21, cy - 1, 28, cy - 1, subtle);
        line(28, cy - 1, 28, cy + 3, subtle);
        line(21, cy - 1, 24, cy - 4, subtle);
        line(21, cy - 1, 24, cy + 2, subtle);
    }
    else if (item.directory)
    {
        rect(19, cy - 5, 6, 5, folder_tab, 1);
        rect(19, cy - 3, 11, 7, amber, 1);
    }
    else if (active && s.player.state == PLAYING)
    {
        active_row = index;
        wave(cy, wave_phase(s.player));
    }
    else
    {
        rect(19, cy + 1, 4, 4, accent, 2);
        rect(26, cy, 4, 4, accent, 2);
        rect(22, cy - 4, 1, 7, accent);
        rect(29, cy - 5, 1, 7, accent);
        line(22, cy - 4, 29, cy - 5, accent);
        line(22, cy - 3, 29, cy - 4, accent);
    }

    text(38, cy, parent ? "Parent folder" : item.name, active ? mint : selected ? ink : subtle, normal, w - 124);

    if (item.directory)
    {
        line(w - 27, cy - 3, w - 24, cy, muted);
        line(w - 27, cy + 3, w - 24, cy, muted);
    }
    else
    {
        const char *tag = active ? state_name(s.player.state) : format_name(music_format(item.name));
        text(w - 23 - width(tag, small), cy, tag, active ? mint : muted, small, 56);
    }
}

void View::listing(const Session &s)
{
    const MusicDirectory &files = s.files;
    rect(6, list_y, w - 10, list_height(), bg);

    active_row = -1;
    int height = list_height();

    for (int i = first_visible(); i < files.count && row_y(i) < list_y + height; ++i)
    {
        entry(s, i);
    }

    if (!files.path[0])
    {
        text(10, list_y + height / 2, "Folder view requires FAT32", muted, normal, w - 20, true);
    }
    else if (files.count > rows())
    {
        Thumb bar = thumb(s);
        bool hot = hover.area == ScrollBar;
        rect(w - 10, list_y, 5, height, well, 2);
        rect(w - 10, bar.y, 5, bar.height, hot ? held() ? mint : accent : muted, 2);
    }
    else if (files.count < rows() && (!files.count || files.entries[files.count - 1].directory))
    {
        /* The caption scrolls with the last directory. Skip it entirely
         * once its line leaves the clip, just like a regular file row. */
        int cy = row_y(files.count) + (rows() - files.count) * row_h / 2;

        if (cy + row_h / 2 > list_y && cy - row_h / 2 < list_y + height)
        {
            text(10, cy, "No MIDI, WAV or FLAC files in this folder", muted, normal, w - 20, true);
        }
    }
}

void View::update_rows(const Session &s, const Frame &f)
{
    bool selection_changed = last.selected != f.selected;
    bool hover_changed = f.changed(last, ListRow);
    bool animate = active_row >= 0 && last.wave != f.wave;

    if (!selection_changed && !hover_changed && !animate)
    {
        return;
    }

    /* A wheel scroll can leave the previous selection outside the viewport.
     * Never derive a dirty rectangle from an off-screen file index. */
    int bottom = list_y + list_height();

    for (int i = first_visible(); i < s.files.count && row_y(i) < bottom; ++i)
    {
        Target row = {ListRow, i};
        int y = row_y(i);

        if ((selection_changed && (i == last.selected || i == f.selected)) || (hover_changed && (row == last.hover || row == f.hover)))
        {
            /* A full listing already cleared its background in one pass. */
            rect(10, y, w - 22, row_h, bg);
            entry(s, i);
            int first = y < list_y ? list_y : y;
            int end = y + row_h > bottom ? bottom : y + row_h;
            present(first, end - first);
        }
        else if (animate && i == active_row)
        {
            int cy = y + row_h / 2;
            rect(18, cy - 6, 14, 12, row_colour(s, i));
            wave(cy, f.wave);
            int first = cy - 6 < list_y ? list_y : cy - 6;
            int end = cy + 6 > bottom ? bottom : cy + 6;

            if (first < end)
            {
                present(first, end - first);
            }
        }
    }
}

void View::shortcuts()
{
    static const char *const help[][2] = {
        {"Up / Down", "Select file or folder"},
        {"PgUp / PgDn", "Move one page"},
        {"Home / End", "First / last entry"},
        {"Enter / Backspace", "Open / parent folder"},
        {"Space / S", "Play or pause / stop"},
        {"P / N", "Previous / next track"},
        {"Left / Right", "Seek -5 / +5 seconds"},
        {"Seek bar", "Drag to seek, Esc to cancel"},
        {"Wheel / drag", "Scroll list or drag the scrollbar"},
        {"- / + / M", "Volume down / up / mute"},
        {"[ / ] / 0", "Speed down / up / reset"},
        {"R", "Order / loop one / loop all"},
        {"F6", "Refresh folder"},
        {"1 / 2 / 3  or  D", "SC-55 / SC-88Pro / SD-90  or cycle"},
        {"B / C", "View port A or B / unmute channels"},
        {"MIDI channel", "Left click to mute, right click to solo"},
        {"Q", "Quit player"},
    };

    constexpr int lines = sizeof(help) / sizeof(help[0]);
    rect(10, 28, w - 20, h - 51, panel, 9);

    for (int i = 0; i < lines; ++i)
    {
        int y = 30 + (2 * i + 1) * (h - 54) / (2 * lines);
        text(26, y, help[i][0], accent, normal, w / 3);
        text(26 + w / 3, y, help[i][1], ink, normal, w - w / 3 - 53);
    }
}

void View::footer(const Session &s)
{
    int y = h - footer_h;
    rect(0, y, w, footer_h, bg);
    rect(12, y, w - 24, 1, stroke);

    if (s.help || s.error)
    {
        text(8, y + 10, s.help ? "Press H or Esc to return" : s.error, s.help ? subtle : alert, normal, w - 16, true);
        return;
    }

    static const char *const tips[][2] = {{"Enter", "Open"}, {"Space", "Play / pause"}, {"< >", "Seek"}, {"R", "Repeat"}};
    int total = 0;

    for (const auto &tip : tips)
    {
        total += width(tip[0], small) + width(tip[1], small) + 12;
    }

    int space = (w - total) / 5;
    int x = space;

    for (const auto &tip : tips)
    {
        int key_w = width(tip[0], small) + 8;
        rect(x, y + 4, key_w, 12, well, 3);
        text(x, y + 10, tip[0], subtle, small, key_w, true);
        x += key_w + 4;

        int label = width(tip[1], small);
        text(x, y + 10, tip[1], muted, small, label);
        x += label + space;
    }
}

void View::draw(const Session &s, bool repaint)
{
    const Player &p = s.player;

    if (held_button && (press_revision != s.revision || (s.help && pressed.area != TitleBar)))
    {
        cancel_press();
    }

    if (reveal || !ready || s.revision != last.revision || s.selected != last.selected)
    {
        int y = s.selected * row_h;

        if (y < scroll_y)
        {
            scroll_to(s, y);
        }
        else if (y + row_h > scroll_y + list_height())
        {
            scroll_to(s, y + row_h - list_height());
        }
        else
        {
            scroll_to(s, scroll_y);
        }

        reveal = false;
    }

    /* Recompute the target even when the mouse is still. Scrolling moves
     * entries under it, but a seek drag keeps the bar until release. */
    bool dragging = pressed.area == SeekBar;
    bool scrolling = pressed.area == ScrollBar || pressed.area == ListDrag;
    hover = dragging || scrolling ? pressed : hit(s);

    Frame f = {};
    f.revision = s.revision;
    f.state = p.state;
    f.mode = s.mode;
    f.selected = s.selected;
    f.offset = list_offset();
    f.volume = p.volume;
    f.speed = p.speed;
    f.model = p.model;
    f.muted = p.pcm ? 0 : p.muted_channels & s.channel_mask();
    f.channels = p.pcm ? 2 : player_channels(&p);
    f.meter_base = p.pcm ? 0 : s.meter_base;
    f.help = s.help;
    f.pcm = p.pcm != nullptr;
    f.error = s.error;

    f.hover = hover;
    f.held = held();
    f.cue = hover.area == SeekBar ? seek_offset() : -1;
    f.wave = p.state == PLAYING ? wave_phase(p) : 0;
    f.seconds = (unsigned)((dragging ? seek_time(p) : p.position) / player_second(&p));

    if (dragging)
    {
        f.fill = f.cue / unit;
    }
    else if (p.duration)
    {
        f.fill = (int)(p.position * (w - 2 * seek_margin) / p.duration);
    }

    /* Round each 7-bit level up to a whole bar height so even the quietest
     * note is visible. Levels mapping to the same height need no redraw. */
    int span = p.pcm ? w - meter_right - meter_x() - 13 : meter_height;

    for (int i = 0; i < (p.pcm ? 2 : MIDI_CHANNEL_COUNT); ++i)
    {
        f.bars[i] = (p.level[f.meter_base + i] * span + MIDI_DATA_MASK - 1) / MIDI_DATA_MASK;
    }

    bool full = repaint || !ready || last.help != s.help || f.pcm != last.pcm;

    if (full)
    {
        /* Help covers the controls but never moves them. Keep the hit boxes
         * so closing it by keyboard can restore a stationary pointer. */
        if (!s.help)
        {
            ready = false;
            count = 0;
        }

        rect(0, 0, w, h, bg);
    }

    if (full || f.model != last.model || f.changed(last, TitleBar) || f.changed(last, Device))
    {
        header(f);

        if (!full)
        {
            present(0, 28);
        }
    }

    if (full)
    {
        if (s.help)
        {
            shortcuts();
        }
        else
        {
            rect(10, 28, w - 20, 102, panel, 10);
            artwork(19, 36);
        }
    }

    if (!s.help)
    {
        bool content = full || last.revision != f.revision;
        bool state = content || f.state != last.state;

        if (state)
        {
            track(s);
        }

        bool channels = content || f.channels != last.channels || f.meter_base != last.meter_base || f.muted != last.muted || f.changed(last, ChannelHeading);
        bool levels = channels || f.changed(last, Meter) || memcmp(f.bars, last.bars, sizeof(f.bars));

        if (levels && p.pcm)
        {
            output_levels(p, f, channels);
        }
        else if (levels)
        {
            meters(f, channels);
        }

        /* Track details and channel labels share the same scanlines.
         * A level-only update can publish just the shorter meter strip. */
        if (!full && (state || channels))
        {
            present(34, 48);
        }
        else if (!full && levels)
        {
            present(meter_y, meter_height);
        }

        if (state || f.fill != last.fill || f.seconds != last.seconds || f.cue != last.cue || f.changed(last, SeekBar))
        {
            timeline(p, f);

            if (!full)
            {
                present(82, 13);
            }
        }

        if (state || f.mode != last.mode || f.volume != last.volume || f.speed != last.speed || f.changed(last, Transport))
        {
            controls(s);

            if (!full)
            {
                present(97, 28);
            }
        }

        if (content || f.changed(last, FolderBar))
        {
            location(s);

            if (!full)
            {
                present(130, 28);
            }
        }
        else if (last.selected != f.selected)
        {
            counter(s.files.count, s.selected);
            present(137, 14);
        }

        clip_rows(list_y, list_height());

        if (content || last.offset != f.offset || last.state != f.state || f.changed(last, ScrollBar))
        {
            listing(s);

            if (!full)
            {
                present(list_y, list_height());
            }
        }
        else
        {
            update_rows(s, f);
        }

        clip_rows(0, h);
    }

    if (full || (!s.help && f.error != last.error))
    {
        footer(s);

        if (!full)
        {
            present(h - footer_h, footer_h);
        }
    }

    if (full)
    {
        SDL_UpdateRect(screen, 0, 0, 0, 0);
    }

    ready = true;
    last = f;
}
