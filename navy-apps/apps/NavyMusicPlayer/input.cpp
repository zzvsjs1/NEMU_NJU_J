#include "view.h"
#include <sys/framebuffer.h>
#include <stdlib.h>

bool View::in_list(int x, int y) const
{
    return x >= 10 && x < w - 12 && y >= list_y && y < list_y + list_height();
}

View::Target View::hit(const Session &s) const
{
    const int x = mouse_x / unit, y = mouse_y / unit;

    for (int i = 0; i < count; ++i)
    {
        const Button &b = buttons[i];

        if (b.action.area == ChannelHeading && (s.player.pcm || (b.action.value == SDLK_B && player_channels(&s.player) == MIDI_CHANNEL_COUNT)))
        {
            continue;
        }

        if (x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height && (!s.help || b.action.area == TitleBar))
        {
            return b.action;
        }
    }

    if (s.help)
    {
        return {};
    }

    if (!s.player.pcm && x >= meter_x() && x < w - meter_right && y >= 48 && y < 81)
    {
        return {Meter, s.meter_base + (x - meter_x()) / meter_step};
    }

    if (s.player.duration && x >= seek_margin - 4 && x <= w - seek_margin + 4 && y >= seek_y - 6 && y <= seek_y + 6)
    {
        return {SeekBar};
    }

    if (x >= w - 12 && x < w && y >= list_y && y < list_y + list_height() && scroll_limit(s))
    {
        return {ScrollBar};
    }

    if (s.files.count && in_list(x, y))
    {
        /* Keep a moving row from flashing under the pointer or opening
         * on a second press. The gap and unused rows are draggable too. */
        int index = (y - list_y + scroll_y) / row_h;

        if (list_offset() != scroll_y || index >= s.files.count)
        {
            return {ListDrag};
        }

        return {ListRow, index};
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

int View::scroll_limit(const Session &s) const
{
    return s.files.count > rows() ? (s.files.count - rows()) * row_h : 0;
}

int View::list_offset() const
{
    if (!pull)
    {
        return scroll_y;
    }

    /* Follow about half the initial travel. Resistance increases with
     * distance and keeps the gap smaller than the viewport. */
    int height = list_height();
    return scroll_y - (int64_t)height * pull / (2 * height + abs(pull));
}

View::Thumb View::thumb(const Session &s) const
{
    int limit = scroll_limit(s);
    int height = list_height();

    if (!limit)
    {
        return {list_y, height};
    }

    int size = height * rows() / s.files.count;

    if (size < 12)
    {
        size = 12;
    }

    int offset = ((int64_t)scroll_y * (height - size) + limit / 2) / limit;
    return {list_y + offset, size};
}

void View::scroll_to(const Session &s, int position, bool elastic)
{
    int limit = scroll_limit(s);
    scroll_y = position < 0 ? 0 : position > limit ? limit : position;

    initial_pull = pull = elastic ? scroll_y - position : 0;
    rebound_ms = 0;
}

void View::drag_list(const Session &s)
{
    int y = mouse_y / unit;
    int delta = y - press_y;

    if (pressed.area == ListRow && abs(delta) >= 4)
    {
        pressed = {ListDrag};
    }

    if (pressed.area == ListDrag)
    {
        scroll_to(s, press_scroll - delta, true);
    }
    else if (pressed.area == ScrollBar)
    {
        /* Many offsets map to a single thumb pixel in a large folder.
         * Keep an unmoved grab exact. A click on the rail centres the thumb. */
        if (delta == 0 && thumb_grab >= 0)
        {
            scroll_to(s, press_scroll);
            return;
        }

        int height = thumb(s).height;
        int travel = list_height() - height;
        int offset = y - list_y - (thumb_grab >= 0 ? thumb_grab : height / 2);

        if (travel > 0)
        {
            offset = offset < 0 ? 0 : offset > travel ? travel : offset;
            scroll_to(s, ((int64_t)offset * scroll_limit(s) + travel / 2) / travel);
        }
    }
}

bool View::animate(uint32_t elapsed_ms)
{
    if (!pull || pressed.area == ListDrag || !elapsed_ms)
    {
        return false;
    }

    /* Evaluate smoothstep from the original pull, not the rounded previous
     * frame. A slow renderer skips intermediate positions without making
     * the return take longer or queuing work for the audio loop. */
    constexpr int duration = 240;
    int previous = list_offset();

    if (elapsed_ms >= duration - rebound_ms)
    {
        pull = 0;
    }
    else
    {
        rebound_ms += elapsed_ms;
        int t = duration - rebound_ms;
        pull = (int64_t)initial_pull * t * t * (3 * duration - 2 * t) / (duration * duration * duration);
    }

    return previous != list_offset();
}

void View::cancel_press()
{
    pressed = {};
    held_button = 0;
}

uint32_t View::cursor() const
{
    if (pressed.area == SeekBar || pressed.area == ScrollBar || pressed.area == ListDrag)
    {
        return FRAMEBUFFER_CURSOR_GRABBING;
    }

    if (hover.area == SeekBar || hover.area == ScrollBar || hover.area == ListDrag)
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

    /* The last motion and button-up may be coalesced into a single event. */
    drag_list(s);
    const Target action = pressed;
    cancel_press();

    if (action.area == ScrollBar || action.area == ListDrag)
    {
        return true;
    }

    if (action.area == SeekBar)
    {
        /* Reconstructing MIDI state takes a device restart. The preview
         * never touches it, and a release at the current time is a no-op. */
        uint64_t position = seek_time(s.player);

        if (position != s.player.position)
        {
            s.error = player_seek(&s.player, position);
        }

        return true;
    }

    /* Both ends of a click must belong to the same button, channel or file. */
    if (action.area == Empty || !(action == hit(s)))
    {
        return true;
    }

    if (action.area == Meter)
    {
        uint32_t bit = 1u << action.value;
        uint32_t muted = s.player.muted_channels;

        if (button == SDL_BUTTON_LEFT)
        {
            muted ^= bit;
        }
        else
        {
            /* Solo spans both ports on dual-port devices. Leave any saved
             * port B mutes untouched while using the single-port SC-55. */
            uint32_t mask = s.channel_mask();
            uint32_t solo = mask & ~bit;
            muted = (muted & ~mask) | ((muted & mask) == solo ? 0 : solo);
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

        if (cancel && (pressed.area == ScrollBar || pressed.area == ListDrag))
        {
            scroll_to(s, press_scroll);
        }

        pull = 0;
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
        else if (held_button)
        {
            drag_list(s);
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
            int direction = button == SDL_BUTTON_WHEELUP ? -1 : 1;
            bool at_edge = s.files.count && scroll_y == (direction < 0 ? 0 : scroll_limit(s));

            /* Repeated wheel ticks reinforce the stretch with diminishing
             * travel. Reversing direction resumes ordinary scrolling. */
            int travel = 3 * row_h;

            if (at_edge)
            {
                int previous = -direction * pull;
                travel = row_h + (previous > 0 ? previous / 2 : 0);
            }

            scroll_to(s, scroll_y + direction * travel, at_edge);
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
        press_y = mouse_y / unit;
        /* Re-grabbing a rebound continues from the original pointer travel. */
        press_scroll = action.area == ListDrag ? scroll_y - pull : scroll_y;

        if (action.area == ScrollBar)
        {
            Thumb bar = thumb(s);
            thumb_grab = press_y - bar.y;

            if (thumb_grab < 0 || thumb_grab >= bar.height)
            {
                thumb_grab = -1;
                drag_list(s);
            }
        }
    }

    return true;
}
