#include <thread.h>
#include <device.h>
#include <errno.h>
#include <poll.h>

_Static_assert(sizeof(struct pollfd) == 8, "guest and kernel poll descriptors must agree");

/**
 * @brief Read the descriptor generation in the owner's table.
 * @return Zero for an out-of-range number. The poll path handles invalid descriptors.
 */
static unsigned generation(const PCB *process, int fd)
{
    return fd >= 0 && fd < FS_MAX_DESCRIPTORS ? process->files.entries[fd].generation : 0;
}

/**
 * @brief Probe a saved interest without consulting the currently running process.
 * @return POLLNVAL for a replaced descriptor, otherwise the matching readiness and error bits.
 */
static int events_for(const PCB *process, const WaitDescriptor *watch, size_t length)
{
    if (watch->generation != generation(process, watch->fd))
    {
        return POLLNVAL;
    }

    return fs_poll_events(&process->files, watch->fd, watch->events, length, process->group);
}

bool wait_io_ready(const Thread *thread)
{
    const ThreadWait *wait = &thread->wait;
    for (size_t i = 0; i < wait->count; i++)
    {
        if (events_for(thread->process, &wait->descriptors[i], wait->length))
        {
            return true;
        }
    }

    return false;
}

bool wait_io_valid(int fd)
{
    const WaitDescriptor *watch = &current_thread->wait.descriptors[0];
    // Only WAIT_IO uses this check. Poll reports replacement per entry in revents.
    return watch->fd == fd && watch->generation == generation(current, fd);
}

void wait_for_io(int fd, int events, size_t length, uint64_t deadline_us)
{
    ThreadWait *wait = &current_thread->wait;
    wait->descriptors[0] = (WaitDescriptor){fd, generation(current, fd), events};
    wait->count = 1;
    wait->length = length;
    thread_block(WAIT_IO, 0, deadline_us, true);
}

int wait_poll(uintptr_t records, size_t count, int timeout_ms)
{
    if (count > FS_MAX_DESCRIPTORS)
    {
        return -EINVAL;
    }

    if (!user_buffer_valid(records, count * sizeof(struct pollfd), MMAP_READ | MMAP_WRITE))
    {
        return -EFAULT;
    }

    device_poll();
    ThreadWait *wait = &current_thread->wait;
    uint64_t now = io_read(AM_TIMER_UPTIME).us;
    if (!wait->restarting)
    {
        wait->count = count;
        // poll probes readiness for a single byte. A negative timeout
        // means no deadline. Retries keep the original absolute time.
        wait->length = 1;
        wait->deadline_us = timeout_ms < 0 ? 0 : now + (uint64_t)timeout_ms * 1000;
    }

    int ready = 0;
    for (size_t i = 0; i < count; i++)
    {
        struct pollfd fd;
        void *address = (void *)(records + i * sizeof(fd));
        memcpy(&fd, address, sizeof(fd));

        // Snapshot interests and generations on entry. A concurrent close
        // and reuse is reported as POLLNVAL, even after a wake-before-run.
        WaitDescriptor *watch = &wait->descriptors[i];
        if (!wait->restarting)
        {
            *watch = (WaitDescriptor){fd.fd, generation(current, fd.fd), fd.events};
        }

        fd.revents = events_for(current, watch, 1);
        if (fd.revents)
        {
            ready++;
        }

        memcpy(address, &fd, sizeof(fd));
    }

    if (ready || timeout_ms == 0 || (wait->deadline_us && now >= wait->deadline_us))
    {
        return ready;
    }

    thread_block(WAIT_POLL, 0, wait->deadline_us, true);
    return -EAGAIN;
}

int wait_sleep(const NanosTimespec *duration)
{
    if (duration->reserved || duration->sec < 0 || duration->nsec < 0 || duration->nsec >= 1000000000)
    {
        return -EINVAL;
    }

    uint64_t now = io_read(AM_TIMER_UPTIME).us;
    // Round nanoseconds up to AM microseconds so a sub-microsecond sleep
    // cannot become a zero-delay request.
    uint64_t fraction = ((unsigned)duration->nsec + 999u) / 1000u;
    if ((uint64_t)duration->sec > (UINT64_MAX - now - fraction) / 1000000u)
    {
        return -EOVERFLOW;
    }

    uint64_t delay = (uint64_t)duration->sec * 1000000u + fraction;
    if (delay)
    {
        thread_block(WAIT_SLEEP, 0, now + delay, true);
    }

    return 0;
}
