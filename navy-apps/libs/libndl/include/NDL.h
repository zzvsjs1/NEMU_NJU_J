#ifndef __NDL_H__
#define __NDL_H__

#include <stdint.h>

/* Request canvas-relative mouse events and optional cursor support from
 * NWM. miniSDL passes this through SDL_Init. Standalone input is unaffected. */
#define NDL_INIT_NWM_MOUSE (1u << 16)

#ifdef __cplusplus
extern "C"
{
#endif

    int NDL_Init(uint32_t flags);
    void NDL_Quit();
    uint32_t NDL_GetTicks();
    /* Query display limits without clearing or resizing the canvas.
     * Returns zero on success or -1 with errno set on failure. */
    int NDL_GetDisplaySize(int *w, int *h);
    void NDL_OpenCanvas(int *w, int *h);
    /* Select a FRAMEBUFFER_CURSOR_* shape from <sys/framebuffer.h> for the
     * open canvas. Returns -1 with errno set if the request cannot be made. */
    int NDL_SetCursor(uint32_t shape);
    void NDL_TranslateMouse(int *x, int *y);
    /* Poll one text record. A 64-byte buffer fits all device records.
     * The combined poll alternates devices, while each dedicated poll
     * leaves the other device's events available. Zero means no event.
     */
    int NDL_PollKeyboard(char *buf, int len);
    int NDL_PollMouse(char *buf, int len);
    int NDL_PollEvent(char *buf, int len);
    /* Wait without consuming input. Pass -1 for no deadline or no additional
     * wake fd. Returns positive on readiness, zero on timeout, -1 on error. */
    int NDL_WaitInput(int timeout_ms, int wake_fd);
    /* Drawing without an open canvas leaves the display unchanged and sets errno to ENODEV. */
    void NDL_DrawRect(uint32_t *pixels, int x, int y, int w, int h);
    void NDL_OpenAudio(int freq, int channels, int samples);
    void NDL_CloseAudio();
    int NDL_PlayAudio(void *buf, int len);
    int NDL_QueryAudio();

#ifdef __cplusplus
}
#endif

#endif
