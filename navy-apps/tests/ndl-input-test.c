#include <am.h>
#include <NDL.h>
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Stand in for the two consuming device queues, leaving NDL and libam intact. */
enum { KEYBOARD = 0, MOUSE = 1 };
static const char *pending[2];
static int opened[2];

int open(const char *path, int flags, ...)
{
    assert((flags & O_ACCMODE) == O_RDONLY && (flags & O_CLOEXEC));
    assert(strcmp(path, "/dev/keyboard") == 0 || strcmp(path, "/dev/mouse") == 0);
    int device = strcmp(path, "/dev/keyboard") == 0 ? KEYBOARD : MOUSE;
    assert(!opened[device]);
    opened[device] = 1;
    return 10 + device;
}

ssize_t read(int fd, void *buf, size_t len)
{
    int device = fd - 10;
    assert((device == KEYBOARD || device == MOUSE) && opened[device]);
    if (!pending[device])
        return 0;

    size_t size = strlen(pending[device]);
    assert(buf != NULL && len >= size);
    memcpy(buf, pending[device], size);
    pending[device] = NULL;
    return (ssize_t)size;
}

int close(int fd)
{
    int device = fd - 10;
    assert((device == KEYBOARD || device == MOUSE) && opened[device]);
    opened[device] = 0;
    return 0;
}

static void check_device_isolation(void)
{
    AM_INPUT_KEYBRD_T key;
    AM_INPUT_MOUSE_T mouse;
    pending[MOUSE] = "md LEFT 42 17 1\n";
    ioe_read(AM_INPUT_KEYBRD, &key);
    assert(key.keycode == AM_KEY_NONE && !opened[MOUSE]);
    ioe_read(AM_INPUT_MOUSE, &mouse);
    assert(mouse.type == AM_MOUSE_BUTTON_DOWN && mouse.button == AM_MOUSE_BUTTON_LEFT);
    assert(mouse.x == 42 && mouse.y == 17 && mouse.buttons == 1);

    pending[KEYBOARD] = "kd A\n";
    ioe_read(AM_INPUT_MOUSE, &mouse);
    assert(mouse.type == AM_MOUSE_NONE);
    ioe_read(AM_INPUT_KEYBRD, &key);
    assert(key.keycode == AM_KEY_A && key.keydown);
}

static void expect_event(const char *expected)
{
    char buffer[64];
    int length = NDL_PollEvent(buffer, sizeof(buffer));
    assert(length == (int)strlen(expected) && memcmp(buffer, expected, length) == 0);
}

int main(void)
{
    unsetenv("NWM_APP");
    assert(ioe_init());
    check_device_isolation();

    /* Continuous keyboard input must still leave a turn for the mouse. */
    pending[KEYBOARD] = "kd B\n";
    pending[MOUSE] = "mm 8 9 0\n";
    char buffer[64];
    assert(NDL_PollEvent(buffer, 0) == 0);
    expect_event("kd B\n");
    pending[KEYBOARD] = "ku B\n";
    expect_event("mm 8 9 0\n");
    expect_event("ku B\n");
    assert(NDL_PollEvent(buffer, sizeof(buffer)) == 0);
    NDL_Quit();
    assert(!opened[KEYBOARD] && !opened[MOUSE]);

    assert(NDL_Init(0) == 0);
    pending[MOUSE] = "mw 0 -1 8 9 0\n";
    expect_event("mw 0 -1 8 9 0\n");
    NDL_Quit();
    assert(!opened[KEYBOARD] && !opened[MOUSE]);
    puts("NDL input isolation and combined polling passed");
    return 0;
}
