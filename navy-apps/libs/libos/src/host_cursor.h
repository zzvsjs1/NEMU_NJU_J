#ifndef NAVY_HOST_CURSOR_H
#define NAVY_HOST_CURSOR_H

#include "../include/sys/framebuffer.h"
#include <SDL2/SDL.h>
#include <stdlib.h>

/* These paths trace the white interior in host pixels. The pointer remains
 * the same size when NEMU scales the guest framebuffer or NWM moves a window. */
typedef struct
{
    float x, y;
} HostCursorPoint;

typedef struct
{
    const HostCursorPoint *points;
    size_t count;
    int hot_x, hot_y;
    SDL_SystemCursor fallback;
} HostCursorPath;

static const HostCursorPoint host_arrow[] = {
    {4, 2}, {18, 15}, {11.5, 15}, {14.5, 21.5}, {11.5, 23}, {8.5, 16}, {4, 20.5},
};

static const HostCursorPoint host_hand[] = {
    {8.5, 14}, {8.5, 4}, {9, 3},     {10, 2.5},   {11, 3},    {11.5, 4},  {11.5, 12}, {12.5, 12}, {12.5, 9},    {13, 8.5},   {14.5, 8.5}, {15, 9},
    {15, 12},  {16, 12}, {16, 10},   {16.5, 9.5}, {18, 9.5},  {18.5, 10}, {18.5, 13}, {19.5, 13}, {19.5, 11.5}, {20, 11},    {21, 11},    {22, 12},
    {22, 16},  {21, 19}, {19.5, 21}, {19.5, 22},  {10.5, 22}, {10.5, 21}, {8, 18.5},  {3.5, 13},  {3.5, 12},    {4.5, 11.5}, {5.5, 11.5},
};

static const HostCursorPoint host_grab[] = {
    {8, 14},   {6, 6.5},     {6.5, 5.5}, {7.5, 5},   {8.5, 5.5},  {10.5, 12}, {11.5, 11.5}, {11, 4},      {11.5, 3},  {12.5, 2.5}, {13.5, 3},
    {14, 4},   {14, 11.5},   {15, 11.5}, {16.5, 5},  {17.5, 4.5}, {18.5, 5},  {19, 6},      {17.5, 12.5}, {18.5, 13}, {21, 8.5},   {22, 8.5},
    {23, 9.5}, {20.5, 17.5}, {18.5, 21}, {18.5, 22}, {10, 22},    {10, 21},   {7, 18.5},    {3, 13.5},    {3, 12.5},  {4, 11.5},   {5, 11.5},
};

static const HostCursorPoint host_grabbing[] = {
    {7, 11.5},  {7, 8.5}, {8, 7.5}, {9.5, 7.5}, {10, 8.5}, {10, 11.5}, {11, 11.5}, {11, 7},   {12, 6},     {13.5, 6},  {14, 7},      {14, 11},
    {15, 11},   {15, 8},  {16, 7},  {17.5, 7},  {18, 8},   {18, 12},   {19, 12},   {19, 9.5}, {20, 9},     {21, 9.5},  {21.5, 10.5}, {21.5, 16},
    {19, 20.5}, {19, 22}, {10, 22}, {10, 20.5}, {7, 18.5}, {4, 15},    {4, 13.5},  {5, 12.5}, {6.5, 12.5}, {10, 14.5}, {10.5, 13.5},
};

/* Squared distance to the filled path, capped at the shadow radius. The
 * even-odd test handles the narrow gaps between fingers without extra masks. */
static float host_cursor_distance2(const HostCursorPath *path, float x, float y)
{
    float nearest = 6.25f;
    int inside = 0;
    HostCursorPoint a = path->points[path->count - 1];

    for (size_t i = 0; i < path->count; ++i)
    {
        HostCursorPoint b = path->points[i];
        float dx = b.x - a.x, dy = b.y - a.y;
        float u = x - a.x, v = y - a.y;

        if ((a.y > y) != (b.y > y) && u < dx * v / dy)
        {
            inside = !inside;
        }

        float t = (u * dx + v * dy) / (dx * dx + dy * dy);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        u -= t * dx;
        v -= t * dy;
        float distance = u * u + v * v;

        if (distance < nearest)
        {
            nearest = distance;
        }

        a = b;
    }

    return inside ? 0 : nearest;
}

static SDL_Cursor *host_create_cursor(const HostCursorPath *path)
{
    const int size = 26, scale = 4, samples = scale * scale;
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_ARGB8888);

    if (!surface)
    {
        return NULL;
    }

    for (int y = 0; y < size; ++y)
    {
        uint32_t *row = (uint32_t *)((uint8_t *)surface->pixels + y * surface->pitch);

        for (int x = 0; x < size; ++x)
        {
            int white = 0, covered = 0;

            for (int sy = 0; sy < scale; ++sy)
            {
                for (int sx = 0; sx < scale; ++sx)
                {
                    float d = host_cursor_distance2(path, x + (sx + 0.5f) / scale, y + (sy + 0.5f) / scale);
                    white += d == 0;
                    covered += d <= 1;
                }
            }

            /* A one-pixel black rim surrounds the white fill. Only uncovered
             * samples receive the soft shadow, offset half a pixel right and
             * one pixel down. SDL expects straight alpha, not premultiplied. */
            int shadow = (int)(10 * (6.25f - host_cursor_distance2(path, x, y - 0.5f)));
            int alpha = covered * 255 + (samples - covered) * shadow;
            int grey = alpha ? white * 255 * 255 / alpha : 0;
            /* ARGB8888 stores the opacity in the high byte. Repeat the
             * same intensity in the red, green and blue bytes. */
            const uint32_t opacity = (alpha + samples / 2) / samples;
            const uint32_t intensity = (uint32_t)grey;
            row[x] = (opacity << 24) | (intensity << 16) | (intensity << 8) | intensity;
        }
    }

    SDL_Cursor *cursor = SDL_CreateColorCursor(surface, path->hot_x, path->hot_y);
    SDL_FreeSurface(surface);
    return cursor;
}

static SDL_Cursor *host_cursors[FRAMEBUFFER_CURSOR_COUNT];

static void host_free_cursors(void)
{
    /* SDL's video shutdown may have already freed its entire cursor list. */
    if (!SDL_WasInit(SDL_INIT_VIDEO))
    {
        return;
    }

    SDL_SetCursor(SDL_GetDefaultCursor());

    for (int i = 1; i < FRAMEBUFFER_CURSOR_COUNT; ++i)
    {
        if (host_cursors[i])
        {
            SDL_FreeCursor(host_cursors[i]);
        }
    }
}

static void host_set_cursor(uint32_t shape)
{
    /* In framebuffer ABI order. The two grip states share a palm hotspot
     * so pressing the mouse never shifts the object being dragged. */
#define HOST_CURSOR_PATH(points, x, y, fallback) \
    { \
        points, sizeof(points) / sizeof(points[0]), x, y, fallback \
    }
    static const HostCursorPath paths[] = {
        {NULL, 0, 0, 0, SDL_SYSTEM_CURSOR_ARROW},
        HOST_CURSOR_PATH(host_arrow, 3, 1, SDL_SYSTEM_CURSOR_ARROW),
        HOST_CURSOR_PATH(host_hand, 10, 2, SDL_SYSTEM_CURSOR_HAND),
        HOST_CURSOR_PATH(host_grab, 13, 14, SDL_SYSTEM_CURSOR_HAND),
        HOST_CURSOR_PATH(host_grabbing, 13, 14, SDL_SYSTEM_CURSOR_SIZEALL),
    };
#undef HOST_CURSOR_PATH
    static int registered = 0;

    if (!SDL_WasInit(SDL_INIT_VIDEO) || !SDL_GetDefaultCursor())
    {
        return;
    }

    if (shape == FRAMEBUFFER_CURSOR_DEFAULT || shape >= sizeof(paths) / sizeof(paths[0]))
    {
        SDL_SetCursor(SDL_GetDefaultCursor());
        return;
    }

    if (!registered)
    {
        if (atexit(host_free_cursors) != 0)
        {
            return;
        }

        registered = 1;
    }

    if (!host_cursors[shape])
    {
        host_cursors[shape] = host_create_cursor(&paths[shape]);

        if (!host_cursors[shape])
        {
            host_cursors[shape] = SDL_CreateSystemCursor(paths[shape].fallback);
        }
    }

    SDL_SetCursor(host_cursors[shape] ? host_cursors[shape] : SDL_GetDefaultCursor());
}

#endif
