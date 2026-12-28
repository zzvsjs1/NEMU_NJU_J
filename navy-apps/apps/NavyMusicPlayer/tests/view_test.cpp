#include "../view.h"
#include "wav_fixture.h"
#include "flac_fixture.h"
#include <NDL.h>
#include <algorithm>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/framebuffer.h>
#include <unistd.h>
#include <vector>

/* Model the actual display separately. A missed dirty region leaves stale
 * pixels here even if the application's software canvas looks correct. */
static int width, height, updates;
static size_t published;
static std::vector<uint32_t> display;

extern "C" void NDL_DrawRect(uint32_t *pixels, int x, int y, int w, int h)
{
    assert(pixels && x == 0 && y >= 0 && w == width && h > 0 && y + h <= height);
    memcpy(display.data() + y * w, pixels, (size_t)w * h * 4);
    published += w * h;
    ++updates;
}

static SDL_Surface *screen()
{
    SDL_Surface *s = SDL_CreateRGBSurface(0, width, height, 32, DEFAULT_RMASK, DEFAULT_GMASK, DEFAULT_BMASK, DEFAULT_AMASK);
    assert(s && s->pitch == width * 4);
    return s;
}

struct TextProbe : Canvas
{
    explicit TextProbe(SDL_Surface *surface) : Canvas(surface)
    {
    }

    void check()
    {
        /* Resetting the list clip must restore the entire physical surface,
         * including the spare scanline of an odd-height 2x display. */
        clip_rows(0, h);
        rect(0, 0, w, h, 0x123456);
        assert(reinterpret_cast<uint32_t *>(screen->pixels)[screen->w * screen->h - 1] == 0x123456);

        /* Width, truncation and painting must all consume the same UTF-8
         * characters. Distinct kanji cannot collapse to a row of '?'. */
        int cell = width("星", normal);
        assert(cell > 0 && width("星空", normal) == 2 * cell);
        assert(!strcmp(suffix("/楽曲/星空", normal, 2 * cell), "星空"));
        assert(!strcmp(suffix("月/日", normal, cell - 1), ""));

        assert(width("🌙", normal) == width("?", normal));
        assert(width("\xe3", normal) == width("?", normal));
        assert(width("\xed\xa0\x80", normal) == width("???", normal));

        auto paint = [&](const char *label)
        {
            rect(0, 0, w, h, 0);
            text(8, 20, label, 0xffffff, normal, w - 16);
            return std::vector<uint8_t>(screen->pixels, screen->pixels + screen->pitch * screen->h);
        };

        assert(paint("星") != paint("空"));
        assert(paint("あ") != paint("ア"));
        assert(paint("乐") != paint("楽"));

        assert(paint("🎹") == paint("?"));
        assert(paint("\xf0\x80\x80\x80") == paint("????"));
    }
};

/* A tempo-free silent track. Its end marker is 200 beats from the start. */
static const unsigned char silent_track[] = {
    'M',  'T',  'h', 'd',  0,    0, 0, 6, 0, 0, 0, 1, 0, 96, // Format 0 at 96 PPQN
    'M',  'T',  'r', 'k',  0,    0, 0, 6,                    // Track header
    0x81, 0x96, 0,   0xff, 0x2f, 0                           // End of track at tick 19200
};

static void check_display(int w, int h, int scale)
{
    width = w;
    height = h;
    display.assign(w * h, 0);

    SDL_Surface *surface = screen();
    TextProbe(surface).check();

    View view(surface);
    Session s;

    auto draw = [&]()
    {
        updates = 0;
        published = 0;
        view.draw(s);
        assert(!memcmp(surface->pixels, display.data(), display.size() * 4));
        size_t pixels = published;

        /* Repaint from the same viewport and gesture, discarding all cached
         * pixels. Scrolling can legitimately leave the selection off screen. */
        std::vector<uint32_t> incremental = display;
        view.draw(s, true);

        for (size_t i = 0; i < display.size(); ++i)
        {
            if (incremental[i] != display[i])
            {
                fprintf(stderr, "Incremental frame differs at (%zu, %zu): %06x vs %06x, selected %d, state %d, mode %d\n", i % w, i / w,
                        incremental[i], display[i], s.selected, s.player.state, s.mode);
                assert(false);
            }
        }

        return pixels;
    };

    assert(draw() == display.size());
    assert(draw() == 0 && view.rows() >= 3);

    auto button = [&](int type, int x, int y, int which = SDL_BUTTON_LEFT)
    {
        SDL_Event event = {};
        event.type = type;
        event.button.button = which;
        event.button.x = x * scale;
        event.button.y = y * scale;
        return view.input(s, event);
    };

    auto click = [&](int x, int y, int which = SDL_BUTTON_LEFT)
    {
        if (!button(SDL_MOUSEBUTTONDOWN, x, y, which))
        {
            return false;
        }

        return which >= SDL_BUTTON_WHEELUP || button(SDL_MOUSEBUTTONUP, x, y, which);
    };

    auto move = [&](int x, int y, bool down = false)
    {
        SDL_Event event = {};
        event.type = SDL_MOUSEMOTION;
        event.motion.x = x * scale;
        event.motion.y = y * scale;
        event.motion.state = down ? SDL_BUTTON(SDL_BUTTON_LEFT) : 0;
        assert(view.input(s, event));
    };

    auto key = [&](int sym)
    {
        SDL_Event event = {};
        event.type = SDL_KEYDOWN;
        event.key.keysym.sym = sym;
        return view.input(s, event);
    };

    int right = w / scale;
    assert(view.cursor() == FRAMEBUFFER_CURSOR_ARROW);
    move(47, 110);
    assert(draw() > 0 && view.cursor() == FRAMEBUFFER_CURSOR_HAND);
    move(48, 111);
    assert(!draw());
    assert(button(SDL_MOUSEBUTTONDOWN, 47, 110) && draw() > 0);
    move(120, 90, true);
    assert(button(SDL_MOUSEBUTTONUP, 120, 90) && !s.error);
    assert(draw() > 0 && view.cursor() == FRAMEBUFFER_CURSOR_ARROW);

    move(right - 68, 14);
    assert(draw() > 0);
    move(right - 22, 14);
    assert(draw() > 0);
    move(right - 20, 144);
    assert(draw() > 0);
    move(right - 93, 40);
    assert(draw() > 0);
    move(0, 0);
    draw();

    /* Closing help with the keyboard does not generate pointer motion. */
    move(47, 110);
    assert(draw() > 0 && view.cursor() == FRAMEBUFFER_CURSOR_HAND);
    assert(key(SDLK_H) && draw() > 0 && view.cursor() == FRAMEBUFFER_CURSOR_ARROW);
    assert(key(SDLK_ESCAPE) && draw() > 0 && view.cursor() == FRAMEBUFFER_CURSOR_HAND);
    move(0, 0);
    draw();

    assert(click(right - 143, 58) && s.player.muted_channels == 1);
    assert(draw() < display.size() / 4);

    /* Right-clicking channel 16 mutes every other channel. Left-clicking
     * it after cancelling solo mutes only channel 16. */
    constexpr uint16_t last_channel = 1u << (MIDI_CHANNEL_COUNT - 1);
    constexpr uint16_t other_channels = (uint16_t)~last_channel;
    assert(click(right - 22, 58, SDL_BUTTON_RIGHT) && s.player.muted_channels == other_channels);
    draw();
    assert(click(right - 22, 58, SDL_BUTTON_RIGHT) && !s.player.muted_channels);
    assert(click(right - 22, 58) && s.player.muted_channels == last_channel);
    draw();
    assert(key(SDLK_C) && !s.player.muted_channels);

    /* The device changes on mouse release. The meter selector
     * changes only the visible bank, including before a file is loaded. */
    const int device_x = right - 150, port_x = right - 124;
    move(device_x, 14);
    assert(draw() && view.cursor() == FRAMEBUFFER_CURSOR_HAND);
    assert(button(SDL_MOUSEBUTTONDOWN, device_x, 14) && draw());
    assert(button(SDL_MOUSEBUTTONUP, 0, 0) && s.player.model == SYNTH_MODEL_SC55);
    draw();
    assert(click(device_x, 14) && s.player.model == SYNTH_MODEL_SC88PRO);
    assert(draw() < display.size() / 2);
    move(0, 0);
    draw();
    auto bank_a = display;
    s.player.level[31] = 127;
    assert(!draw());
    assert(click(port_x, 41) && draw() && display != bank_a);
    move(0, 0);
    draw();
    s.player.level[31] = 0;
    assert(draw() == (size_t)(w * scale * 20));
    assert(display != bank_a); // The bank label must still distinguish two silent ports.
    assert(key(SDLK_B) && draw() && display == bank_a);
    assert(click(right - 143, 58) && s.player.muted_channels == 1);
    assert(key(SDLK_B) && click(right - 143, 58) && s.player.muted_channels == 0x00010001u);
    draw();
    assert(click(right - 22, 58, SDL_BUTTON_RIGHT) && s.player.muted_channels == 0x7fffffffu);
    draw();
    assert(click(right - 22, 58, SDL_BUTTON_RIGHT) && !s.player.muted_channels);
    assert(click(right - 22, 58) && s.player.muted_channels == 0x80000000u);
    draw();
    assert(click(right - 24, 41) && !s.player.muted_channels);
    assert(key(SDLK_D) && s.player.model == SYNTH_MODEL_SD90);
    draw();

    /* Returning to the SC-55 selects port A. Solo affects only its 16
     * channels, preserving saved port B mutes until an explicit reset. */
    assert(click(right - 22, 58) && s.player.muted_channels == 0x80000000u);
    assert(click(device_x, 14) && s.player.model == SYNTH_MODEL_SC55);
    assert(key(SDLK_B) && click(right - 143, 58) && s.player.muted_channels == 0x80000001u);
    assert(click(right - 143, 58, SDL_BUTTON_RIGHT) && s.player.muted_channels == 0x8000fffeu);
    assert(click(right - 143, 58, SDL_BUTTON_RIGHT) && s.player.muted_channels == 0x80000000u);
    assert(click(port_x, 41) && !s.player.muted_channels);
    draw();

    /* A direct selection skips intermediate devices. Changing between
     * two idle dual-port models affects only the title bar. */
    move(0, 0);
    assert(key(SDLK_3) && s.player.model == SYNTH_MODEL_SD90);
    draw();
    assert(key(SDLK_2) && s.player.model == SYNTH_MODEL_SC88PRO);
    assert(draw() == (size_t)(w * scale * 28));
    assert(key(SDLK_1) && s.player.model == SYNTH_MODEL_SC55);
    draw();

    assert(click(142, 110) && s.mode == REPEAT_ONE);
    assert(click(142, 110) && s.mode == REPEAT_ALL);
    assert(click(179, 110) && s.player.volume == 95);
    assert(click(right - 26, 110) && s.player.speed == 110);
    draw();

    assert(click(right - 66, 14) && s.help);
    draw();
    move(0, 0);
    draw();
    assert(click(device_x, 14) && key(SDLK_D) && s.player.model == SYNTH_MODEL_SC55);
    assert(click(right - 22, 58) && !s.player.muted_channels);
    assert(click(179, 110) && s.player.volume == 95);
    assert(draw() == 0);
    assert(click(right - 66, 14) && !s.help);
    draw();

    s.player.state = PLAYING;
    s.player.duration = MIDI_SECOND * 100;
    s.player.level[1] = 96;
    draw();
    assert(s.player.level[1] == 96 && !draw());

    s.player.position = 5 * MIDI_SECOND;
    memset(s.player.level, 127, sizeof(s.player.level));
    size_t active = draw();
    assert(active > 0 && active <= (size_t)(w * scale * 36));

    s.player.level[1] = 0;
    s.player.state = PAUSED;
    draw();

    s.player.score = navy_score_load(silent_track, sizeof(silent_track));
    assert(s.player.score && navy_score_duration(s.player.score, MIDI_SECOND) == s.player.duration);
    ++s.revision;
    draw();

    move(right / 2, 88);
    assert(draw() && view.cursor() == FRAMEBUFFER_CURSOR_GRAB);
    assert(button(SDL_MOUSEBUTTONDOWN, right / 2, 88));
    assert(s.player.position == 5 * MIDI_SECOND && s.player.state == PAUSED);
    assert(draw() > 0 && view.cursor() == FRAMEBUFFER_CURSOR_GRABBING);

    move(124, 165, true);
    assert(draw() > 0 && s.player.position == 5 * MIDI_SECOND);
    move(0, 20, true);
    assert(draw() > 0 && view.cursor() == FRAMEBUFFER_CURSOR_GRABBING);
    assert(!draw());
    assert(button(SDL_MOUSEBUTTONUP, 0, 20));
    assert(!s.player.position && s.player.state == PAUSED);
    draw();

    assert(button(SDL_MOUSEBUTTONDOWN, right / 2, 88));
    move(right - 1, 164, true);
    assert(draw() > 0 && s.player.position == 0);
    assert(key(SDLK_ESCAPE) && button(SDL_MOUSEBUTTONUP, right - 1, 164));
    assert(!s.player.position);
    draw();

    assert(button(SDL_MOUSEBUTTONDOWN, right / 2, 88));
    move(110, 88);
    assert(button(SDL_MOUSEBUTTONUP, 110, 88) && !s.player.position);

    assert(button(SDL_MOUSEBUTTONDOWN, right / 2, 88));
    assert(button(SDL_MOUSEBUTTONUP, 110, 88, SDL_BUTTON_RIGHT));
    assert(draw() && view.cursor() == FRAMEBUFFER_CURSOR_GRABBING && !s.player.position);
    assert(key(SDLK_ESCAPE) && draw());

    assert(button(SDL_MOUSEBUTTONDOWN, right / 2, 88));
    ++s.revision;
    assert(button(SDL_MOUSEBUTTONUP, 110, 88) && !s.player.position);

    assert(button(SDL_MOUSEBUTTONDOWN, right / 2, 88));
    assert(button(SDL_MOUSEBUTTONUP, right - 1, 97));
    assert(s.player.position == s.player.duration && s.player.state == PAUSED);
    assert(click(right / 2, 88));
    assert(s.player.position > 49 * MIDI_SECOND && s.player.position <= 50 * MIDI_SECOND);
    draw();

    strcpy(s.files.path, "/share/music/音楽とピアノ");
    s.files.count = 20;
    s.files.entries = (MusicEntry *)calloc(s.files.count, sizeof(MusicEntry));
    assert(s.files.entries);

    for (int i = 0; i < s.files.count; ++i)
    {
        char name[128];
        snprintf(name, sizeof(name), "Track %02d 风の歌 ～ とても長い名前のファイルを表示するテスト 1234567890.mid", i);
        s.files.entries[i].name = strdup(name);
    }

    ++s.revision;
    draw();

    /* Drag the thumb to both ends, including a release outside its rail.
     * Only clicking the row afterwards should activate the file. */
    int bottom = 158 + view.rows() * 20;
    move(right - 9, 162);
    assert(draw() && view.cursor() == FRAMEBUFFER_CURSOR_GRAB);
    assert(button(SDL_MOUSEBUTTONDOWN, right - 9, 162));
    move(90, bottom + 4, true);
    assert(draw() && view.cursor() == FRAMEBUFFER_CURSOR_GRABBING);
    assert(button(SDL_MOUSEBUTTONUP, 90, bottom + 4));
    assert(s.selected == 0 && click(80, bottom - 5) && s.selected == 19);
    draw();
    assert(button(SDL_MOUSEBUTTONDOWN, right - 9, bottom - 3));
    move(right - 9, 100, true);
    assert(button(SDL_MOUSEBUTTONUP, right - 9, 100));
    assert(draw() && s.selected == 19);
    assert(click(80, 165) && s.selected == 0);
    key(SDLK_HOME);
    draw();

    /* Dragging the contents by one and a half rows must work even if
     * motion was coalesced into a release. A drag must never open a row. */
    unsigned before_drag = s.revision;
    assert(button(SDL_MOUSEBUTTONDOWN, 80, 205));
    assert(button(SDL_MOUSEBUTTONUP, 80, 175));
    assert(draw() && s.selected == 0 && s.revision == before_drag);
    assert(click(80, 173) && s.selected == 2);
    key(SDLK_HOME);
    move(0, 0);
    draw();

    /* A rebound may skip identical integer positions. Only changed frames
     * should reach the display, and they must stay inside the list. */
    auto settle = [&]()
    {
        int steps = 0;

        for (int i = 0; i < 10; ++i)
        {
            if (view.animate(33))
            {
                size_t changed = draw();
                assert(changed > 0 && changed <= (size_t)(w * scale * view.rows() * 20));
                ++steps;
            }
        }

        assert(!view.animate(33) && !draw());
        return steps;
    };

    /* Both directions must return to exactly the same viewport without
     * changing the selection or activating the pressed file. */
    for (int edge : {SDLK_HOME, SDLK_END})
    {
        key(edge);
        move(0, 0);
        draw();
        auto resting = display;
        int selected = s.selected;
        int from = edge == SDLK_HOME ? 164 : bottom - 4;
        int to = edge == SDLK_HOME ? bottom + 1 : 100;
        assert(button(SDL_MOUSEBUTTONDOWN, 80, from));
        move(80, to, true);
        assert(draw() && display != resting && !view.animate(33));
        assert(button(SDL_MOUSEBUTTONUP, 80, to));
        move(0, 0);
        draw();
        assert(display != resting && s.selected == selected);

        assert(settle() > 1 && display == resting);

        int wheel = edge == SDLK_HOME ? SDL_BUTTON_WHEELUP : SDL_BUTTON_WHEELDOWN;
        assert(click(80, from, wheel));
        move(0, 0);
        assert(draw() && display != resting);
        auto single_tick = display;
        assert(click(80, from, wheel));
        move(0, 0);
        assert(draw() && display != single_tick && display != resting);
        assert(settle() > 1 && display == resting);
        assert(s.selected == selected && s.revision == before_drag);
    }

    key(SDLK_HOME);
    move(0, 0);
    draw();
    auto top_page = display;

    /* Catch a moving list in the exposed gap, then on a file. Neither
     * grab should snap back to the edge or activate the file on release. */
    auto quick_pull = [&]()
    {
        assert(button(SDL_MOUSEBUTTONDOWN, 80, 164));
        assert(button(SDL_MOUSEBUTTONUP, 80, 214));
        move(0, 0);
        assert(draw() && display != top_page);
    };

    quick_pull();
    assert(view.animate(66) && draw());
    auto returning = display;
    move(80, 207);
    assert(!draw() && view.cursor() == FRAMEBUFFER_CURSOR_GRAB);
    assert(button(SDL_MOUSEBUTTONDOWN, 80, 159));
    draw();
    assert(view.cursor() == FRAMEBUFFER_CURSOR_GRABBING && !view.animate(66));
    assert(button(SDL_MOUSEBUTTONUP, 80, 159));
    move(0, 0);
    draw();
    assert(display == returning);
    assert(click(80, 207) && s.selected == 0 && s.revision == before_drag);
    move(0, 0);
    draw();
    assert(view.animate(500) && draw() && display == top_page);
    assert(!view.animate(33) && !draw());

    /* A missed frame must leave the same position at the same time. */
    quick_pull();
    view.animate(33);
    draw();
    view.animate(33);
    draw();
    assert(display == returning);
    assert(settle() > 1 && display == top_page);

    /* Once even a tiny pull is visually at rest, a click is a click. */
    assert(button(SDL_MOUSEBUTTONDOWN, 80, 164));
    assert(button(SDL_MOUSEBUTTONUP, 80, 168));
    move(0, 0);
    assert(draw() && display != top_page);
    assert(view.animate(120) && draw() && display == top_page);
    move(80, 187);
    assert(draw() && view.cursor() == FRAMEBUFFER_CURSOR_HAND);
    move(0, 0);
    draw();

    /* Rail clicks and drags must not alter selection. Escape restores
     * the pre-drag viewport. Missing button-up must release capture. */
    assert(button(SDL_MOUSEBUTTONDOWN, right - 8, bottom - 1));
    assert(draw() && s.selected == 0);
    assert(key(SDLK_ESCAPE) && button(SDL_MOUSEBUTTONUP, right - 8, bottom - 1));
    move(0, 0);
    assert(draw() && display == top_page);
    assert(button(SDL_MOUSEBUTTONDOWN, 80, 208));
    move(80, 185, true);
    draw();
    move(80, 183);
    draw();
    assert(view.cursor() != FRAMEBUFFER_CURSOR_GRABBING);
    assert(button(SDL_MOUSEBUTTONUP, 80, 183) && s.selected == 0);
    key(SDLK_HOME);
    move(0, 0);
    draw();

    /* The scroll thumb and the rows share the same wheel target. */
    assert(click(right - 9, 165, SDL_BUTTON_WHEELDOWN) && s.selected == 0);
    assert(draw() > 0);

    /* Multiple list positions round to the same thumb pixel. Merely
     * clicking the thumb must not round the viewport to a different row. */
    int grab = 158 + 3 * view.rows() + 4;
    move(right - 8, grab);
    draw();
    auto after_wheel = display;
    assert(click(right - 8, grab));
    draw();
    assert(display == after_wheel);
    assert(click(100, 164) && s.selected == 3);
    assert(key(SDLK_HOME));
    move(0, 0);
    draw();

    assert(click(160, 200, SDL_BUTTON_WHEELDOWN) && s.selected == 0);
    assert(draw() > 0);
    move(160, 199);
    assert(draw() == 0);
    move(160, 180);
    assert(draw() > 0);

    for (int i = 0; i < 20; ++i)
    {
        assert(click(160, 200, SDL_BUTTON_WHEELDOWN));
    }

    assert(s.selected == 0 && draw() > 0 && !draw());
    assert(click(160, 200, SDL_BUTTON_WHEELDOWN));
    draw();
    assert(settle() > 1);
    assert(click(100, 164) && s.selected == s.files.count - view.rows());
    draw();
    assert(key(SDLK_HOME) && s.selected == 0);
    draw();

    assert(click(160, 200, SDL_BUTTON_WHEELDOWN) && s.selected == 0);
    assert(draw() > 0);
    assert(key(SDLK_HOME) && s.selected == 0 && draw() > 0);
    assert(click(160, 200, SDL_BUTTON_WHEELDOWN) && s.selected == 0);
    draw();
    assert(click(160, 200, SDL_BUTTON_WHEELUP) && s.selected == 0);
    move(0, 0);
    draw();

    key(SDLK_DOWN);
    size_t selection = draw();
    assert(selection > 0 && selection < display.size() / 3);

    strcpy(s.files.path, "/share/music/collections/中文文件夹/とても長いディレクトリ名/练习曲/ピアノと星空");
    ++s.revision;
    draw();

    key(SDLK_END);
    draw();
    key(SDLK_HOME);
    draw();

    s.error = "Cannot open MIDI file";
    assert(draw() < display.size() / 10);
    key(SDLK_UP);
    draw();

    char dir[] = "/tmp/NavyMusicPlayer-view-XXXXXX";
    assert(mkdtemp(dir));

    /* A folder with only ".." keeps its empty-folder caption during a
     * short pull. There are no other pixels below the first row. */
    s.start(dir);
    move(0, 0);
    draw();
    assert(s.files.count == 1 && s.files.entries[0].directory);
    auto has_caption = [&]()
    {
        auto first = display.begin() + 188 * scale * w;
        auto end = display.begin() + bottom * scale * w;
        return std::any_of(first, end, [](uint32_t pixel) { return pixel != display[0]; });
    };

    assert(has_caption() && button(SDL_MOUSEBUTTONDOWN, 80, 180));
    move(80, 200, true);
    assert(draw() && has_caption());
    assert(button(SDL_MOUSEBUTTONUP, 80, 200));
    move(0, 0);
    draw();
    assert(settle() > 1 && has_caption());

    /* Real folder membership determines which icon animates. This small
     * score has no note events, so no channel meter can cause a redraw. */
    char path[MUSIC_PATH_MAX];
    assert(music_path(path, dir, "Silent.mid"));
    FILE *file = fopen(path, "wb");
    assert(file && fwrite(silent_track, 1, sizeof(silent_track), file) == sizeof(silent_track));
    assert(!fclose(file));

    s.start(path);
    assert(s.player.score && s.selected == 1 && !strcmp(s.title(), "Silent.mid"));
    assert(!unlink(path));
    s.error = nullptr;
    s.player.state = PLAYING;
    draw();
    std::vector<uint32_t> previous = display;

    /* The empty space below a short playlist is draggable too. Losing
     * capture must release the stretch without changing playback. */
    assert(s.files.count == 2 && button(SDL_MOUSEBUTTONDOWN, 80, 201));
    move(80, 217, true);
    assert(draw() && display != previous && view.cursor() == FRAMEBUFFER_CURSOR_GRABBING);
    move(0, 0);
    draw();
    assert(settle() > 1 && display == previous && s.selected == 1 && s.player.state == PLAYING);

    s.player.position = MIDI_SECOND / 4;
    assert(draw() == (size_t)(w * scale * 12) && previous != display);
    assert(!draw());

    move(40, 188);
    assert(draw());
    s.player.position = MIDI_SECOND / 3;
    assert(draw() == (size_t)(w * scale * 12));
    key(SDLK_UP);
    draw();
    move(0, 0);
    draw();
    s.player.position = MIDI_SECOND / 2;
    assert(draw() && !draw());

    s.player.state = PAUSED;
    assert(draw() && !draw());

    /* A WAV uses two read-only output meters. Switching source must
     * invalidate the 16 old channel labels and all of their hit boxes. */
    s.player.muted_channels = 8;
    assert(music_path(path, dir, "Test.WAV"));
    save_wav(path);
    s.start(path);
    assert(!unlink(path));
    assert(!s.player.score && s.player.duration);
    s.error = nullptr;
    assert(key(SDLK_D) && key(SDLK_B) && s.player.model == SYNTH_MODEL_SC88PRO);
    move(right - 95, 42);
    assert(draw() && view.cursor() == FRAMEBUFFER_CURSOR_ARROW);
    assert(click(right - 95, 42) && click(right - 143, 58));
    assert(key(SDLK_C) && s.player.muted_channels == 8);
    s.player.level[0] = 100;
    assert(draw() && !draw());
    assert(click(right / 2, 88));
    assert(s.player.state == PAUSED && s.player.position && s.player.position < s.player.duration);
    draw();
    assert(music_path(path, dir, "Test.FlAc"));
    save_flac(path);
    s.start(path);
    assert(!unlink(path) && !rmdir(dir));
    assert(s.player.pcm && s.player.pcm->format == MUSIC_FLAC);
    s.error = nullptr;
    assert(draw() && !draw());
    assert(click(right / 2, 88) && s.player.state == PAUSED);
    assert(s.player.position && s.player.position < s.player.duration);
    draw();
    assert(!click(right - 17, 14));

    printf("NavyMusicPlayer %dx%d, refreshed pixels: meters + time %zu, selection %zu, full %zu\n", w, h, active, selection, display.size());
    SDL_FreeSurface(surface);
}

int main()
{
    check_display(380, 240, 1);
    check_display(398, 282, 1);
    check_display(400, 300, 1);
    check_display(760, 480, 2);
    check_display(798, 582, 2);
    check_display(799, 583, 2);
    check_display(800, 600, 2);
    puts("MIDI/WAV/FLAC display, scrollbar, rebound and incremental rendering passed");
}
