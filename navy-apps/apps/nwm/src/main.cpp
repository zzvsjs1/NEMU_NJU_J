#include <nwm.h>
#include <NDL.h>
#include <string.h>
#include <errno.h>
#ifdef __ISA_NATIVE__
#include <signal.h>
#endif

#define RENDER_FPS 30
#define INPUT_FPS 60

static bool dispatch_input(WindowManager *wm)
{
    char buf[64];
    bool forwarded = false;

    /* Bound input work so a flood cannot starve shared-canvas updates. */
    for (int i = 0; i < 32; ++i)
    {
        int length = NDL_PollEvent(buf, sizeof(buf) - 1);

        if (length <= 0)
        {
            break;
        }

        buf[length] = '\0';
        wm->handle_event(buf);

        forwarded = true;
    }

    return forwarded;
}

int main(int argc, char **argv)
{
#ifdef __ISA_NATIVE__
    /* A departing child must not terminate its manager through a pipe write. */
    signal(SIGPIPE, SIG_IGN);
#endif

    int w = 0, h = 0;
    NDL_Init(0);
    NDL_OpenCanvas(&w, &h);
    WindowManager *wm = new WindowManager(w, h);

    const bool smoke_test = argc > 1 && strcmp(argv[1], "--smoke-test") == 0;

    if (smoke_test)
    {
        if (argc != 3)
        {
            fprintf(stderr, "Usage: nwm --smoke-test /bin/nwm-client-test\n");
            return 1;
        }

        wm->smoke_test = true;
        const char *arguments[] = {argv[2], nullptr};

        if (!wm->spawn(argv[2], arguments) || !wm->spawn(argv[2], arguments))
        {
            fprintf(stderr, "NWM_SMOKE_TEST: failed to spawn two clients\n");
            return 1;
        }
    }
    else
    {
        /* Optional startup applications leave the normal session interactive. */
        for (int i = 1; i < argc; i++)
        {
            const char *arguments[] = {argv[i], nullptr};
            wm->spawn(argv[i], arguments);
        }
    }

    uint32_t last = 0, now = 0;
    const uint32_t started = NDL_GetTicks();
    bool awaiting_frame = false;

    while (1)
    {
        if (dispatch_input(wm))
        {
            awaiting_frame = true;
        }

        /* Only the response to interactive input needs the shorter interval. */
        uint32_t fps = awaiting_frame ? INPUT_FPS : RENDER_FPS;
        now = NDL_GetTicks();

        if (now - last >= 1000 / fps)
        {
            wm->handle_event("t");
            last = now;
            awaiting_frame = false;
        }

        if (smoke_test)
        {
            if (wm->smoke_failed || now - started > 15000)
            {
                fprintf(stderr, "NWM_SMOKE_TEST: failed or timed out (verified=%d exited=%d)\n",
                        wm->smoke_validated, wm->smoke_exited);
                return 1;
            }

            if (wm->smoke_validated == 2 && wm->smoke_exited == 2)
            {
                delete wm;
                NDL_Quit();
                puts("NWM_SMOKE_TEST: PASS");
                return 0;
            }
        }

        /* Shared canvas stores have no readiness event. Revisit them once
         * per frame, waking earlier for either physical input device. */
        const uint32_t frame_ms = 1000 / (awaiting_frame ? INPUT_FPS : RENDER_FPS);
        const uint32_t elapsed = NDL_GetTicks() - last;

        if (elapsed < frame_ms && NDL_WaitInput(frame_ms - elapsed, -1) < 0 && errno != EINTR)
        {
            perror("nwm: input wait");
            return 1;
        }
    }

    return 0;
}
