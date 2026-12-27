#include <NDL.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/audio.h>
#include <sys/framebuffer.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

static uint32_t pixels[] = {0x00112233, 0x00445566, 0x00778899, 0x00aabbcc};

static FramebufferInfo check_device(void)
{
    int fd = open("/dev/framebuffer", O_WRONLY | O_CLOEXEC);
    assert(fd >= 0);
    assert(fcntl(fd, F_GETFD) == FD_CLOEXEC);
    assert((fcntl(fd, F_GETFL) & O_ACCMODE) == O_WRONLY);
    assert(open("/dev/fb", O_WRONLY) == -1);
    assert(open("/proc/dispinfo", O_RDONLY) == -1);
    assert(open("/dev/framebuffer", O_RDONLY) == -1 && errno == EACCES);
    assert(open("/dev/framebuffer", O_RDWR) == -1 && errno == EACCES);
    assert(open("/dev/framebuffer", O_DIRECTORY | O_WRONLY) == -1 && errno == ENOTDIR);

    FramebufferInfo info = {0};
    AudioConfig audio = {44100, 2, 512};
    assert(sizeof(info) == 8);
    assert(ioctl(fd, 0) == -1 && errno == ENOTTY);
    assert(ioctl(fd, AUDIO_SET_CONFIG, &audio) == -1 && errno == ENOTTY);
    assert(ioctl(fd, FRAMEBUFFER_GET_INFO, (FramebufferInfo *)NULL) == -1 && errno == EFAULT);
    assert(ioctl(fd, FRAMEBUFFER_GET_INFO, &info) == 0);
    assert(info.width >= 4 && info.height >= 4);
    assert(read(fd, &info, sizeof(info)) == -1 && errno == EBADF);

    const off_t bytes = (off_t)info.width * info.height * sizeof(uint32_t);
    struct stat status;
    assert(fstat(fd, &status) == 0 && status.st_size == bytes);
    assert(lseek(fd, 0, SEEK_END) == bytes);
    assert(lseek(fd, 1, SEEK_CUR) == -1 && errno == EINVAL);
    assert(write(fd, pixels, 0) == 0);
    assert(write(fd, pixels, 4) == -1 && errno == EINVAL);
    assert(lseek(fd, -4, SEEK_CUR) == bytes - 4);
    assert(write(fd, pixels, 8) == -1 && errno == EINVAL);
    assert(write(fd, pixels, 4) == 4);
    assert(lseek(fd, 0, SEEK_CUR) == bytes - 4);
    assert(lseek(fd, 1, SEEK_SET) == 1);
    assert(write(fd, pixels, 4) == -1 && errno == EINVAL);
    assert(lseek(fd, 0, SEEK_SET) == 0);
    assert(write(fd, pixels, 3) == -1 && errno == EINVAL);

    /* A linear write may cross a row. Only lseek changes the device cursor. */
    const off_t last_in_row = (off_t)(info.width - 1) * sizeof(uint32_t);
    assert(lseek(fd, last_in_row, SEEK_SET) == last_in_row);
    assert(write(fd, pixels, sizeof(pixels)) == sizeof(pixels));
    assert(ioctl(fd, FRAMEBUFFER_GET_INFO, &info) == 0);
    assert(lseek(fd, 0, SEEK_CUR) == last_in_row);

    /* The pointer is independent of both the drawn pixels and the file offset. */
    uint32_t shape = FRAMEBUFFER_CURSOR_COUNT;
    assert(ioctl(fd, FRAMEBUFFER_SET_CURSOR, &shape) == -1 && errno == EINVAL);
    assert(ioctl(fd, FRAMEBUFFER_SET_CURSOR, (uint32_t *)NULL) == -1 && errno == EFAULT);

    for (shape = FRAMEBUFFER_CURSOR_ARROW; shape < FRAMEBUFFER_CURSOR_COUNT; ++shape)
    {
        assert(ioctl(fd, FRAMEBUFFER_SET_CURSOR, &shape) == 0);
    }

    shape = FRAMEBUFFER_CURSOR_DEFAULT;
    assert(ioctl(fd, FRAMEBUFFER_SET_CURSOR, &shape) == 0);
    assert(lseek(fd, 0, SEEK_CUR) == last_in_row);

    int other = open("/dev/framebuffer", O_WRONLY);
    assert(other >= 0 && fcntl(other, F_GETFD) == 0);
    assert(lseek(other, 0, SEEK_CUR) == 0);
    assert(close(other) == 0);

    int copy = dup(fd);
    assert(copy >= 0 && lseek(copy, 0, SEEK_CUR) == last_in_row);
    assert(lseek(copy, 4, SEEK_SET) == 4 && lseek(fd, 0, SEEK_CUR) == 4);
    assert(close(fd) == 0);
    assert(ioctl(fd, FRAMEBUFFER_GET_INFO, &info) == -1 && errno == EBADF);
    assert(ioctl(copy, FRAMEBUFFER_GET_INFO, &info) == 0);
    assert(close(copy) == 0);
    return info;
}

static void check_ndl(FramebufferInfo info)
{
    int w = 0, h = 0;
    assert(NDL_Init(0) == 0);
    assert(NDL_GetDisplaySize(NULL, &h) == -1 && errno == EINVAL);
    assert(NDL_GetDisplaySize(&w, &h) == 0);
    assert(w == (int)info.width && h == (int)info.height);

    /* A mode check may reject the display before opening any canvas. */
    errno = 0;
    NDL_DrawRect(pixels, 0, 0, 2, 2);
    assert(errno == ENODEV);

    int width = 4, height = 4;
    NDL_OpenCanvas(&width, &height);
    NDL_DrawRect(pixels, 1, 1, 2, 2);
    assert(NDL_GetDisplaySize(&w, &h) == 0);
    assert(w == (int)info.width && h == (int)info.height);
    int x = (w - width) / 2 + 1, y = (h - height) / 2 + 2;
    NDL_TranslateMouse(&x, &y);
    assert(x == 1 && y == 2);

    width = height = 0;
    NDL_OpenCanvas(&width, &height);
    assert(width == w && height == h);
    NDL_DrawRect(pixels, width - 2, height - 2, 2, 2);
    NDL_Quit();

    assert(NDL_Init(0) == 0);
    assert(NDL_GetDisplaySize(&w, &h) == 0);
    x = w + 1;
    y = h + 1;
    NDL_TranslateMouse(&x, &y);
    assert(x == w + 1 && y == h + 1);
    errno = 0;
    NDL_DrawRect(pixels, 0, 0, 2, 2);
    assert(errno == ENODEV);
    NDL_Quit();
}

int main(void)
{
    check_ndl(check_device());
    puts("FRAMEBUFFER_TEST: PASS");
    return 0;
}
