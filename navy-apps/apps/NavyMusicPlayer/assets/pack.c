/* Offline tool. See README.md for the pinned input and regeneration steps.
 * FreeType is not used by the guest, nor needed for a normal Navy build. */
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include <stdio.h>
#include <stdint.h>

/* Each Canvas::Face specifies a physical pixel height and a font weight. */
static const int sizes[][2] = {{10, 600}, {11, 540}, {13, 540}, {15, 520}, {17, 680}, {24, 680}};

enum
{
    GLYPHS_PER_FACE = '~' - ' ' + 1,
    RECORD_BYTES = 7,
    ATLAS_BYTES = 1 << 16
};

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        fprintf(stderr, "Usage: %s DMSans.ttf > dm-sans.4bpp\n", argv[0]);
        return 1;
    }

    FT_Library library;
    FT_Face face;
    FT_MM_Var *axes;

    if (FT_Init_FreeType(&library) || FT_New_Face(library, argv[1], 0, &face) || FT_Get_MM_Var(face, &axes) || axes->num_axis != 2)
    {
        return 1;
    }

    /* Two cursors fill the fixed-size metric table and the coverage data
     * after it. Absolute 16-bit bitmap offsets limit the atlas to 64 KiB. */
    static uint8_t atlas[ATLAS_BYTES];
    size_t cursor = 0;
    size_t next = sizeof(sizes) / sizeof(sizes[0]) * GLYPHS_PER_FACE * RECORD_BYTES;

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
    {
        FT_Fixed settings[2];

        for (int a = 0; a < 2; ++a)
        {
            FT_ULong tag = axes->axis[a].tag;

            if (tag != FT_MAKE_TAG('w', 'g', 'h', 't') && tag != FT_MAKE_TAG('o', 'p', 's', 'z'))
            {
                return 1;
            }

            /* FreeType takes 16.16 design coordinates. Vary the weight by
             * face but hold the optical size at 10 for all UI text. */
            settings[a] = (tag == FT_MAKE_TAG('w', 'g', 'h', 't') ? sizes[i][1] : 10) << 16;
        }

        if (FT_Set_Var_Design_Coordinates(face, 2, settings) || FT_Set_Pixel_Sizes(face, 0, sizes[i][0]))
        {
            return 1;
        }

        for (unsigned code = ' '; code <= '~'; ++code)
        {
            if (FT_Load_Char(face, code, FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT))
            {
                return 1;
            }

            FT_GlyphSlot glyph = face->glyph;
            FT_Bitmap *image = &glyph->bitmap;
            unsigned pixels = image->width * image->rows;
            unsigned bytes = (pixels + 1) / 2;

            if (next + bytes > sizeof(atlas) || image->pixel_mode != FT_PIXEL_MODE_GRAY)
            {
                return 1;
            }

            /* Match AsciiField in canvas.cpp. Write the offset low byte
             * first, preserve signed bearings and convert the advance from
             * FreeType's 26.6 fixed point to whole pixels. */
            atlas[cursor++] = next;
            atlas[cursor++] = next >> 8;
            atlas[cursor++] = image->width;
            atlas[cursor++] = image->rows;
            atlas[cursor++] = glyph->bitmap_left;
            atlas[cursor++] = glyph->bitmap_top;
            atlas[cursor++] = glyph->advance.x >> 6;

            /* Round 0..255 to 0..15 (255 / 15 = 17). Pairs of pixels
             * share a byte, low nibble first, even across row boundaries. */
            for (unsigned p = 0; p < pixels; ++p)
            {
                uint8_t opacity = image->buffer[(p / image->width) * image->pitch + p % image->width];
                atlas[next + p / 2] |= ((opacity + 8) / 17) << ((p & 1) * 4);
            }

            next += bytes;
        }
    }

    FT_Done_MM_Var(library, axes);
    FT_Done_Face(face);
    FT_Done_FreeType(library);

    return fwrite(atlas, 1, next, stdout) == next ? 0 : 1;
}
