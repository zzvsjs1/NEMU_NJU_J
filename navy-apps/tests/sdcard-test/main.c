#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char track[] = "/sd/music/Test Track.bin";
static const char save[] = "/sd/saves/First Save.dat";

/* Span multiple clusters even on the largest formatted card. */
static unsigned char data[33797];
enum { KEEP = 16891, EXTEND = 17411 };

static int count_name(const char *path, const char *name)
{
    DIR *dir = opendir(path);
    assert(dir != NULL);
    int matches = 0;
    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL)
    {
        if (strcmp(entry->d_name, name) == 0)
            matches++;
    }

    assert(closedir(dir) == 0);
    return matches;
}

static void check_card(int system_fd, int writable)
{
    struct stat root, card, file;
    assert(stat("/", &root) == 0);
    assert(stat("/sd", &card) == 0 && S_ISDIR(card.st_mode));
    assert(card.st_dev != root.st_dev && !!(card.st_mode & 0222) == writable);
    assert(count_name("/", "sd") == 1);
    assert(count_name("/sd/", "music") == 1);
    assert(count_name("./sd/music", "Test Track.bin") == 1);
    assert(stat("/bin/../SD/music", &file) == 0 && file.st_dev == card.st_dev);
    assert(stat("/sd/music/../../bin", &file) == 0 && file.st_dev == root.st_dev);
    assert(stat("/missing/../sd/music", &file) == -1);
    assert(mkdir("/bin/../sd", 0755) == -1 && (writable || errno == EROFS));

    int fd = open(track, O_RDONLY);
    assert(fd >= 0);
    assert(fstat(fd, &file) == 0 && file.st_size == 1537);
    assert(file.st_dev == card.st_dev && !!(file.st_mode & 0222) == writable);
    assert(stat(track, &file) == 0 && file.st_dev == card.st_dev && !!(file.st_mode & 0222) == writable);
    assert(lseek(fd, 509, SEEK_SET) == 509);

    /* Interleave the two volumes, including unaligned reads spanning several sectors. */
    assert(read(fd, data, 5) == 5);
    assert(write(system_fd, "disk", 4) == 4);
    assert(read(fd, data + 5, sizeof(data) - 5) == 1023);
    assert(read(fd, data, 1) == 0);

    for (size_t i = 0; i < 1028; i++)
        assert(data[i] == (i + 509) % 251);

    assert(write(fd, "x", 1) == -1);
    assert(ftruncate(fd, 0) == -1);
    assert(close(fd) == 0);

    if (writable)
        return;

    assert(open(track, O_RDWR) == -1 && errno == EROFS);
    assert(open(track, O_WRONLY | O_TRUNC) == -1 && errno == EROFS);
    assert(open("//SD/new", O_CREAT | O_WRONLY, 0644) == -1 && errno == EROFS);
    assert(truncate(track, 0) == -1 && errno == EROFS);
    assert(unlink(track) == -1 && errno == EROFS);
    assert(mkdir("/sd/new", 0755) == -1 && errno == EROFS);
    assert(rmdir("/sd/empty") == -1 && errno == EROFS);
    assert(rename(track, "/copied") == -1 && errno == EROFS);
    assert(rename("/sd-save", "/sd/save") == -1 && errno == EROFS);
    assert(stat(track, &file) == 0 && file.st_size == 1537);
}

static void write_card(void)
{
    assert(rename(track, "/copied") == -1 && errno == EXDEV);
    assert(rename("/sd-save", "/sd/save") == -1 && errno == EXDEV);
    assert(rename("/sd", "/sd/moved") == -1 && rmdir("/sd") == -1);
    assert(mkdir("//SD/saves", 0755) == 0);

    int fd = open("/sd/incoming", O_RDWR | O_CREAT | O_EXCL, 0644);
    assert(fd >= 0);
    for (size_t i = 0; i < sizeof(data); i++)
        data[i] = i % 239;

    assert(write(fd, data, sizeof(data)) == sizeof(data));
    assert(lseek(fd, 510, SEEK_SET) == 510 && write(fd, "SAVE", 4) == 4);
    assert(lseek(fd, 509, SEEK_SET) == 509 && read(fd, data, 6) == 6);
    assert(data[0] == 509 % 239 && memcmp(data + 1, "SAVE", 4) == 0 && data[5] == 514 % 239);
    assert(ftruncate(fd, KEEP) == 0 && close(fd) == 0);
    assert(rename("/sd/incoming", save) == 0);
    assert(truncate(save, EXTEND) == 0);

    fd = open(save, O_WRONLY | O_APPEND);
    assert(fd >= 0 && write(fd, "end", 3) == 3 && close(fd) == 0);
    assert(rmdir("/sd/saves") == -1);
    assert(rmdir("/sd/empty") == 0);
    fd = open("/sd/temp", O_CREAT | O_WRONLY, 0644);
    assert(fd >= 0 && write(fd, "tmp", 3) == 3 && close(fd) == 0);
    assert(unlink("/sd/temp") == 0);
}

static void check_open_files(void)
{
    int fd = open("/sd/live", O_CREAT | O_RDWR, 0644);
    int append = open("/SD/LIVE", O_WRONLY | O_APPEND);
    assert(fd >= 0 && append >= 0);
    assert(write(fd, "A", 1) == 1 && write(append, "B", 1) == 1);
    assert(lseek(fd, 0, SEEK_SET) == 0);
    assert(read(fd, data, 2) == 2 && memcmp(data, "AB", 2) == 0);
    assert(truncate("/sd/live", 0) == 0 && write(append, "C", 1) == 1);
    assert(lseek(fd, 0, SEEK_SET) == 0 && read(fd, data, 2) == 1 && data[0] == 'C');

    /* A cached directory slot must not be recycled while a handle owns it. */
    assert(unlink("/SD/LIVE") == -1 && errno == EBUSY);
    assert(rename("/sd/live", "/sd/reused") == -1 && errno == EBUSY);
    assert(rename(save, "/sd/live") == -1 && errno == EBUSY);
    assert(close(fd) == 0 && close(append) == 0 && unlink("/sd/live") == 0);
}

static void verify_save(void)
{
    struct stat info;
    assert(stat("/sd/temp", &info) == -1 && stat("/sd/empty", &info) == -1);
    assert(stat("/sd/incoming", &info) == -1 && stat("/saves", &info) == -1);
    assert(count_name("/sd/saves", "First Save.dat") == 1);

    int fd = open(save, O_RDONLY);
    assert(fd >= 0 && fstat(fd, &info) == 0 && info.st_size == EXTEND + 3);
    assert(read(fd, data, sizeof(data)) == EXTEND + 3 && close(fd) == 0);
    for (size_t i = 0; i < KEEP; i++)
        assert(data[i] == (i >= 510 && i < 514 ? "SAVE"[i - 510] : i % 239));

    for (size_t i = KEEP; i < EXTEND; i++)
        assert(data[i] == 0);

    assert(memcmp(&data[EXTEND], "end", 3) == 0);
}

int main(void)
{
    struct stat info;
    int fd = open("/sd-save", O_CREAT | O_EXCL | O_RDWR, 0644);
    assert(fd >= 0);

    if (stat("/expect-full", &info) == 0)
    {
        int full = open("/sd/new", O_CREAT | O_RDWR, 0644);
        assert(full >= 0);
        assert(write(full, "!", 1) == -1 && errno == ENOSPC);
        assert(ftruncate(full, 512) == -1 && errno == ENOSPC);
        assert(mkdir("/sd/more", 0755) == -1 && errno == ENOSPC);
        assert(fstat(full, &info) == 0 && info.st_size == 0);
        assert(close(full) == 0 && unlink("/sd/new") == 0);
        /* Empty files only need directory slots. Once the root cluster is
         * full, creating another entry requires a new cluster too. */
        char name[] = "/sd/file-a";
        for (; name[9] < 'z'; name[9]++)
        {
            int entry = open(name, O_CREAT | O_EXCL | O_WRONLY, 0644);
            if (entry < 0)
                break;

            assert(close(entry) == 0);
        }
        assert(name[9] > 'a' && name[9] < 'z' && errno == ENOSPC);
        assert(write(fd, "disk", 4) == 4);
        puts("SDCARD_TEST: full");
    }
    else if (stat("/expect-rw", &info) == 0)
    {
        check_card(fd, 1);
        write_card();
        check_open_files();
        verify_save();
        assert(rename("/expect-rw", "/verify-save") == 0);
        puts("SDCARD_TEST: writable");
    }
    else if (stat("/verify-save", &info) == 0)
    {
        check_card(fd, 0);
        verify_save();
        puts("SDCARD_TEST: persisted");
    }
    else if (stat("/expect-card", &info) == 0)
    {
        check_card(fd, 0);
        puts("SDCARD_TEST: mounted");
    }
    else
    {
        assert(stat("/sd", &info) == -1 && count_name("/", "sd") == 0);
        assert(write(fd, "disk", 4) == 4);
        puts("SDCARD_TEST: absent");
    }

    char saved[4];
    assert(lseek(fd, 0, SEEK_SET) == 0);
    assert(read(fd, saved, sizeof(saved)) == 4 && memcmp(saved, "disk", 4) == 0);
    assert(close(fd) == 0);
    assert(stat("/saved", &info) == -1 && errno == ENOENT);
    assert(rename("/sd-save", "/saved") == 0 && unlink("/saved") == 0);
    return 0;
}
