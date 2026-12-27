#ifndef NMIDI_CANVAS_H
#define NMIDI_CANVAS_H

#include <SDL.h>

/* The UI uses integer layout coordinates. Letter spacing and antialiasing
 * use physical pixels, including on the 2x display. */
class Canvas
{
  public:
    /* Each layout unit occupies one or two physical pixels. Never double
     * the scale unless the complete layout still fits in both dimensions. */
    static constexpr int min_width = 380, min_height = 240;

  protected:
    /* This order indexes both the ASCII atlas built by assets/pack.c and
     * the Unicode cell sizes in next_glyph(). */
    enum Face
    {
        Tiny,
        Small,
        Label,
        Body,
        Bold,
        Title
    };

    SDL_Surface *screen;
    int unit, w, h;
    Face normal, small, title;

    explicit Canvas(SDL_Surface *surface);
    void rect(int x, int y, int width, int height, uint32_t colour, int radius = 0);
    void line(int x1, int y1, int x2, int y2, uint32_t colour);
    void triangle(int x, int y, int size, int direction, uint32_t colour);
    void refresh(int x, int y, uint32_t colour);
    void artwork(int x, int y);

    int width(const char *str, Face face) const;
    const char *suffix(const char *str, Face face, int limit) const;
    void text(int x, int cy, const char *str, uint32_t colour, Face face, int limit, bool centre = false);

    /* Full-width strips bypass miniSDL's temporary packing buffer and let
     * standalone NDL publish the entire region in a single device write. */
    void present(int y, int height);

  private:
    void unicode_cell(int left, int top, const uint8_t *mask, int advance, int size, uint32_t colour);

    uint32_t *row(int y)
    {
        return reinterpret_cast<uint32_t *>(screen->pixels + y * screen->pitch);
    }
};

#endif
