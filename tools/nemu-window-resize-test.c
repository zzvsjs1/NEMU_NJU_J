/* Use the real event pump and SDL renderer. Only the guest clock, mouse
 * receiver and register storage are supplied by this test. */
#include "../nemu/src/device/vga.c"
#include "../nemu/src/device/device.c"

NEMUState nemu_state;
static uint32_t registers[VGACTL_NR_REGS], framebuffer[SCREEN_W * SCREEN_H];
static unsigned presents;
static uint32_t centre, corner;
static int mouse_x, mouse_y;

uint64_t get_time(void)
{
    static uint64_t now;
    now += 1000000 / TIMER_HZ;
    return now;
}

void send_mouse_motion(int x, int y, uint32_t buttons)
{
    mouse_x = x;
    mouse_y = y;
}

void send_mouse_button(uint8_t button, bool down, int x, int y)
{
    mouse_x = x;
    mouse_y = y;
}

void send_mouse_wheel(int dx, int dy)
{
}

static uint32_t read_rgb(int x, int y)
{
    SDL_Rect pixel = {x, y, 1, 1};
    uint32_t argb;
    assert(SDL_RenderReadPixels(renderer, &pixel, SDL_PIXELFORMAT_ARGB8888, &argb, sizeof(argb)) == 0);
    return argb & 0x00ffffffu; // Ignore the host surface's alpha channel.
}

void __real_SDL_RenderPresent(SDL_Renderer *r);

void __wrap_SDL_RenderPresent(SDL_Renderer *r)
{
    /* The back buffer is only valid before presenting it. */
    int w, h;
    assert(SDL_GetRendererOutputSize(r, &w, &h) == 0);
    centre = read_rgb(w / 2, h / 2);
    corner = read_rgb(0, 0);
    ++presents;
    __real_SDL_RenderPresent(r);
}

static void push_window_event(uint8_t kind)
{
    SDL_Event event = {.type = SDL_WINDOWEVENT};
    event.window.windowID = SDL_GetWindowID(window);
    event.window.event = kind;
    assert(SDL_PushEvent(&event) == 1);
}

static void paint(uint32_t colour)
{
    for (size_t i = 0; i < SCREEN_W * SCREEN_H; ++i)
    {
        framebuffer[i] = colour;
    }

    mark_vmem_dirty_full();
}

int main(void)
{
    const uint32_t red = 0x00ff0000u, blue = 0x000000ffu;
    vgactl_port_base = registers;
    vmem = framebuffer;
    init_screen();
    paint(red);
    registers[NEMU_VGACTL_SYNC] = 1;
    device_update();
    assert(centre == red && corner == red && !vmem_dirty);

    /* Resize an idle display without sending any input or guest sync. A
     * newer, uncommitted guest frame must stay hidden until the next sync. */
    unsigned before = presents;
    paint(blue);
    SDL_SetWindowSize(window, 1200, 600);
    device_update();
    assert(presents == before + 1 && centre == red && corner == 0);
    assert(vmem_dirty && registers[NEMU_VGACTL_SYNC] == 0);

    device_update();
    assert(presents == before + 1);

    /* A 4:3 frame has 200 pixels of padding on each side at this size. */
    SDL_Event motion = {.type = SDL_MOUSEMOTION};
    motion.motion.x = 400;
    motion.motion.y = 300;
    assert(SDL_PushEvent(&motion) == 1);
    device_update();
    assert(mouse_x == SCREEN_W / 4 && mouse_y == SCREEN_H / 2);

    SDL_Event click = {.type = SDL_MOUSEBUTTONDOWN};
    click.button.button = SDL_BUTTON_LEFT;
    click.button.x = 1199;
    click.button.y = 599;
    assert(SDL_PushEvent(&click) == 1);
    device_update();
    assert(mouse_x == SCREEN_W - 1 && mouse_y == SCREEN_H - 1);
    assert(presents == before + 1);

    /* One event burst, including a guest sync, should produce one frame. */
    SDL_SetWindowSize(window, 800, 1000);
    push_window_event(SDL_WINDOWEVENT_RESIZED);
    push_window_event(SDL_WINDOWEVENT_EXPOSED);
    registers[NEMU_VGACTL_SYNC] = 1;
    device_update();
    assert(presents == before + 2 && centre == blue && corner == 0);
    assert(!vmem_dirty && registers[NEMU_VGACTL_SYNC] == 0);

    motion.motion.x = 0;
    motion.motion.y = 100;
    assert(SDL_PushEvent(&motion) == 1);
    device_update();
    assert(mouse_x == 0 && mouse_y == 0);

    const uint8_t events[] = {SDL_WINDOWEVENT_EXPOSED, SDL_WINDOWEVENT_RESTORED, SDL_WINDOWEVENT_MAXIMIZED,
                              SDL_WINDOWEVENT_SHOWN,   SDL_WINDOWEVENT_RESIZED,  SDL_WINDOWEVENT_SIZE_CHANGED};

    for (size_t i = 0; i < sizeof(events); ++i)
    {
        before = presents;
        push_window_event(events[i]);
        device_update();
        assert(presents == before + 1 && centre == blue && corner == 0);
    }

    /* Neither focus changes nor exposure of another window need a redraw. */
    before = presents;
    SDL_Event other = {.type = SDL_WINDOWEVENT};
    other.window.windowID = SDL_GetWindowID(window) + 1;
    other.window.event = SDL_WINDOWEVENT_EXPOSED;
    assert(SDL_PushEvent(&other) == 1);
    push_window_event(SDL_WINDOWEVENT_FOCUS_GAINED);
    device_update();
    assert(presents == before);

    /* The debugger flushes stale input, but the next device tick must still
     * repair the exposed window. */
    push_window_event(SDL_WINDOWEVENT_EXPOSED);
    assert(SDL_PushEvent(&click) == 1);
    sdl_clear_event_queue();
    device_update();
    assert(presents == before + 1 && mouse_x == 0 && mouse_y == 0);

    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    printf("NEMU %dx%d idle resize, exposure, guest sync and mouse coordinates passed\n", SCREEN_W, SCREEN_H);
    return 0;
}
