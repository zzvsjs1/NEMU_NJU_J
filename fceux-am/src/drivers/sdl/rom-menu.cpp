#include "rom-menu.h"
#include "../../config.h"

#ifdef HAS_GUI
#include <am.h>
#include <klib-macros.h>
#include "../../types.h"
#include "../../drawing.h"
#include "rom-catalogue.h"

namespace
{
const int row_height = 12;
const int menu_width = 256;
const int max_scale = 2;

// A single row suffices for drawing and for clearing the menu before gameplay.
// This keeps the port independent of the screen's framebuffer size and allocator.
uint32 pixels[menu_width * row_height * max_scale * max_scale];

struct Menu
{
    int x, y, width, height, scale;
    int rows;
    bool show_controls;
};

void DrawRow(const Menu &menu, int row, const char *text, uint32 background, uint32 foreground)
{
    int height = row_height * menu.scale;
    int top = row * height;
    if (height > menu.height - top)
        height = menu.height - top;

    for (int i = 0; i < menu.width * height; i++)
        pixels[i] = background;

    int x = 3 * menu.scale;
    while (*text)
    {
        unsigned char ch = *text++;
        // The port has an ASCII font. Keep a UTF-8 character to one placeholder.
        if (ch < 32 || ch > 126)
        {
            while ((static_cast<unsigned char>(*text) & 0xc0) == 0x80)
                text++;
            ch = '?';
        }

        const uint8 *glyph = GetFont6x7Glyph(ch);
        int advance = glyph[0] * menu.scale;
        if (x + advance > menu.width)
            break;

        for (int y = 2 * menu.scale; y < 9 * menu.scale && y < height; y++)
        {
            uint8 bits = glyph[1 + y / menu.scale - 2];
            for (int dx = 0; dx < advance; dx++)
                if (bits & (0x80 >> (dx / menu.scale)))
                    pixels[y * menu.width + x + dx] = foreground;
        }
        x += advance;
    }

    io_write(AM_GPU_FBDRAW, menu.x, menu.y + top, pixels, menu.width, height, top + height == menu.height);
}

void DrawMenu(const Menu &menu, int selected)
{
    int row = 0;
    if (menu.show_controls)
        DrawRow(menu, row++, "Select ROM", 0x192b3b, 0xffffff);

    int first = selected / menu.rows * menu.rows;
    for (int i = 0; i < menu.rows; i++)
    {
        int index = first + i;
        const char *name = index < rom_count ? rom_names[index] : "";
        if (!rom_count)
            name = "No .nes files in nes/rom/";
        bool highlight = index == selected && rom_count > 0;
        DrawRow(menu, row++, name, highlight ? 0x92d9ec : 0x101a25, highlight ? 0x102535 : 0xffffff);
    }

    if (menu.show_controls)
        DrawRow(menu, row, "Up/Down: select   Enter: play   Esc: exit", 0x192b3b, 0xc5d7de);
}
}

const char *SelectRom()
{
    AM_GPU_CONFIG_T gpu = io_read(AM_GPU_CONFIG);
    if (!gpu.present || gpu.width <= 0 || gpu.height <= 0)
    {
        printf("ROM menu requires a display. Pass a ROM name to start directly.\n");
        return NULL;
    }

    Menu menu = {};
    menu.scale = gpu.width >= menu_width * max_scale && gpu.height >= NES_BASE_HEIGHT ? max_scale : 1;
    menu.width = gpu.width < menu_width * menu.scale ? gpu.width : menu_width * menu.scale;
    int available = gpu.height / (row_height * menu.scale);
    menu.show_controls = available >= 3;
    int slots = available - (menu.show_controls ? 2 : 0);
    menu.rows = rom_count < slots ? rom_count : slots;
    if (menu.rows < 1)
        menu.rows = 1;
    menu.height = (menu.rows + (menu.show_controls ? 2 : 0)) * row_height * menu.scale;
    if (menu.height > gpu.height)
        menu.height = gpu.height;
    menu.x = (gpu.width - menu.width) / 2;
    menu.y = (gpu.height - menu.height) / 2;

    int selected = 0;
    DrawMenu(menu, selected);
    const char *choice = NULL;
    for (;;)
    {
        AM_INPUT_KEYBRD_T key = io_read(AM_INPUT_KEYBRD);
        if (!key.keydown)
            continue;

        if (key.keycode == AM_KEY_ESCAPE || key.keycode == AM_KEY_Q)
            break;
        if (key.keycode == AM_KEY_RETURN && rom_count)
        {
            choice = rom_names[selected];
            break;
        }

        if (key.keycode == AM_KEY_UP && selected > 0)
            selected--;
        else if (key.keycode == AM_KEY_DOWN && selected + 1 < rom_count)
            selected++;
        else
            continue;

        DrawMenu(menu, selected);
    }

    int row_count = menu.rows + (menu.show_controls ? 2 : 0);
    for (int row = 0; row < row_count; row++)
        DrawRow(menu, row, "", 0, 0);
    return choice;
}
#endif
