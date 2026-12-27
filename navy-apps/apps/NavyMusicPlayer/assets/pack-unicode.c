/* Offline rasteriser for the non-ASCII font. Store one size and four
 * coverage levels so the guest can draw filenames without a font engine. */
#include <ft2build.h>
#include FT_FREETYPE_H
#include <stdint.h>
#include <stdio.h>

enum
{
    BMP_SLOTS = 1 << 16,
    SIDE = 16,
    BASELINE = 14,
    ROW_BYTES = SIDE / 4,
    RECORD = 1 + SIDE * ROW_BYTES
};

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        fprintf(stderr, "Usage: %s NotoSansCJKjp-Regular.otf > noto.2bpp\n", argv[0]);
        return 1;
    }

    FT_Library library;
    FT_Face face;

    if (FT_Init_FreeType(&library) || FT_New_Face(library, argv[1], 0, &face) || FT_Set_Pixel_Sizes(face, 0, SIDE))
    {
        return 1;
    }

    /* A little-endian 16-bit index for each BMP code point, with zero
     * reserved for missing glyphs. The first glyph has index one. */
    static uint8_t table[BMP_SLOTS * 2];
    static uint8_t records[BMP_SLOTS][RECORD];
    unsigned count = 0;

    /* The ASCII atlas covers printable characters below U+00A0. Skip
     * control codes so missing characters take the same fallback path. */
    for (unsigned code = 0xa0; code < BMP_SLOTS; ++code)
    {
        FT_UInt index = FT_Get_Char_Index(face, code);

        if (!index)
        {
            continue;
        }

        if (FT_Load_Glyph(face, index, FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT))
        {
            return 1;
        }

        FT_GlyphSlot g = face->glyph;
        FT_Bitmap *bitmap = &g->bitmap;

        if (bitmap->pixel_mode != FT_PIXEL_MODE_GRAY)
        {
            return 1;
        }

        uint8_t *record = records[count++];
        table[2 * code] = count;
        table[2 * code + 1] = count >> 8;

        /* The first byte gives the advance in whole pixels (FreeType uses
         * 26.6 fixed point). Clip ink to that width in the fixed-size cell. */
        int advance = g->advance.x >> 6;
        record[0] = advance > 0 && advance < SIDE ? advance : SIDE;

        /* Reserve the bottom two rows for descenders. */
        int x0 = g->bitmap_left;
        int y0 = BASELINE - g->bitmap_top;

        for (unsigned y = 0; y < bitmap->rows; ++y)
        {
            for (unsigned x = 0; x < bitmap->width; ++x)
            {
                int px = x0 + (int)x, py = y0 + (int)y;

                if (px < 0 || px >= record[0] || py < 0 || py >= SIDE)
                {
                    continue;
                }

                /* Round 0..255 to 0..3 (255 / 3 = 85). Pack four pixels
                 * per byte, leftmost in the low bits, as read by coverage(). */
                unsigned alpha = bitmap->buffer[y * bitmap->pitch + x];
                record[1 + py * ROW_BYTES + px / 4] |= ((alpha + 42) / 85) << (2 * (px % 4));
            }
        }
    }

    FT_Done_Face(face);
    FT_Done_FreeType(library);

    fprintf(stderr, "Packed %u glyphs\n", count);
    return fwrite(table, 1, sizeof(table), stdout) == sizeof(table) && fwrite(records, RECORD, count, stdout) == count ? 0 : 1;
}
