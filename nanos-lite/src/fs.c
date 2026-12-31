#include <fs.h>
#include <device.h>
#include <poll.h>
#include "fs_path.h"
#include "fs_internal.h"

#include <stddef.h>

#ifdef NANOS_NET
#include <errno.h>
#include <net.h>
#endif

#if defined(__PLATFORM_NEMU)
#include <sys/synth.h>
#endif

/* Special devices receive the current byte offset. Stream devices ignore it. */
typedef size_t (*ReadFn)(void *buf, size_t offset, size_t len);
typedef size_t (*WriteFn)(const void *buf, size_t offset, size_t len);

// device.c
size_t serial_read(void *buf, size_t offset, size_t len);
size_t serial_write(const void *buf, size_t offset, size_t len);
size_t keyboard_read(void *buf, size_t offset, size_t len);
size_t mouse_read(void *buf, size_t offset, size_t len);
size_t framebuffer_size(void);
int framebuffer_ioctl(unsigned long request, void *argument);
size_t framebuffer_write(const void *buf, size_t offset, size_t len);
size_t audio_write(const void *buf, size_t offset, size_t len);
size_t audio_read(void *buf, size_t offset, size_t len);
int audio_ioctl(unsigned long request, void *argument);
#if defined(__PLATFORM_NEMU)
int synth_acquire(uint32_t model, int flags);
void synth_release(uint32_t model);
int synth_ioctl(uint32_t model, unsigned long request, void *argument);
size_t synth_read(uint32_t model, void *buf, size_t len);
size_t synth_write(uint32_t model, const void *buf, size_t len);

/* Bind the model to the device node. SpecialFile callbacks have no context
 * argument, and a stream's byte offset carries no device information. */
#define DEFINE_SYNTH_CALLBACKS(prefix, model)                                                                 \
    static int prefix##_acquire(int flags) { return synth_acquire(model, flags); }                           \
    static void prefix##_release(void) { synth_release(model); }                                              \
    static int prefix##_ioctl(unsigned long request, void *arg) { return synth_ioctl(model, request, arg); }  \
    static size_t prefix##_read(void *buf, size_t offset, size_t len)                                         \
    {                                                                                                         \
        (void)offset;                                                                                         \
        return synth_read(model, buf, len);                                                                   \
    }                                                                                                         \
    static size_t prefix##_write(const void *buf, size_t offset, size_t len)                                  \
    {                                                                                                         \
        (void)offset;                                                                                         \
        return synth_write(model, buf, len);                                                                  \
    }

DEFINE_SYNTH_CALLBACKS(sc55, SYNTH_MODEL_SC55)
DEFINE_SYNTH_CALLBACKS(sc88pro, SYNTH_MODEL_SC88PRO)
DEFINE_SYNTH_CALLBACKS(sd90, SYNTH_MODEL_SD90)
#undef DEFINE_SYNTH_CALLBACKS
#endif

typedef struct
{
    /*
     * Kernel-visible pathname.  Special files bypass the regular backend, so
     * these names are matched before any FAT32 or flat-image lookup.
     */
    const char *name;
    /*
     * Logical size for seek-bounded special files.  Stream-like devices keep
     * this as zero because their callbacks define the valid operation range.
     */
    size_t size;
    /* Callback used by fs_read() for this special descriptor. */
    ReadFn read;
    /* Callback used by fs_write() for this special descriptor. */
    WriteFn write;
    int (*ioctl)(unsigned long request, void *argument);
    /* Use the same access permissions for open(), stat() and fstat(). */
    unsigned permissions;
    /* Called once per open description, including final release on exit. */
    int (*acquire)(int flags);
    void (*release)(void);
} SpecialFile;

enum
{
    FD_STDIN,
    FD_STDOUT,
    FD_STDERR,
    FD_FRAMEBUFFER,
    FD_KEYBOARD,
    FD_RESERVED_DISPLAY, /* Preserve later inode numbers after retiring display info. */
    FD_AUDIO,
    FD_RESERVED, /* Keep the retired control inode free so later devices retain theirs. */
#if defined(__PLATFORM_NEMU)
    FD_SC55,
#endif
    /* Append new slots to preserve the inode numbers of existing devices. */
    FD_MOUSE,
    FD_SERIAL,
#if defined(__PLATFORM_NEMU)
    FD_SC88PRO,
    FD_SD90,
#endif
};

static SpecialFile special_files[] = {
    [FD_STDIN] = {.name = "stdin", .permissions = 0666u, .read = serial_read},
    [FD_STDOUT] = {.name = "stdout", .permissions = 0666u, .write = serial_write},
    [FD_STDERR] = {.name = "stderr", .permissions = 0666u, .write = serial_write},
    [FD_FRAMEBUFFER] = {.name = "/dev/framebuffer", .permissions = 0222u, .write = framebuffer_write, .ioctl = framebuffer_ioctl},
    [FD_KEYBOARD] = {.name = "/dev/keyboard", .permissions = 0444u, .read = keyboard_read},
    [FD_MOUSE] = {.name = "/dev/mouse", .permissions = 0444u, .read = mouse_read},
    [FD_SERIAL] = {.name = "/dev/serial", .permissions = 0666u, .read = serial_read, .write = serial_write},
    [FD_AUDIO] = {.name = "/dev/audio",
                  .permissions = 0666u,
                  .read = audio_read,
                  .write = audio_write,
                  .ioctl = audio_ioctl,
                  .acquire = audio_acquire,
                  .release = audio_release},
#if defined(__PLATFORM_NEMU)
#define SYNTH_DEVICE(path, prefix)                                                                                       \
    {.name = path, .permissions = 0666u, .read = prefix##_read, .write = prefix##_write, .ioctl = prefix##_ioctl,       \
     .acquire = prefix##_acquire, .release = prefix##_release}
    [FD_SC55] = SYNTH_DEVICE(SYNTH_PATH_SC55, sc55),
    [FD_SC88PRO] = SYNTH_DEVICE(SYNTH_PATH_SC88PRO, sc88pro),
    [FD_SD90] = SYNTH_DEVICE(SYNTH_PATH_SD90, sd90),
#undef SYNTH_DEVICE
#endif
};

enum
{
    NR_SPECIAL_FILES = sizeof(special_files) / sizeof(special_files[0])
};

typedef FsOpen OpenFile;

/* Open descriptions are shared by fork/dup; descriptor numbers remain local. */
#define FS_MAX_OPEN_DESCRIPTIONS 512
static OpenFile open_files[FS_MAX_OPEN_DESCRIPTIONS];
static FsProcess boot_files;
static FsProcess *active_files = &boot_files;

static int find_special_file(const char *pathname)
{
    for (int i = 0; i < NR_SPECIAL_FILES; i++)
    {
        if (special_files[i].name != NULL && strcmp(pathname, special_files[i].name) == 0)
        {
            return i;
        }
    }

    return -1;
}

/* Resolve parents before choosing a mount, so /bin/../sd enters the card
 * and /sd/.. returns to the system root. Check each directory before
 * dropping it: /missing/../file must not become a successful open. */
static const char *resolve_path(const char *name, char *buf, size_t capacity)
{
    const char *path = fs_normalise_path(name, buf, capacity);
    if (!path || !regular_fs_backend.volume)
        return path;

    const char *p = path;
    while (*p)
    {
        if (p[0] == '/' && p[1] == '.' && p[2] == '.' && (!p[3] || p[3] == '/'))
            break;

        p++;
    }

    if (!*p)
        return path;

    /* The output never overtakes the input, including when path == buf. */
    size_t used = 0;
    p = path;
    while (*p)
    {
        while (*p == '/')
            p++;

        const char *start = p;
        while (*p && *p != '/')
            p++;

        size_t length = p - start;
        if (!length || (length == 1 && start[0] == '.'))
            continue;

        if (length == 2 && start[0] == '.' && start[1] == '.')
        {
            if (used)
            {
                FsMetadata parent;
                buf[used] = '\0';
                if (regular_fs_backend.lookup(buf, &parent) != 0 || !parent.is_dir)
                    return NULL;

                do
                {
                    used--;
                } while (used && buf[used] != '/');
            }

            continue;
        }

        if (length + 2 > capacity - used)
            return NULL;

        buf[used++] = '/';
        memmove(buf + used, start, length);
        used += length;
    }

    buf[used] = '\0';
    return used ? buf : "/";
}

static FsVolume path_volume(const char *path)
{
    return regular_fs_backend.volume ? regular_fs_backend.volume(path) : (FsVolume){0};
}

static FsMetadata metadata_from_file(const FsFile *file, FsVolume volume)
{
    FsMetadata metadata;

    metadata.volume = volume;
    metadata.is_dir = 0;
    metadata.size = file->size;
    metadata.inode = file->u.fat32.dir_entry_offset != 0 ? file->u.fat32.dir_entry_offset : file->u.flat.disk_offset;
    return metadata;
}

static bool same_open_entry(const OpenFile *open, const FsMetadata *entry)
{
    return open->references && (open->kind == OPEN_REGULAR || open->kind == OPEN_DIRECTORY) &&
           open->metadata.volume.dev == entry->volume.dev && open->metadata.is_dir == entry->is_dir && open->metadata.inode == entry->inode;
}

/* Independent opens have their own offsets but must agree on the card file's
 * length and cluster chain, including after another handle truncates it. */
static void publish_card_file(FsVolume volume, const FsFile *file)
{
    if (!volume.dev || volume.read_only)
        return;

    FsMetadata entry = metadata_from_file(file, volume);
    for (size_t i = 0; i < FS_MAX_OPEN_DESCRIPTIONS; i++)
    {
        OpenFile *open = &open_files[i];
        if (same_open_entry(open, &entry))
        {
            open->file = *file;
            open->metadata.size = file->size;
        }
    }
}

/* FAT32 descriptors keep the physical directory slot for metadata writes.
 * Moving or reusing that slot while it is open could overwrite another file. */
static bool card_entry_open(FsVolume volume, const char *path)
{
    FsMetadata entry;
    if (!volume.dev || regular_fs_backend.lookup(path, &entry) != 0)
        return false;

    entry.volume = volume;
    for (size_t i = 0; i < FS_MAX_OPEN_DESCRIPTIONS; i++)
    {
        if (same_open_entry(&open_files[i], &entry))
            return true;
    }

    return false;
}

/*
 * Fill a project-owned syscall stat record from backend-neutral metadata.
 * Nanos-lite deliberately writes NanosStat instead of newlib's struct stat:
 * libos performs the libc-specific translation after the syscall returns, which
 * keeps the kernel filesystem independent from newlib's current RV32 layout.
 */
static void fill_stat_from_metadata(NanosStat *buf, const FsMetadata *metadata)
{
    memset(buf, 0, sizeof(*buf));
    buf->ino = metadata->inode;
    buf->mode = (metadata->is_dir ? NANOS_S_IFDIR : NANOS_S_IFREG) | (metadata->is_dir ? 0755u : 0644u);
    buf->dev = metadata->volume.dev;
    if (metadata->volume.read_only)
    {
        buf->mode &= ~0222u;
    }

    buf->nlink = metadata->is_dir ? 2u : 1u;
    buf->size = (int64_t)metadata->size;
    buf->blksize = 512;
    buf->blocks = (int64_t)(((uint64_t)metadata->size + 511u) / 512u);
}

/*
 * Fill a project-owned syscall stat record for a special file descriptor.
 */
static void fill_stat_from_special(NanosStat *buf, int fd)
{
    memset(buf, 0, sizeof(*buf));
    buf->ino = (uint64_t)(fd + 1);
    buf->mode = NANOS_S_IFCHR | special_files[fd].permissions;
    buf->nlink = 1;
    buf->size = (int64_t)special_files[fd].size;
    buf->blksize = 512;
    buf->blocks = (int64_t)((special_files[fd].size + 511u) / 512u);
}

static OpenFile *open_file(int fd)
{
    if (fd < 0 || fd >= FS_MAX_DESCRIPTORS)
    {
        return NULL;
    }

    return active_files->entries[fd].open;
}

static int vacant_descriptor(const FsProcess *process, int minimum)
{
    for (int fd = minimum; fd < FS_MAX_DESCRIPTORS; fd++)
    {
        if (process->entries[fd].open == NULL)
        {
            return fd;
        }
    }

    return -FS_EMFILE;
}

static int allocate_fd(OpenKind kind, int flags)
{
    int fd = vacant_descriptor(active_files, 0);

    if (fd < 0)
    {
        return fd;
    }

    for (size_t i = 0; i < FS_MAX_OPEN_DESCRIPTIONS; i++)
    {
        OpenFile *open = &open_files[i];

        if (open->references == 0)
        {
            memset(open, 0, sizeof(*open));
            open->kind = kind;
            open->references = 1;
            open->flags = flags & (FS_O_ACCMODE | FS_O_APPEND | FS_O_NONBLOCK | FS_O_DIRECTORY);
            open->readable = (flags & FS_O_ACCMODE) != FS_O_WRONLY;
            open->writable = (flags & FS_O_ACCMODE) != FS_O_RDONLY;
            active_files->entries[fd].open = open;
            active_files->entries[fd].flags = (flags & FS_O_CLOEXEC) != 0 ? FS_FD_CLOEXEC : 0;
            return fd;
        }
    }

    return -FS_ENFILE;
}

static void release_description(OpenFile *open)
{
    assert(open != NULL && open->references > 0);

    if (--open->references != 0)
    {
        return;
    }

    if (open->kind == OPEN_REGULAR)
    {
        regular_fs_backend.close(&open->file);
    }
    else if (open->kind == OPEN_SPECIAL && special_files[open->special].release != NULL)
    {
        special_files[open->special].release();
    }
    else if (open->kind == OPEN_PIPE_READ || open->kind == OPEN_PIPE_WRITE)
    {
        if (open->pipe != NULL)
        {
            fs_pipe_close(open->pipe, open->kind == OPEN_PIPE_WRITE);
        }
    }
    else if (open->kind == OPEN_MEMORY && open->memory != NULL)
    {
        fs_memory_close(open->memory);
    }
#ifdef NANOS_NET
    else if (open->kind == OPEN_SOCKET && open->socket != NULL)
    {
        net_close(open->socket);
    }
#endif

    memset(open, 0, sizeof(*open));
}

static void close_descriptor(FsProcess *process, int fd)
{
    FsDescriptor *descriptor = &process->entries[fd];

    if (descriptor->open != NULL)
    {
        release_description(descriptor->open);
        /* Wait registrations refer to the fd and its generation. Closing a
         * descriptor cancels them even if open or dup2 immediately reuses it. */
        unsigned next = descriptor->generation + 1;
        *descriptor = (FsDescriptor){.generation = next};
    }
}

void fs_process_switch(FsProcess *process)
{
    active_files = process != NULL ? process : &boot_files;
}

void fs_process_close_all(FsProcess *process)
{
    for (int fd = 0; fd < FS_MAX_DESCRIPTORS; fd++)
    {
        close_descriptor(process, fd);
    }
}

int fs_process_init(FsProcess *process)
{
    FsProcess *previous = active_files;
    memset(process, 0, sizeof(*process));
    fs_process_switch(process);

    for (int special = FD_STDIN; special <= FD_STDERR; special++)
    {
        int fd = allocate_fd(OPEN_SPECIAL, special == FD_STDIN ? FS_O_RDONLY : FS_O_WRONLY);

        if (fd < 0)
        {
            fs_process_close_all(process);
            fs_process_switch(previous);
            return fd;
        }

        open_file(fd)->special = special;
    }

    fs_process_switch(previous);
    return 0;
}

void fs_process_clone(FsProcess *destination, const FsProcess *source)
{
    assert(destination != source);
    memcpy(destination, source, sizeof(*destination));

    for (int fd = 0; fd < FS_MAX_DESCRIPTORS; fd++)
    {
        if (destination->entries[fd].open != NULL)
        {
            destination->entries[fd].open->references++;
        }
    }
}

void fs_process_drop_audio(FsProcess *process)
{
    /* A spawned group's stream belongs to that group alone. The manager
     * keeps its reference, so dropping the clone cannot release its endpoint. */
    for (int fd = 0; fd < FS_MAX_DESCRIPTORS; fd++)
    {
        OpenFile *open = process->entries[fd].open;
        if (open && open->kind == OPEN_SPECIAL && open->special == FD_AUDIO)
        {
            close_descriptor(process, fd);
        }
    }
}

void fs_process_exec(FsProcess *process)
{
    for (int fd = 0; fd < FS_MAX_DESCRIPTORS; fd++)
    {
        if ((process->entries[fd].flags & FS_FD_CLOEXEC) != 0)
        {
            close_descriptor(process, fd);
        }
    }
}

void init_fs(void)
{
    /* Only visible pixels are addressable, even if the GPU reserves more RAM. */
    special_files[FD_FRAMEBUFFER].size = framebuffer_size();
    assert(regular_fs_backend.init() == 0);
    assert(fs_process_init(&boot_files) == 0);
}

int fs_open(const char *pathname, int flags, int mode)
{
    char path_buffer[FS_NORMALISED_PATH_MAX];
    (void)mode;

    if (pathname == NULL || (flags & FS_O_ACCMODE) == FS_O_ACCMODE)
    {
        return -FS_EINVAL;
    }

    /* Legacy stdio aliases are matched before normalising ordinary paths. */
    int special = find_special_file(pathname);
    const char *path = pathname;

    if (special < 0)
    {
        path = resolve_path(pathname, path_buffer, sizeof(path_buffer));

        if (path == NULL)
        {
            return -FS_EINVAL;
        }

        special = find_special_file(path);
    }

    if (special >= 0)
    {
        if ((flags & FS_O_DIRECTORY) != 0)
        {
            return -20; /* ENOTDIR */
        }

        SpecialFile *device = &special_files[special];
        const int access = flags & FS_O_ACCMODE;

        if ((access != FS_O_WRONLY && !(device->permissions & 0444u)) ||
            (access != FS_O_RDONLY && !(device->permissions & 0222u)))
        {
            return -FS_EACCES;
        }

        if (device->acquire != NULL)
        {
            int error = device->acquire(flags);
            if (error < 0)
                return error;
        }

        int fd = allocate_fd(OPEN_SPECIAL, flags);

        if (fd >= 0)
        {
            open_file(fd)->special = special;
        }
        else if (device->release != NULL)
        {
            device->release();
        }

        return fd;
    }

    /* Check the mount before O_CREAT can fall through to the system disk. */
    const FsVolume volume = path_volume(path);
    if (volume.read_only && (flags & (FS_O_ACCMODE | FS_O_CREAT | FS_O_TRUNC | FS_O_APPEND)))
        return -FS_EROFS;

    if ((flags & FS_O_DIRECTORY) != 0)
    {
        FsDir directory;

        if (regular_fs_backend.opendir(path, &directory) != 0)
        {
            return -20;
        }

        int fd = allocate_fd(OPEN_DIRECTORY, flags);

        if (fd < 0)
        {
            return fd;
        }

        OpenFile *open = open_file(fd);
        open->dir = directory;
        open->readable = 1;
        open->writable = 0;

        if (regular_fs_backend.lookup(path, &open->metadata) != 0)
        {
            open->metadata.is_dir = 1;
            open->metadata.inode = directory.u.fat32.first_cluster;
        }

        open->metadata.volume = volume;
        return fd;
    }

    FsFile file;
    bool exists = regular_fs_backend.open(path, &file) == 0;

    if (exists && (flags & (FS_O_CREAT | FS_O_EXCL)) == (FS_O_CREAT | FS_O_EXCL))
    {
        regular_fs_backend.close(&file);
        return -17; /* EEXIST */
    }

    if (!exists)
    {
        if (!(flags & FS_O_CREAT))
            return -FS_ENOENT;

        int result = regular_fs_backend.create(path, &file);
        if (result != 0)
            return result == -1 ? -FS_ENOENT : result;
    }

    if ((flags & FS_O_TRUNC) != 0 &&
        ((flags & FS_O_ACCMODE) == FS_O_RDONLY || regular_fs_backend.truncate(&file, 0) != 0))
    {
        regular_fs_backend.close(&file);
        return -FS_EINVAL;
    }

    if (flags & FS_O_TRUNC)
        publish_card_file(volume, &file);

    int fd = allocate_fd(OPEN_REGULAR, flags);

    if (fd < 0)
    {
        regular_fs_backend.close(&file);
        return fd;
    }

    OpenFile *open = open_file(fd);
    open->file = file;
    open->metadata = metadata_from_file(&file, volume);
    open->offset = (flags & FS_O_APPEND) != 0 ? file.size : 0;
    return fd;
}

size_t fs_read(int fd, void *buffer, size_t length)
{
    OpenFile *open = open_file(fd);

    if (open == NULL || !open->readable)
    {
        return (size_t)-FS_EBADF;
    }

    if (buffer == NULL && length != 0)
    {
        return (size_t)-FS_EFAULT;
    }

    if (open->kind == OPEN_SPECIAL)
    {
        SpecialFile *special = &special_files[open->special];
        return special->read != NULL ? special->read(buffer, open->offset, length) : (size_t)-FS_EBADF;
    }

    if (open->kind == OPEN_PIPE_READ)
    {
        return fs_pipe_read(open->pipe, buffer, length);
    }

#ifdef NANOS_NET
    if (open->kind == OPEN_SOCKET)
    {
        return (size_t)net_recv(open->socket, buffer, length);
    }
#endif

    size_t result;

    if (open->kind == OPEN_MEMORY)
    {
        result = fs_memory_read(open->memory, open->offset, buffer, length);
    }
    else if (open->kind == OPEN_REGULAR)
    {
        result = regular_fs_backend.read(&open->file, open->offset, buffer, length);
        if (open->metadata.volume.dev && !result && length && open->offset < open->file.size)
            return (size_t)-FS_EIO;
    }
    else
    {
        return (size_t)-21; /* EISDIR */
    }

    if ((intptr_t)result >= 0)
    {
        open->offset += result;
    }

    return result;
}

size_t fs_write(int fd, const void *buffer, size_t length)
{
    OpenFile *open = open_file(fd);

    if (open == NULL || !open->writable)
    {
        return (size_t)-FS_EBADF;
    }

    if (buffer == NULL && length != 0)
    {
        return (size_t)-FS_EFAULT;
    }

    if (open->kind == OPEN_SPECIAL)
    {
        SpecialFile *special = &special_files[open->special];
        return special->write != NULL ? special->write(buffer, open->offset, length) : (size_t)-FS_EBADF;
    }

    if (open->kind == OPEN_PIPE_WRITE)
    {
        return fs_pipe_write(open->pipe, buffer, length);
    }

#ifdef NANOS_NET
    if (open->kind == OPEN_SOCKET)
    {
        return (size_t)net_send(open->socket, buffer, length);
    }
#endif

    if ((open->flags & FS_O_APPEND) != 0)
    {
        open->offset = open->kind == OPEN_MEMORY ? fs_memory_size(open->memory) : open->file.size;
    }

    size_t result;

    if (open->kind == OPEN_MEMORY)
    {
        result = fs_memory_write(open->memory, open->offset, buffer, length);
    }
    else if (open->kind == OPEN_REGULAR)
    {
        result = regular_fs_backend.write(&open->file, open->offset, buffer, length);
        if (open->metadata.volume.dev && !result && length)
            return (size_t)-FS_EIO;

        if (open->file.size != open->metadata.size)
            publish_card_file(open->metadata.volume, &open->file);
    }
    else
    {
        return (size_t)-FS_EBADF;
    }

    if ((intptr_t)result >= 0)
    {
        open->offset += result;
        open->metadata.size = open->file.size;
    }

    return result;
}

static size_t seek_offset(size_t current, size_t size, size_t offset, int whence)
{
    size_t base;

    switch (whence)
    {
    case SEEK_SET:
        base = 0;
        break;
    case SEEK_CUR:
        base = current;
        break;
    case SEEK_END:
        base = size;
        break;
    default:
        return (size_t)-FS_EINVAL;
    }

    intptr_t displacement = (intptr_t)offset;

    if (displacement < 0)
    {
        size_t magnitude = (size_t)(-(displacement + 1)) + 1;

        if (magnitude > base)
        {
            return (size_t)-FS_EINVAL;
        }

        return base - magnitude;
    }

    if (base > (size_t)INTPTR_MAX - offset)
    {
        return (size_t)-FS_EINVAL;
    }

    return base + offset;
}

size_t fs_lseek(int fd, size_t offset, int whence)
{
    OpenFile *open = open_file(fd);

    if (open == NULL)
    {
        return (size_t)-FS_EBADF;
    }

    if (open->kind == OPEN_PIPE_READ || open->kind == OPEN_PIPE_WRITE || open->kind == OPEN_SOCKET)
    {
        return (size_t)-FS_ESPIPE;
    }

    if (open->kind == OPEN_DIRECTORY)
    {
        if (whence != SEEK_SET || offset != 0)
        {
            return (size_t)-FS_EINVAL;
        }

        open->dir.u.fat32.next_entry_index = 0;
        open->offset = 0;
        return 0;
    }

    size_t result;

    if (open->kind == OPEN_REGULAR)
    {
        result = regular_fs_backend.lseek(&open->file, open->offset, offset, whence);
    }
    else
    {
        size_t size = open->kind == OPEN_MEMORY ? fs_memory_size(open->memory) : special_files[open->special].size;
        result = seek_offset(open->offset, size, offset, whence);

        if (open->kind == OPEN_SPECIAL && (intptr_t)result >= 0 && result > size)
        {
            return (size_t)-FS_EINVAL;
        }
    }

    if ((intptr_t)result >= 0)
    {
        open->offset = result;
    }

    return result;
}

int fs_close(int fd)
{
    if (open_file(fd) == NULL)
    {
        return -FS_EBADF;
    }

    close_descriptor(active_files, fd);
    return 0;
}

static int duplicate_from(int fd, int minimum, unsigned descriptor_flags)
{
    OpenFile *open = open_file(fd);

    if (open == NULL)
    {
        return -FS_EBADF;
    }

    if (minimum < 0 || minimum >= FS_MAX_DESCRIPTORS)
    {
        return -FS_EINVAL;
    }

    int destination = vacant_descriptor(active_files, minimum);

    if (destination >= 0)
    {
        open->references++;
        active_files->entries[destination].open = open;
        active_files->entries[destination].flags = descriptor_flags;
    }

    return destination;
}

int fs_dup(int fd)
{
    return duplicate_from(fd, 0, 0);
}

int fs_dup2(int fd, int destination)
{
    OpenFile *open = open_file(fd);

    if (open == NULL || destination < 0 || destination >= FS_MAX_DESCRIPTORS)
    {
        return -FS_EBADF;
    }

    if (fd != destination)
    {
        /* Retain first: both numbers may already name the same description. */
        open->references++;
        close_descriptor(active_files, destination);
        active_files->entries[destination].open = open;
        active_files->entries[destination].flags = 0;
    }

    return destination;
}

int fs_ioctl(int fd, unsigned long request, void *argument)
{
    OpenFile *open = open_file(fd);
    if (open == NULL)
        return -FS_EBADF;

    if (open->kind != OPEN_SPECIAL || special_files[open->special].ioctl == NULL)
        return -FS_ENOTTY;

    return special_files[open->special].ioctl(request, argument);
}

int fs_fcntl(int fd, int command, uintptr_t argument)
{
    OpenFile *open = open_file(fd);

    if (open == NULL)
    {
        return -FS_EBADF;
    }

    switch (command)
    {
    case 0: /* F_DUPFD */
        return duplicate_from(fd, (int)argument, 0);
    case 1: /* F_GETFD */
        return (int)active_files->entries[fd].flags;
    case 2: /* F_SETFD */
        active_files->entries[fd].flags = (unsigned)argument & FS_FD_CLOEXEC;
        return 0;
    case 3: /* F_GETFL */
        return open->flags;
    case 4: /* F_SETFL: access mode is fixed when the description is opened. */
        open->flags = (open->flags & ~(FS_O_APPEND | FS_O_NONBLOCK)) | ((int)argument & (FS_O_APPEND | FS_O_NONBLOCK));
        return 0;
    case 14: /* F_DUPFD_CLOEXEC */
        return duplicate_from(fd, (int)argument, FS_FD_CLOEXEC);
    default:
        return -FS_EINVAL;
    }
}

int fs_pipe2(int descriptors[2], int flags)
{
    if (descriptors == NULL)
    {
        return -FS_EFAULT;
    }

    if ((flags & ~(FS_O_NONBLOCK | FS_O_CLOEXEC)) != 0)
    {
        return -FS_EINVAL;
    }

    int read_fd = allocate_fd(OPEN_PIPE_READ, flags | FS_O_RDONLY);

    if (read_fd < 0)
    {
        return read_fd;
    }

    int write_fd = allocate_fd(OPEN_PIPE_WRITE, flags | FS_O_WRONLY);

    if (write_fd < 0)
    {
        fs_close(read_fd);
        return write_fd;
    }

    FsPipe *pipe = fs_pipe_new();

    if (pipe == NULL)
    {
        fs_close(read_fd);
        fs_close(write_fd);
        return -FS_ENFILE;
    }

    open_file(read_fd)->pipe = pipe;
    open_file(write_fd)->pipe = pipe;
    descriptors[0] = read_fd;
    descriptors[1] = write_fd;
    return 0;
}

bool fs_is_nonblocking(int fd)
{
    OpenFile *open = open_file(fd);
    return open != NULL && (open->flags & FS_O_NONBLOCK) != 0;
}

static bool serial_input(const OpenFile *open)
{
    return open->readable && (open->special == FD_STDIN || open->special == FD_SERIAL);
}

bool fs_would_block(int fd, bool writing, size_t length)
{
    OpenFile *open = open_file(fd);

    if (open && open->kind == OPEN_SPECIAL)
    {
        /* After EAGAIN, let the wait path recheck readiness. Sampling the
         * UART here could leak EAGAIN to a blocking reader if a byte arrived
         * between the failed read and this check. */
        return writing ? open->special == FD_AUDIO : length && serial_input(open);
    }

    if (open == NULL || open->kind != (writing ? OPEN_PIPE_WRITE : OPEN_PIPE_READ))
    {
        return false;
    }

    return fs_pipe_blocked(open->pipe, writing, length);
}

int fs_poll_events(const FsProcess *process, int fd, int events, size_t length, int display, int group)
{
    if (fd < 0)
    {
        return 0;
    }

    if (fd >= FS_MAX_DESCRIPTORS || process->entries[fd].open == NULL)
    {
        return POLLNVAL;
    }

    const OpenFile *open = process->entries[fd].open;
    int ready = (open->readable ? POLLIN : 0) | (open->writable ? POLLOUT : 0);

    if (open->kind == OPEN_PIPE_READ || open->kind == OPEN_PIPE_WRITE)
    {
        ready = fs_pipe_events(open->pipe, open->kind == OPEN_PIPE_WRITE, length);
    }
    else if (open->kind == OPEN_SPECIAL)
    {
        if (serial_input(open))
        {
            ready = (ready & POLLOUT) | device_serial_events();
        }
        else if (open->special == FD_KEYBOARD || open->special == FD_MOUSE)
        {
            ready = device_input_pending(display, open->special == FD_MOUSE) ? POLLIN : 0;
        }
        else if (open->special == FD_AUDIO)
        {
            ready = POLLIN | (device_audio_writable(group) ? POLLOUT : 0);
        }
    }
#ifdef NANOS_NET
    else if (open->kind == OPEN_SOCKET)
    {
        ready = net_poll_events(open->socket);
    }
#endif

    return ready & (events | POLLERR | POLLHUP | POLLNVAL);
}

#ifdef NANOS_NET
int fs_socket(int domain, int type, int protocol)
{
    const int fd = allocate_fd(OPEN_SOCKET, FS_O_RDWR);

    if (fd < 0)
    {
        return fd;
    }

    const int result = net_socket(domain, type, protocol, &open_file(fd)->socket);

    if (result < 0)
    {
        // Return the descriptor even when the socket pool is exhausted.
        fs_close(fd);
        return result;
    }

    return fd;
}

int fs_check_socket(int fd)
{
    const OpenFile *open = open_file(fd);

    if (open == NULL)
    {
        return -FS_EBADF;
    }

    return open->kind == OPEN_SOCKET ? 0 : -ENOTSOCK;
}

static int check_socket_address(int fd, const NanosSockAddr4 *address, size_t length)
{
    const int error = fs_check_socket(fd);

    if (error < 0)
    {
        return error;
    }

    if (length < sizeof(*address))
    {
        return -FS_EINVAL;
    }

    return address == NULL ? -FS_EFAULT : 0;
}

int fs_connect(int fd, const NanosSockAddr4 *address, size_t length)
{
    const int error = check_socket_address(fd, address, length);
    return error < 0 ? error : net_connect(open_file(fd)->socket, address);
}

int fs_bind(int fd, const NanosSockAddr4 *address, size_t length)
{
    const int error = check_socket_address(fd, address, length);
    return error < 0 ? error : net_bind(open_file(fd)->socket, address);
}

int fs_listen(int fd, int backlog)
{
    const int error = fs_check_socket(fd);
    return error < 0 ? error : net_listen(open_file(fd)->socket, backlog);
}

int fs_accept(int fd, NanosSockAddr4 *peer)
{
    const int error = fs_check_socket(fd);
    if (error < 0)
    {
        return error;
    }

    /* Reserve a fresh open description before consuming the queue head.
     * EMFILE and ENFILE must leave the pending connection available. */
    const int client = allocate_fd(OPEN_SOCKET, FS_O_RDWR);
    if (client < 0)
    {
        return client;
    }

    const int result = net_accept(open_file(fd)->socket, peer, &open_file(client)->socket);
    if (result < 0)
    {
        fs_close(client);
        return result;
    }

    return client;
}

intptr_t fs_send(int fd, const void *buffer, size_t length)
{
    const int error = fs_check_socket(fd);
    return error < 0 ? error : (intptr_t)fs_write(fd, buffer, length);
}

intptr_t fs_recv(int fd, void *buffer, size_t length)
{
    const int error = fs_check_socket(fd);
    return error < 0 ? error : (intptr_t)fs_read(fd, buffer, length);
}
#endif

int fs_memfd_create(const char *name, unsigned flags)
{
    if (name == NULL)
    {
        return -FS_EFAULT;
    }

    if ((flags & ~1u) != 0)
    {
        return -FS_EINVAL;
    }

    /* Names are diagnostic labels, not paths or a shared-memory namespace. */
    size_t length = 0;

    while (name[length] != '\0' && length <= 249)
    {
        length++;
    }

    if (length > 249)
    {
        return -FS_EINVAL;
    }

    int fd = allocate_fd(OPEN_MEMORY, FS_O_RDWR | ((flags & 1u) != 0 ? FS_O_CLOEXEC : 0));

    if (fd < 0)
    {
        return fd;
    }

    FsMemoryFile *file = fs_memory_new();

    if (file == NULL)
    {
        fs_close(fd);
        return -FS_ENFILE;
    }

    open_file(fd)->memory = file;
    return fd;
}

int fs_memfd_acquire(int fd, size_t offset, size_t length, int prot, void **object)
{
    OpenFile *open = open_file(fd);

    if (open == NULL)
    {
        return -FS_EBADF;
    }

    /* PROT_READ/PROT_WRITE use the shared userspace values 1 and 2. */
    if (open->kind != OPEN_MEMORY || object == NULL || !open->readable ||
        ((prot & 2) != 0 && !open->writable) || (prot & ~3) != 0)
    {
        return -FS_EINVAL;
    }

    size_t size = fs_memory_size(open->memory);

    if (offset % PGSIZE != 0 || length == 0 || offset > size || length > size - offset)
    {
        return -FS_EINVAL;
    }

    fs_memfd_retain(open->memory);
    *object = open->memory;
    return 0;
}

/*
 * Fill metadata for a path.
 */
int fs_stat(const char *pathname, NanosStat *buf)
{
    int fd;
    FsMetadata metadata;
    char path_buf[FS_NORMALISED_PATH_MAX];
    const char *path;

    if (pathname == 0 || buf == 0)
    {
        return -1;
    }

    /*
     * Preserve support for legacy non-absolute special names before applying
     * root-based normalisation to regular filesystem paths.
     */
    fd = find_special_file(pathname);

    if (fd >= 0)
    {
        fill_stat_from_special(buf, fd);
        return 0;
    }

    path = resolve_path(pathname, path_buf, sizeof(path_buf));

    if (path == 0)
    {
        return -1;
    }

    /*
     * Also accept app-relative special paths such as "dev/framebuffer" by
     * matching the rooted form against the special-file table.
     */
    fd = find_special_file(path);

    if (fd >= 0)
    {
        fill_stat_from_special(buf, fd);
        return 0;
    }

    if (regular_fs_backend.lookup(path, &metadata) != 0)
    {
        return -1;
    }

    metadata.volume = path_volume(path);
    fill_stat_from_metadata(buf, &metadata);
    return 0;
}


int fs_fstat(int fd, NanosStat *buffer)
{
    OpenFile *open = open_file(fd);

    if (open == NULL)
    {
        return -FS_EBADF;
    }

    if (buffer == NULL)
    {
        return -FS_EFAULT;
    }

    if (open->kind == OPEN_SPECIAL)
    {
        fill_stat_from_special(buffer, open->special);
        return 0;
    }

    FsMetadata metadata = open->metadata;

    if (open->kind == OPEN_REGULAR)
    {
        metadata.size = open->file.size;
    }
    else if (open->kind == OPEN_MEMORY)
    {
        metadata.size = fs_memory_size(open->memory);
    }

    fill_stat_from_metadata(buffer, &metadata);

    if (open->kind == OPEN_PIPE_READ || open->kind == OPEN_PIPE_WRITE)
    {
        buffer->mode = 0010000u | 0600u; /* S_IFIFO */
    }
#ifdef NANOS_NET
    else if (open->kind == OPEN_SOCKET)
    {
        buffer->mode = NANOS_S_IFSOCK | 0600u;
    }
#endif

    return 0;
}

/*
 * Copy one backend-neutral directory entry into the fixed Nanos syscall record.
 * The record is larger than most names need, but it avoids embedding a libc
 * variable-length dirent layout in the kernel.  libos later packs this record
 * into whatever struct dirent shape newlib currently uses.
 */
static int fill_nanos_dirent(NanosDirent *dent, const FsDirent *entry, int64_t next_offset)
{
    const size_t name_len = strlen(entry->name);

    if (name_len > NANOS_NAME_MAX)
    {
        return -1;
    }

    memset(dent, 0, sizeof(*dent));
    dent->ino = entry->metadata.inode;
    dent->off = next_offset;
    dent->type = entry->metadata.is_dir ? NANOS_DT_DIR : NANOS_DT_REG;
    memcpy(dent->name, entry->name, name_len + 1u);
    return 0;
}

/*
 * Return fixed-size NanosDirent records for an open directory descriptor.
 */
int fs_getdents(int fd, void *buf, int len)
{
    unsigned char *dst = buf;
    size_t used = 0;
    const size_t record_len = sizeof(NanosDirent);

    if (buf == NULL || len <= 0 || (size_t)len < record_len)
    {
        return -1;
    }

    OpenFile *open = open_file(fd);

    if (open == NULL || open->kind != OPEN_DIRECTORY)
    {
        return -1;
    }

    while (used + record_len <= (size_t)len)
    {
        FsDir saved_dir = open->dir;
        FsDirent entry;
        const int ret = regular_fs_backend.readdir(&open->dir, &entry);
        const int64_t next_offset = (int64_t)open->dir.u.fat32.next_entry_index;

        if (ret < 0)
        {
            return used != 0 ? (int)used : -1;
        }

        if (ret == 0)
        {
            break;
        }

        /* A raw getdents destination may start at any mapped byte. */
        NanosDirent record;
        if (fill_nanos_dirent(&record, &entry, next_offset) != 0)
        {
            open->dir = saved_dir;

            if (used == 0)
            {
                return -1;
            }

            break;
        }

        memcpy(dst + used, &record, record_len);
        used += record_len;
        open->offset = open->dir.u.fat32.next_entry_index;
    }

    return (int)used;
}


int fs_ftruncate(int fd, size_t size)
{
    OpenFile *open = open_file(fd);

    if (open == NULL || !open->writable)
    {
        return -FS_EBADF;
    }

    if (open->kind == OPEN_MEMORY)
    {
        return fs_memory_resize(open->memory, size);
    }

    if (open->kind != OPEN_REGULAR)
    {
        return -FS_EINVAL;
    }

    int result = regular_fs_backend.truncate(&open->file, size);

    if (result == 0)
    {
        open->metadata.size = open->file.size;
        publish_card_file(open->metadata.volume, &open->file);
    }

    return result;
}

/*
 * Resize a regular file by pathname.
 */
int fs_truncate(const char *pathname, size_t size)
{
    FsFile file;
    int ret;
    char path_buf[FS_NORMALISED_PATH_MAX];
    const char *path;

    /*
     * Path-based operations all normalise at the VFS boundary.  Backends keep
     * their simpler contract: they only ever receive absolute Navy paths.
     */
    path = resolve_path(pathname, path_buf, sizeof(path_buf));

    if (path && path_volume(path).read_only)
        return -FS_EROFS;

    if (path == 0 || regular_fs_backend.open(path, &file) != 0)
    {
        return -1;
    }

    ret = regular_fs_backend.truncate(&file, size);
    if (ret == 0)
        publish_card_file(path_volume(path), &file);

    regular_fs_backend.close(&file);
    return ret;
}

/*
 * Remove a regular file.
 */
int fs_unlink(const char *pathname)
{
    char path_buf[FS_NORMALISED_PATH_MAX];
    const char *path = resolve_path(pathname, path_buf, sizeof(path_buf));

    if (path == 0)
    {
        return -1;
    }

    FsVolume volume = path_volume(path);
    if (volume.read_only)
        return -FS_EROFS;

    return card_entry_open(volume, path) ? -FS_EBUSY : regular_fs_backend.unlink(path);
}

/*
 * Create a directory.  mode is accepted for POSIX compatibility but FAT32
 * cannot persist Unix permission bits.
 */
int fs_mkdir(const char *pathname, int mode)
{
    char path_buf[FS_NORMALISED_PATH_MAX];
    const char *path;

    (void)mode;

    path = resolve_path(pathname, path_buf, sizeof(path_buf));

    if (path == 0)
    {
        return -1;
    }

    return path_volume(path).read_only ? -FS_EROFS : regular_fs_backend.mkdir(path);
}

/*
 * Remove an empty directory.
 */
int fs_rmdir(const char *pathname)
{
    char path_buf[FS_NORMALISED_PATH_MAX];
    const char *path = resolve_path(pathname, path_buf, sizeof(path_buf));

    if (path == 0)
    {
        return -1;
    }

    FsVolume volume = path_volume(path);
    if (volume.read_only)
        return -FS_EROFS;

    return card_entry_open(volume, path) ? -FS_EBUSY : regular_fs_backend.rmdir(path);
}

/*
 * Rename a regular file or supported directory entry.
 */
int fs_rename(const char *old_path, const char *new_path)
{
    char old_buf[FS_NORMALISED_PATH_MAX];
    char new_buf[FS_NORMALISED_PATH_MAX];

    /*
     * Each side of rename may be relative.  Use two buffers because
     * resolve_path() returns the caller-provided buffer for relative input;
     * sharing one buffer would let the second path overwrite the first.
     */
    const char *normalised_old = resolve_path(old_path, old_buf, sizeof(old_buf));
    const char *normalised_new = resolve_path(new_path, new_buf, sizeof(new_buf));

    if (normalised_old == 0 || normalised_new == 0)
    {
        return -1;
    }

    const FsVolume source = path_volume(normalised_old);
    const FsVolume target = path_volume(normalised_new);
    if (source.read_only || target.read_only)
        return -FS_EROFS;

    if (source.dev != target.dev)
        return -FS_EXDEV;

    if (card_entry_open(source, normalised_old) || card_entry_open(target, normalised_new))
        return -FS_EBUSY;

    return regular_fs_backend.rename(normalised_old, normalised_new);
}
