#include <nwm.h>
#include <NDL.h>
#include <string.h>
#ifdef __ISA_NATIVE__
#include <signal.h>
#endif

#define RENDER_FPS 30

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
    char buf[64];

    while (1)
    {
        int event_length = NDL_PollEvent(buf, sizeof(buf) - 1);

        if (event_length > 0)
        {
            buf[event_length] = '\0';
            wm->handle_event(buf);
        }

        if ((now = NDL_GetTicks()) - last > 1000 / RENDER_FPS)
        {
            wm->handle_event("t");
            last = now;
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
    }

    return 0;
}
