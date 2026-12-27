#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <NDL.h>

int main(void)
{
    assert(getenv("NWM_APP") != NULL);
    assert(NDL_Init(0) == 0);
    int width = 96, height = 64;
    int display_width, display_height;
    assert(NDL_GetDisplaySize(&display_width, &display_height) == 0);
    assert(display_width >= width && display_height >= height);
    NDL_OpenCanvas(&width, &height);
    uint32_t pixels[96 * 64];
    const uint32_t colour = (getpid() & 1) ? 0x00cc6633 : 0x003399cc;

    for (size_t i = 0; i < sizeof(pixels) / sizeof(pixels[0]); i++)
        pixels[i] = colour;

    NDL_DrawRect(pixels, 0, 0, width, height);
    uint32_t sample;
    assert(lseek(5, 0, SEEK_SET) == 0);
    assert(read(5, &sample, sizeof(sample)) == sizeof(sample));
    assert(sample == colour);
    printf("NWM_CLIENT_TEST: canvas ready pid=%d\n", (int)getpid());

    /* Smoke mode keeps the child alive until the manager validates its pixels. */
    const char *smoke = getenv("NWM_SMOKE_TEST");
    const int smoke_test = smoke != NULL && strcmp(smoke, "1") == 0;
    uint32_t started = NDL_GetTicks();
    int confirmed = 0;

    while (NDL_GetTicks() - started < (smoke_test ? 10000u : 300u))
    {
        char event[64];
        int count = NDL_PollEvent(event, sizeof(event) - 1);

        if (count > 0)
        {
            event[count] = '\0';

            if (strcmp(event, "nwm smoke ok\n") == 0)
            {
                confirmed = 1;
                break;
            }
        }
    }

    NDL_Quit();

    if (smoke_test && !confirmed)
    {
        puts("NWM_CLIENT_TEST: manager acknowledgement timed out");
        return 1;
    }

    puts("NWM_CLIENT_TEST: PASS");
    return 0;
}
