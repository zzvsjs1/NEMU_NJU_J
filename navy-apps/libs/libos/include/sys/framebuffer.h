#ifndef NAVY_SYS_FRAMEBUFFER_H
#define NAVY_SYS_FRAMEBUFFER_H

#include <stdint.h>
#include "ioctl_request.h"

/* Visible dimensions in pixels. Rows are tightly packed 32-bit pixels. */
typedef struct
{
    uint32_t width;
    uint32_t height;
} FramebufferInfo;

/* Querying the display leaves both pixels and the seek offset intact. */
#define FRAMEBUFFER_GET_INFO NAVY_IOCTL_READ(2, FramebufferInfo)

/* Pass a uint32_t * to select a host pointer without repainting guest pixels.
 * DEFAULT restores the desktop cursor when leaving an application. */
#define FRAMEBUFFER_SET_CURSOR NAVY_IOCTL_WRITE(4, uint32_t)

enum
{
    FRAMEBUFFER_CURSOR_DEFAULT = 0,
    FRAMEBUFFER_CURSOR_ARROW,
    FRAMEBUFFER_CURSOR_HAND,
    FRAMEBUFFER_CURSOR_GRAB,
    FRAMEBUFFER_CURSOR_GRABBING,
    FRAMEBUFFER_CURSOR_COUNT
};

#endif
