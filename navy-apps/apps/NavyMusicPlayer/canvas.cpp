#include "canvas.h"
#include <assert.h>
#include <stdlib.h>

extern "C" const uint8_t navy_music_player_font[];
extern "C" const uint8_t navy_music_player_unicode[];

namespace
{
/* Pixels are 0x00RRGGBB. With green masked out, red and blue each have
 * eight spare bits for the weighted sum. The weights add to 256, so a
 * shift divides both sums by 256 without mixing the two components. */
uint32_t blend(uint32_t bg, uint32_t fg, unsigned alpha)
{
    constexpr uint32_t red_blue = 0xff00ff, green = 0x00ff00;
    uint32_t rb = (bg & red_blue) * (256 - alpha) + (fg & red_blue) * alpha;
    uint32_t g = (bg & green) * (256 - alpha) + (fg & green) * alpha;
    return ((rb >> 8) & red_blue) | ((g >> 8) & green);
}

/* Shape coverage is in sixteenths, from transparent (0) to opaque (16). */
uint32_t mix(uint32_t bg, uint32_t fg, unsigned alpha)
{
    return blend(bg, fg, alpha * 16);
}

void fill(uint32_t *dst, int n, uint32_t colour)
{
    for (int i = 0; i < n; ++i)
    {
        dst[i] = colour;
    }
}

/* Native filesystems can supply arbitrary bytes. Consume a single byte on
 * malformed input so a broken prefix cannot hide the following filename. */
uint32_t next_codepoint(const char *&str)
{
    uint8_t lead = *str++;

    if (lead < 0x80)
    {
        return lead;
    }

    /* Multibyte UTF-8 starts at C2 (C0/C1 would be overlong) and stops
     * at F4, the prefix containing the last Unicode scalar U+10FFFF. */
    if (lead < 0xc2 || lead > 0xf4)
    {
        return '?';
    }

    /* Each 10xxxxxx continuation adds six bits. The lead byte contributes
     * five, four or three bits for one, two or three continuations. */
    constexpr uint8_t prefix_mask = 0xc0, continuation = 0x80, payload = 0x3f;
    constexpr uint8_t three_byte_start = 0xe0, four_byte_start = 0xf0;
    int n = lead < three_byte_start ? 1 : lead < four_byte_start ? 2 : 3;
    uint32_t code = lead & (payload >> n);

    for (int i = 0; i < n; ++i)
    {
        uint8_t byte = str[i];

        if ((byte & prefix_mask) != continuation)
        {
            return '?';
        }

        code = (code << 6) | (byte & payload);
    }

    /* The C2 check above already rules out overlong two-byte encodings. */
    bool overlong = (n == 2 && code < 0x800) || (n == 3 && code < 0x10000);
    bool surrogate = code >= 0xd800 && code <= 0xdfff;
    constexpr uint32_t max_codepoint = 0x10ffff;

    if (overlong || surrogate || code > max_codepoint)
    {
        return '?';
    }

    str += n;
    return code;
}

/* assets/pack.c emits one seven-byte record per printable ASCII character
 * in each face. The offset is absolute and little-endian, both bearings signed. */
enum AsciiField
{
    OffsetLow,
    OffsetHigh,
    BitmapWidth,
    BitmapHeight,
    BearingX,
    BearingY,
    Advance,
    AsciiRecordBytes
};

const uint8_t *ascii(int face, int code)
{
    constexpr int characters = '~' - ' ' + 1;
    return navy_music_player_font + AsciiRecordBytes * (characters * face + code - ' ');
}

/* assets/pack-unicode.c stores a 16-bit slot per Basic Multilingual Plane
 * code point. A non-zero slot is a one-based index into the records that
 * follow. Each record has a one-byte advance and a 16x16 two-bit mask. */
constexpr int bmp_slots = 1 << 16;
constexpr int cell_side = 16, cell_stride = cell_side / 4;
constexpr int cell_bytes = 1 + cell_side * cell_stride;

struct Glyph
{
    const uint8_t *data;
    int advance;
    int cell; // Zero selects the ASCII metrics record, otherwise data points to the mask.
};

Glyph next_glyph(const char *&str, int face)
{
    uint32_t code = next_codepoint(str);

    /* The Unicode atlas starts after the C1 controls at U+00A0. */
    if (code >= 0xa0 && code < bmp_slots)
    {
        const uint8_t *slot = navy_music_player_unicode + code * 2;
        unsigned index = slot[0] + 256 * slot[1];

        if (index)
        {
            const uint8_t *record = navy_music_player_unicode + bmp_slots * 2 + (index - 1) * cell_bytes;
            constexpr int sizes[] = {10, 12, 13, 16, 18, 22};
            int cell = sizes[face];
            return {record + 1, (record[0] * cell + cell_side / 2) / cell_side, cell};
        }
    }

    const uint8_t *data = ascii(face, code >= ' ' && code <= '~' ? code : '?');
    return {data, data[Advance], 0};
}

int pixels(const char *str, int face)
{
    int n = 0;

    while (*str)
    {
        n += next_glyph(str, face).advance;
    }

    return n;
}

int coverage(const uint8_t *src, int x)
{
    /* Four pixels per byte, leftmost pixel in the low two bits. */
    return (src[x / 4] >> ((x & 3) * 2)) & 3;
}

/* Map the destination pixel centre (pixel + 0.5) into source coordinates
 * with four fractional bits. Clamp to the last centre so interpolation
 * never needs a neighbour outside the mask. */
int cell_coord(int pixel, int size)
{
    constexpr int scale = cell_side * 16, last = (cell_side - 1) * 16;
    int position = (pixel * scale + scale / 2) / size - 8;
    return position < 0 ? 0 : position > last ? last : position;
}

int sample_row(const uint8_t *src, int u)
{
    int x = u >> 4, fraction = u & 15;
    int first = coverage(src, x);
    return fraction ? first * (16 - fraction) + coverage(src, x + 1) * fraction : first * 16;
}
} // namespace

Canvas::Canvas(SDL_Surface *surface)
    : screen(surface), unit(surface->w >= 2 * min_width && surface->h >= 2 * min_height ? 2 : 1), w(surface->w / unit), h(surface->h / unit),
      normal(unit == 2 ? Body : Small), small(unit == 2 ? Label : Tiny), title(unit == 2 ? Title : Body)
{
    assert(surface->format->BitsPerPixel == 32 && surface->pitch % 4 == 0);
}

void Canvas::present(int y, int height)
{
    int end = strip_end(y + height);
    SDL_UpdateRect(screen, 0, y * unit, screen->w, end - y * unit);
}

void Canvas::rect(int x, int y, int width, int height, uint32_t colour, int radius)
{
    if (width <= 0 || height <= 0)
    {
        return;
    }

    assert(x >= 0 && y >= 0 && x + width <= w && y + height <= h);

    x *= unit;
    y *= unit;
    width = width == w ? screen->w : width * unit;
    height = height == h ? screen->h : height * unit;

    int r = radius * unit;

    if (r * 2 > width)
    {
        r = width / 2;
    }

    if (r * 2 > height)
    {
        r = height / 2;
    }

    for (int i = r; i < height - r; ++i)
    {
        if (visible(y + i))
        {
            fill(row(y + i) + x, width, colour);
        }
    }

    /* Mirror one corner into all four. Doubled coordinates put pixel centres
     * on odd integers. The squared radii (2r +/- 1)^2 differ by 8r, so
     * multiplying the distance from the outer edge by 2/r gives 0..16. */
    for (int i = 0; i < r; ++i)
    {
        uint32_t *a = visible(y + i) ? row(y + i) + x : nullptr;
        uint32_t *b = visible(y + height - 1 - i) ? row(y + height - 1 - i) + x : nullptr;
        int dy = 2 * (r - i) - 1;
        int j = 0;

        for (; j < r; ++j)
        {
            int dx = 2 * (r - j) - 1;
            int alpha = ((2 * r + 1) * (2 * r + 1) - dx * dx - dy * dy) * 2 / r;

            if (alpha >= 16)
            {
                break;
            }

            if (alpha <= 0)
            {
                continue;
            }

            int other = width - j - 1;
            if (a)
            {
                a[j] = mix(a[j], colour, alpha);
                a[other] = mix(a[other], colour, alpha);
            }

            if (b)
            {
                b[j] = mix(b[j], colour, alpha);
                b[other] = mix(b[other], colour, alpha);
            }
        }

        if (a)
        {
            fill(a + j, width - j * 2, colour);
        }

        if (b)
        {
            fill(b + j, width - j * 2, colour);
        }
    }
}

/* Icons use short, one-unit strokes with fractional edge coverage. */
void Canvas::line(int x1, int y1, int x2, int y2, uint32_t colour)
{
    int dx = x2 - x1, dy = y2 - y1;

    if (!dx || !dy)
    {
        rect(dx < 0 ? x2 : x1, dy < 0 ? y2 : y1, abs(dx) + 1, abs(dy) + 1, colour);
        return;
    }

    bool steep = abs(dy) > abs(dx);
    int n = (steep ? abs(dy) : abs(dx)) * unit;

    /* Step one physical pixel on the longer axis. The low four bits of v
     * split the stroke's coverage between its two outside edges. */
    for (int i = 0; i <= n; ++i)
    {
        int u = (steep ? y1 : x1) * unit + ((steep ? dy : dx) < 0 ? -i : i);
        int v = (steep ? x1 : y1) * unit * 16 + (steep ? dx : dy) * unit * i * 16 / n;

        for (int j = 0; j <= unit; ++j)
        {
            int t = (v >> 4) + j;
            if (!visible(steep ? u : t))
            {
                continue;
            }

            uint32_t *out = steep ? row(u) + t : row(t) + u;
            int a = j == 0 ? 16 - (v & 15) : j == unit ? v & 15 : 16;
            *out = mix(*out, colour, a);
        }
    }
}

void Canvas::triangle(int x, int y, int size, int direction, uint32_t colour)
{
    int r = size * unit;

    for (int dy = 0; dy < r; ++dy)
    {
        /* Measure the width in sixteenths of a pixel. A slope of 14/16
         * gives the play icon a nearly equilateral profile. */
        int extent = (r * 2 - 1 - 2 * dy) * 14;

        for (int j = 0; j * 16 < extent; ++j)
        {
            int px = x * unit + direction * (j - r * 3 / 4);
            unsigned a = extent - j * 16;

            if (a > 16)
            {
                a = 16;
            }

            uint32_t *upper = row(y * unit - 1 - dy) + px;
            uint32_t *lower = row(y * unit + dy) + px;
            *upper = mix(*upper, colour, a);
            *lower = mix(*lower, colour, a);
        }
    }
}

void Canvas::refresh(int x, int y, uint32_t colour)
{
    int r = 4 * unit;

    for (int dy = -r - 1; dy <= r + 1; ++dy)
    {
        uint32_t *out = row(y * unit + dy) + x * unit;

        for (int dx = -r - 1; dx <= r + 1; ++dx)
        {
            if (dx < 0 && dy > 0)
            {
                continue;
            }

            int distance = abs(dx * dx + dy * dy - r * r);
            int a = (unit + 1) * 8 - distance * 8 / r;

            if (a > 0)
            {
                out[dx] = mix(out[dx], colour, a > 16 ? 16 : a);
            }
        }
    }

    line(x - 6, y - 2, x - 4, y, colour);
    line(x - 4, y, x - 2, y - 2, colour);
}

int Canvas::width(const char *str, Face face) const
{
    return (pixels(str, face) + unit - 1) / unit;
}

const char *Canvas::suffix(const char *str, Face face, int limit) const
{
    int remaining = pixels(str, face);

    while (*str && remaining > limit * unit)
    {
        remaining -= next_glyph(str, face).advance;
    }

    return str;
}

void Canvas::unicode_cell(int left, int top, const uint8_t *mask, int advance, int size, uint32_t colour)
{
    assert(left >= 0 && left + advance <= screen->w && top >= 0 && top + size <= screen->h);

    for (int y = 0; y < size; ++y)
    {
        if (!visible(top + y))
        {
            continue;
        }

        uint32_t *out = row(top + y) + left;
        int v = cell_coord(y, size), fraction = v & 15;
        const uint8_t *src = mask + cell_stride * (v >> 4);

        for (int x = 0; x < advance; ++x)
        {
            /* A native-size cell needs no interpolation. Otherwise the two
             * axes contribute 16 x 16 in total weight. Dividing by the
             * maximum coverage (3) with rounding gives alpha in [0,256]. */
            int alpha;

            if (size == cell_side)
            {
                alpha = (coverage(src, x) * 256 + 1) / 3;
            }
            else
            {
                int u = cell_coord(x, size);
                int sum = sample_row(src, u) * (16 - fraction);

                if (fraction)
                {
                    sum += sample_row(src + cell_stride, u) * fraction;
                }

                alpha = (sum + 1) / 3;
            }

            if (alpha)
            {
                out[x] = blend(out[x], colour, alpha);
            }
        }
    }
}

void Canvas::text(int x, int cy, const char *str, uint32_t colour, Face face, int limit, bool centre)
{
    /* Use the capital H to centre the baseline consistently across strings. */
    int left = x * unit, right = left + limit * unit;
    int baseline = cy * unit + (ascii(face, 'H')[BearingY] + 1) / 2;
    int length = pixels(str, face);
    bool clip = length > right - left;

    if (centre && !clip)
    {
        left += (right - left - length) / 2;
    }

    int cutoff = right - (clip ? pixels("...", face) : 0);

    while (*str)
    {
        Glyph glyph = next_glyph(str, face);

        if (left + glyph.advance > cutoff)
        {
            if (!clip)
            {
                break;
            }

            str = "...";
            cutoff = right;
            clip = false;
            continue;
        }

        const uint8_t *g = glyph.data;

        if (glyph.cell)
        {
            unicode_cell(left, cy * unit - glyph.cell / 2, g, glyph.advance, glyph.cell, colour);
            left += glyph.advance;
            continue;
        }

        const uint8_t *bitmap = navy_music_player_font + g[OffsetLow] + 256 * g[OffsetHigh];
        int x0 = left + (int8_t)g[BearingX], y0 = baseline - (int8_t)g[BearingY];
        assert(x0 >= 0 && x0 + g[BitmapWidth] <= screen->w && y0 >= 0 && y0 + g[BitmapHeight] <= screen->h);

        /* ASCII coverage runs continuously across rows, low nibble first.
         * The maximum nibble denotes fully opaque ink. */
        int index = 0;

        for (int j = 0; j < g[BitmapHeight]; ++j)
        {
            if (!visible(y0 + j))
            {
                index += g[BitmapWidth];
                continue;
            }

            uint32_t *out = row(y0 + j) + x0;

            for (int i = 0; i < g[BitmapWidth]; ++i, ++index)
            {
                unsigned a = (bitmap[index >> 1] >> (4 * (index & 1))) & 15;

                if (a)
                {
                    out[i] = a == 15 ? colour : mix(out[i], colour, a);
                }
            }
        }

        left += glyph.advance;
    }
}

/* Draw the static cover on a full repaint. Normalise both display sizes
 * to the same 128x128 grid and paint the landscape from back to front. */
void Canvas::artwork(int x, int y)
{
    constexpr uint32_t sky_top = 0x6354de, sky_base = 0xff9879, sunlight = 0xffe1af;
    constexpr uint32_t far_peaks = 0x98568f, near_peaks = 0x674497;
    constexpr uint32_t water_top = 0xe28ba7, water_base = 0x5747ad, reflection = 0xffc09c;
    constexpr uint32_t shoreline = 0x392f73, foreground = 0x292454;

    constexpr int grid = 128, edge = grid - 1, corner = 18, horizon = 85;
    constexpr int sun_x = 81, sun_y = 49, core_squared = 21 * 21, halo_squared = 23 * 23;
    const int size = 44 * unit;

    for (int j = 0; j < size; ++j)
    {
        uint32_t *out = row(y * unit + j) + x * unit;
        int v = j * grid / size;
        uint32_t sky = blend(sky_top, sky_base, v < 80 ? v * 256 / 80 : 256);

        for (int i = 0; i < size; ++i)
        {
            int u = i * grid / size;
            int dx = corner - (u < grid / 2 ? u : edge - u);
            int dy = corner - (v < grid / 2 ? v : edge - v);

            if (dx > 0 && dy > 0 && dx * dx + dy * dy > corner * corner)
            {
                continue;
            }

            uint32_t c = sky;
            int sun = (u - sun_x) * (u - sun_x) + (v - sun_y) * (v - sun_y);

            if (sun < halo_squared)
            {
                c = blend(c, sunlight, sun < core_squared ? 256 : (halo_squared - sun) * 256 / (halo_squared - core_squared));
            }

            if (v > 55 + abs(39 - u) / 2 || v > 58 + abs(116 - u) / 3)
            {
                c = far_peaks;
            }

            if (v > 53 + u * 2 / 3 || v > 50 + (edge - u) * 3 / 5)
            {
                c = near_peaks;
            }

            if (v > horizon)
            {
                c = blend(water_top, water_base, (v - horizon) * 256 / (edge - horizon));

                if ((v % 6 < 2) && abs(u - sun_x) < 18 - (v - horizon) / 3)
                {
                    c = reflection;
                }
            }

            if (v > 74 + u / 2 + u * u / 150 || v > 86 + (edge - u) / 2)
            {
                c = shoreline;
            }

            if (v > 94 + u / 3 || v > 108 + (edge - u) / 4)
            {
                c = foreground;
            }

            out[i] = c;
        }
    }
}
