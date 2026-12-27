#include "view.h"
#include <sys/framebuffer.h>

bool View::in_list(int x, int y) const
{
    return x >= 10 && x < w - 12 && y >= list_y && y < list_y + rows() * row_h;
}

View::Target View::hit(const Session &s) const
{
    const int x = mouse_x / unit, y = mouse_y / unit;

    for (int i = 0; i < count; ++i)
    {
        const Button &b = buttons[i];

        if (x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height && (!s.help || b.action.area == TitleBar))
        {
            return b.action;
        }
    }

    if (s.help)
    {
        return {};
    }

    if (x >= meter_x() && x < w - meter_right && y >= 48 && y < 81)
    {
        return {Meter, (x - meter_x()) / meter_step};
    }

    if (s.player.score && x >= seek_margin - 4 && x <= w - seek_margin + 4 && y >= seek_y - 6 && y <= seek_y + 6)
    {
        return {SeekBar};
    }

    if (in_list(x, y))
    {
        int index = top + (y - list_y) / row_h;

        if (index < s.files.count)
        {
            return {ListRow, index};
        }
    }

    return {};
}

int View::seek_offset() const
{
    /* Keep both physical pixels per UI unit on the larger displays. A drag
     * can continue above or below the bar and past either end. */
    int x = mouse_x - seek_margin * unit;
    int width = (w - 2 * seek_margin) * unit;
    return x < 0 ? 0 : x > width ? width : x;
}

uint64_t View::seek_time(const Player &p) const
{
    /* Split the duration before multiplying so long files cannot overflow
     * duration * offset. The remainder preserves the exact right endpoint. */
    uint64_t width = (w - 2 * seek_margin) * unit;
    uint64_t offset = seek_offset();
    return (p.duration / width) * offset + (p.duration % width) * offset / width;
}

void View::scroll(const Session &s, int lines)
{
    int limit = s.files.count > rows() ? s.files.count - rows() : 0;
    int next = top + lines;
    top = next < 0 ? 0 : next > limit ? limit : next;
}

void View::cancel_press()
{
    pressed = {};
    held_button = 0;
}

uint32_t View::cursor() const
{
    if (pressed.area == SeekBar)
    {
        return FRAMEBUFFER_CURSOR_GRABBING;
    }

    if (hover.area == SeekBar)
    {
        return FRAMEBUFFER_CURSOR_GRAB;
    }

    return hover.area == Empty ? FRAMEBUFFER_CURSOR_ARROW : FRAMEBUFFER_CURSOR_HAND;
}

bool View::release(Session &s, int button)
{
    if (button != held_button)
    {
        return true;
    }

    const Target action = pressed;
    cancel_press();

    if (action.area == SeekBar)
    {
        /* Reconstructing SC-55 state takes a device restart. The preview
         * never touches it, and a release at the current time is a no-op. */
        uint64_t position = seek_time(s.player);

        if (position != s.player.position)
        {
            s.error = player_seek(&s.player, position);
        }

        return true;
    }

    /* Only the seek bar captures drags. Other controls activate when both
     * ends of the click belong to the same button, channel or file. */
    if (action.area == Empty || !(action == hit(s)))
    {
        return true;
    }

    if (action.area == Meter)
    {
        uint16_t bit = 1u << action.value;
        uint16_t muted = s.player.muted_channels;
        /* A set bit means muted. Solo mutes all other channels. */
        uint16_t solo = (uint16_t)~bit;

        if (button == SDL_BUTTON_LEFT)
        {
            muted ^= bit;
        }
        else
        {
            muted = muted == solo ? 0 : solo;
        }

        s.error = player_set_muted(&s.player, muted);
        return true;
    }

    if (action.area == ListRow)
    {
        s.selected = action.value;
        return s.key(SDLK_RETURN, rows());
    }

    return s.key(action.value, rows());
}

bool View::input(Session &s, const SDL_Event &e)
{
    /* A directory refresh can reuse the pressed index for a different file
     * between two input events, before the next frame is drawn. */
    if (held_button && s.revision != press_revision)
    {
        cancel_press();
    }

    if (e.type == SDL_KEYDOWN)
    {
        int key = e.key.keysym.sym;
        bool cancel = held_button && key == SDLK_ESCAPE;
        cancel_press();

        if (cancel)
        {
            return true;
        }

        /* Home at the top of a scrolled-away selection still has to bring
         * it back, even when the selected index itself doesn't change. */
        if (!s.help && (key == SDLK_UP || key == SDLK_DOWN || key == SDLK_HOME || key == SDLK_END || key == SDLK_PAGEUP || key == SDLK_PAGEDOWN))
        {
            reveal = true;
        }

        return s.key(key, rows());
    }

    if (e.type == SDL_MOUSEMOTION)
    {
        mouse_x = e.motion.x;
        mouse_y = e.motion.y;

        /* A focus change or a full event pipe may swallow the release. The
         * state attached to this motion is ordered with the other events. */
        if (held_button && !(e.motion.state & SDL_BUTTON(held_button)))
        {
            cancel_press();
        }

        return true;
    }

    if (e.type != SDL_MOUSEBUTTONDOWN && e.type != SDL_MOUSEBUTTONUP)
    {
        return true;
    }

    mouse_x = e.button.x;
    mouse_y = e.button.y;
    int button = e.button.button;

    if (e.type == SDL_MOUSEBUTTONUP)
    {
        return release(s, button);
    }

    if (button == SDL_BUTTON_WHEELUP || button == SDL_BUTTON_WHEELDOWN)
    {
        /* Include the scrollbar and the unused space below the last row. */
        int y = mouse_y / unit;

        if (!s.help && !held_button && y >= list_y && y < h - footer_h)
        {
            scroll(s, button == SDL_BUTTON_WHEELUP ? -3 : 3);
        }

        return true;
    }

    if (held_button && held_button != button)
    {
        return true;
    }

    Target action = hit(s);

    if (button == SDL_BUTTON_LEFT || (button == SDL_BUTTON_RIGHT && action.area == Meter))
    {
        pressed = action;
        held_button = action.area == Empty ? 0 : button;
        press_revision = s.revision;
    }

    return true;
}
