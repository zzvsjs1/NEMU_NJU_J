#include "fs_internal.h"
#include <poll.h>

// One page also matches the maximum write size guaranteed atomic by this pipe.
enum
{
    FS_PIPE_CAPACITY = PGSIZE,
    // System-wide pools count each object once across fork() and dup().
    FS_MAX_PIPES = 64,
    FS_MAX_MEMORY_FILES = 64,
};

struct FsPipe
{
    unsigned readers;
    unsigned writers;
    size_t head;
    size_t used;
    uint8_t bytes[FS_PIPE_CAPACITY];
};

static FsPipe pipes[FS_MAX_PIPES];

FsPipe *fs_pipe_new(void)
{
    for (size_t i = 0; i < FS_MAX_PIPES; i++)
    {
        FsPipe *pipe = &pipes[i];

        if (pipe->readers == 0 && pipe->writers == 0)
        {
            memset(pipe, 0, sizeof(*pipe));
            pipe->readers = 1;
            pipe->writers = 1;
            return pipe;
        }
    }

    return NULL;
}

void fs_pipe_close(FsPipe *pipe, bool writing)
{
    unsigned *references = writing ? &pipe->writers : &pipe->readers;
    assert(*references > 0);
    (*references)--;
}

bool fs_pipe_blocked(const FsPipe *pipe, bool writing, size_t length)
{
    if (writing)
    {
        // The readiness test must match fs_pipe_write(). An atomic write
        // needs the full request, whereas a larger write can make partial progress.
        size_t minimum = length <= FS_PIPE_CAPACITY ? length : 1;
        return pipe->readers != 0 && FS_PIPE_CAPACITY - pipe->used < minimum;
    }

    return pipe->writers != 0 && pipe->used == 0;
}

int fs_pipe_events(const FsPipe *pipe, bool writing, size_t length)
{
    if (writing)
    {
        if (!pipe->readers)
        {
            return POLLERR;
        }

        return fs_pipe_blocked(pipe, true, length) ? 0 : POLLOUT;
    }

    // Data queued before the final close remains readable alongside HUP.
    return (pipe->used ? POLLIN : 0) | (pipe->writers ? 0 : POLLHUP);
}

size_t fs_pipe_read(FsPipe *pipe, void *buffer, size_t length)
{
    if (length == 0)
    {
        return 0;
    }

    if (pipe->used == 0)
    {
        // EOF is observable only after the last write description is closed.
        return pipe->writers == 0 ? 0 : (size_t)-FS_EAGAIN;
    }

    size_t count = length < pipe->used ? length : pipe->used;
    size_t first = FS_PIPE_CAPACITY - pipe->head;

    if (first > count)
    {
        first = count;
    }

    memcpy(buffer, pipe->bytes + pipe->head, first);
    memcpy((uint8_t *)buffer + first, pipe->bytes, count - first);
    pipe->head = (pipe->head + count) % FS_PIPE_CAPACITY;
    pipe->used -= count;
    return count;
}

size_t fs_pipe_write(FsPipe *pipe, const void *buffer, size_t length)
{
    if (length == 0)
    {
        return 0;
    }

    if (pipe->readers == 0)
    {
        return (size_t)-FS_EPIPE;
    }

    const size_t available = FS_PIPE_CAPACITY - pipe->used;

    // A small control message must never be split between competing writers.
    if (available == 0 || (length <= FS_PIPE_CAPACITY && available < length))
    {
        return (size_t)-FS_EAGAIN;
    }

    size_t count = length < available ? length : available;
    size_t tail = (pipe->head + pipe->used) % FS_PIPE_CAPACITY;
    size_t first = FS_PIPE_CAPACITY - tail;

    if (first > count)
    {
        first = count;
    }

    memcpy(pipe->bytes + tail, buffer, first);
    memcpy(pipe->bytes, (const uint8_t *)buffer + first, count - first);
    pipe->used += count;
    return count;
}

// Backing pages never move when a memory file grows. Each directory occupies
// exactly one physical page, avoiding a large fixed framebuffer-size limit.
// One pointer slot links the next directory, leaving the rest for data pages.
typedef struct FsMemoryChunk
{
    struct FsMemoryChunk *next;
    void *pages[PGSIZE / sizeof(void *) - 1];
} FsMemoryChunk;

#define FS_PAGES_PER_CHUNK (PGSIZE / sizeof(void *) - 1)

_Static_assert(sizeof(FsMemoryChunk) == PGSIZE, "Memory-file pointer directories must occupy one page");

struct FsMemoryFile
{
    unsigned references; // Open-description and mapping references combined.
    unsigned mappings;   // Subset of references that prevents truncation.
    size_t size;
    size_t pages;
    FsMemoryChunk *chunks;
};

static FsMemoryFile memory_files[FS_MAX_MEMORY_FILES];

// The page allocator owns the physical-page reference count.
void free_page(void *page);

/**
 * @brief Find the directory containing a file-relative page index.
 * @param file Memory file whose page chain is being traversed.
 * @param index Data page number from the start of the file.
 * @param create Allocate missing directories while growing the file.
 * @return The directory, or NULL if absent or allocation fails.
 */
static FsMemoryChunk *memory_chunk(FsMemoryFile *file, size_t index, bool create)
{
    FsMemoryChunk **link = &file->chunks;

    for (size_t i = 0; i <= index / FS_PAGES_PER_CHUNK; i++)
    {
        if (*link == NULL)
        {
            if (!create)
            {
                return NULL;
            }

            *link = new_page(1);

            if (*link == NULL)
            {
                return NULL;
            }

            memset(*link, 0, PGSIZE);
        }

        if (i == index / FS_PAGES_PER_CHUNK)
        {
            return *link;
        }

        link = &(*link)->next;
    }

    return NULL;
}

void *fs_memfd_page(void *object, size_t index)
{
    FsMemoryFile *file = object;

    if (file == NULL || index >= file->pages)
    {
        return NULL;
    }

    FsMemoryChunk *chunk = memory_chunk(file, index, false);
    return chunk == NULL ? NULL : chunk->pages[index % FS_PAGES_PER_CHUNK];
}

/** @brief Release trailing pages and empty directories after truncation or failed growth. */
static void memory_trim(FsMemoryFile *file, size_t pages)
{
    while (file->pages > pages)
    {
        size_t index = --file->pages;
        FsMemoryChunk *chunk = memory_chunk(file, index, false);
        assert(chunk != NULL);
        free_page(chunk->pages[index % FS_PAGES_PER_CHUNK]);
        chunk->pages[index % FS_PAGES_PER_CHUNK] = NULL;
    }

    // Drop unused pointer directories too, including a failed growth's tail.
    size_t keep = (pages + FS_PAGES_PER_CHUNK - 1) / FS_PAGES_PER_CHUNK;
    FsMemoryChunk **link = &file->chunks;

    while (keep > 0 && *link != NULL)
    {
        link = &(*link)->next;
        keep--;
    }

    FsMemoryChunk *chunk = *link;
    *link = NULL;

    while (chunk != NULL)
    {
        FsMemoryChunk *next = chunk->next;
        free_page(chunk);
        chunk = next;
    }
}

FsMemoryFile *fs_memory_new(void)
{
    for (size_t i = 0; i < FS_MAX_MEMORY_FILES; i++)
    {
        if (memory_files[i].references == 0)
        {
            memset(&memory_files[i], 0, sizeof(memory_files[i]));
            memory_files[i].references = 1;
            return &memory_files[i];
        }
    }

    return NULL;
}

void fs_memory_close(FsMemoryFile *file)
{
    assert(file != NULL && file->references > 0);

    if (--file->references == 0)
    {
        assert(file->mappings == 0);
        memory_trim(file, 0);
        memset(file, 0, sizeof(*file));
    }
}

void fs_memfd_retain(void *object)
{
    FsMemoryFile *file = object;
    assert(file != NULL && file->references > 0);
    file->references++;
    file->mappings++;
}

void fs_memfd_release(void *object)
{
    FsMemoryFile *file = object;
    assert(file != NULL && file->mappings > 0);
    file->mappings--;
    fs_memory_close(file);
}

size_t fs_memory_size(const FsMemoryFile *file)
{
    return file->size;
}

int fs_memory_resize(FsMemoryFile *file, size_t length)
{
    if (length > (size_t)INTPTR_MAX || length > SIZE_MAX - (PGSIZE - 1))
    {
        return -FS_EFBIG;
    }

    // Existing mappings retain their pages. Unmap them before shrinking the file.
    if (length < file->size && file->mappings != 0)
    {
        return -FS_EBUSY;
    }

    size_t required = (length + PGSIZE - 1) / PGSIZE;
    size_t original = file->pages;

    while (file->pages < required)
    {
        FsMemoryChunk *chunk = memory_chunk(file, file->pages, true);
        void *page = chunk != NULL ? new_page(1) : NULL;

        if (page == NULL)
        {
            memory_trim(file, original);
            return -FS_ENOMEM;
        }

        memset(page, 0, PGSIZE);
        chunk->pages[file->pages % FS_PAGES_PER_CHUNK] = page;
        file->pages++;
    }

    memory_trim(file, required);

    if (length < file->size && length % PGSIZE != 0)
    {
        // Future growth must expose zeroes, never bytes removed by truncation.
        uint8_t *page = fs_memfd_page(file, length / PGSIZE);
        memset(page + length % PGSIZE, 0, PGSIZE - length % PGSIZE);
    }

    file->size = length;
    return 0;
}

/**
 * @brief Copy a range in page-sized fragments across non-contiguous backing pages.
 * @pre The complete range has already been checked against the file's logical size.
 */
static size_t memory_copy(FsMemoryFile *file, size_t offset, void *buffer, size_t length, bool writing)
{
    size_t done = 0;

    while (done < length)
    {
        size_t position = offset + done;
        size_t count = PGSIZE - position % PGSIZE;

        if (count > length - done)
        {
            count = length - done;
        }

        uint8_t *page = fs_memfd_page(file, position / PGSIZE);
        assert(page != NULL);

        if (writing)
        {
            memcpy(page + position % PGSIZE, (uint8_t *)buffer + done, count);
        }
        else
        {
            memcpy((uint8_t *)buffer + done, page + position % PGSIZE, count);
        }

        done += count;
    }

    return done;
}

size_t fs_memory_read(FsMemoryFile *file, size_t offset, void *buffer, size_t length)
{
    if (offset >= file->size)
    {
        return 0;
    }

    if (length > file->size - offset)
    {
        length = file->size - offset;
    }

    return memory_copy(file, offset, buffer, length, false);
}

size_t fs_memory_write(FsMemoryFile *file, size_t offset, const void *buffer, size_t length)
{
    if (length == 0)
    {
        return 0;
    }

    if (offset > SIZE_MAX - length)
    {
        return (size_t)-FS_EFBIG;
    }

    if (offset + length > file->size)
    {
        int result = fs_memory_resize(file, offset + length);

        if (result < 0)
        {
            return (size_t)result;
        }
    }

    return memory_copy(file, offset, (void *)buffer, length, true);
}
