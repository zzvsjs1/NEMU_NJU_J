#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <NDL.h>

static int display_w = 400;
static int display_h = 300;
static int canvas_open_count = 0;
static int draw_count = 0;
static int canvas_w = -1;
static int canvas_h = -1;

int NDL_Init(uint32_t flags)
{
    (void)flags;
    return 0;
}

void NDL_Quit(void)
{
}

int NDL_GetDisplaySize(int *w, int *h)
{
    if (display_w == 0)
        return -1;

    *w = display_w;
    *h = display_h;
    return 0;
}

void NDL_OpenCanvas(int *w, int *h)
{
    canvas_open_count++;
    if (*w == 0 && *h == 0)
    {
        /* A managed client may receive a canvas smaller than the display. */
        *w = 320;
        *h = 200;
    }

    canvas_w = *w;
    canvas_h = *h;
}

void NDL_DrawRect(uint32_t *pixels, int x, int y, int w, int h)
{
    (void)pixels;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    draw_count++;
}

#include "../libs/libminiSDL/src/general.c"
#include "../libs/libminiSDL/src/video.c"

int main(void)
{
    SDL_Surface *too_large = SDL_SetVideoMode(640, 480, 32, SDL_HWSURFACE);
    assert(too_large == NULL);
    assert(canvas_open_count == 0 && draw_count == 0);
    assert(strstr(SDL_GetError(), "640x480") != NULL);
    assert(strstr(SDL_GetError(), "400x300") != NULL);

    display_w = 0;
    assert(SDL_SetVideoMode(320, 240, 32, SDL_HWSURFACE) == NULL);
    assert(canvas_open_count == 0 && draw_count == 0);
    assert(strstr(SDL_GetError(), "display size") != NULL);

    SDL_Surface *negotiated = SDL_SetVideoMode(0, 0, 32, SDL_HWSURFACE);
    assert(negotiated != NULL && negotiated->w == 320 && negotiated->h == 200);
    assert(canvas_open_count == 1);
    SDL_FreeSurface(negotiated);

    display_w = 800;
    display_h = 600;
    SDL_Surface *fits = SDL_SetVideoMode(640, 480, 32, SDL_HWSURFACE);
    assert(fits != NULL);
    assert(canvas_open_count == 2);
    assert(canvas_w == 640);
    assert(canvas_h == 480);

    SDL_FreeSurface(fits);
    return 0;
}
