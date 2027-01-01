/// @file
/// @brief Trap argument validation, syscall dispatch and restart handling.

#include <common.h>
#include "syscall.h"
#include "fs.h"
#include "fs_path.h"
#include <inttypes.h>
#include "thread.h"
#include "process_time.h"
#include <errno.h>
#include <poll.h>

#ifdef NANOS_NET
#include <net.h>
#endif

// Network paths return Navy's Newlib errno numbers even when lwIP is
// disabled. In particular ENETDOWN differs from the Linux host value.
enum
{
    NANOS_EAGAIN = 11,
    NANOS_EFAULT = 14,
    NANOS_EINVAL = 22,
    NANOS_ENETDOWN = 115,
};

/** @brief Read wall time in microseconds since the Unix epoch. */
static uint64_t realtime_us(void)
{
    return io_read(AM_TIMER_REALTIME).us;
}

/** @brief Read AM uptime for elapsed time and absolute wait deadlines. */
static uint64_t monotonic_us(void)
{
    return io_read(AM_TIMER_UPTIME).us;
}

/**
 * @brief Write the two clock fields without requiring alignment or tail padding.
 * @param destination Validated user address.
 * @param layout Zero for native long seconds or NANOS_TIME64 for 64-bit seconds.
 * @param us Clock sample in microseconds.
 * @param units_per_us One for timeval or 1000 for the nanosecond fraction of timespec.
 */
static void copy_clock_result(uintptr_t destination, uintptr_t layout, uint64_t us, long units_per_us)
{
    const int64_t seconds = us / 1000000;
    const long fraction = (long)(us % 1000000) * units_per_us;
    if (layout == NANOS_TIME64)
    {
        memcpy((void *)destination, &seconds, sizeof(seconds));
        memcpy((void *)(destination + sizeof(seconds)), &fraction, sizeof(fraction));
        return;
    }

    const long legacy[] = {(long)seconds, fraction};
    memcpy((void *)destination, legacy, sizeof(legacy));
}

#ifdef NANOS_NET
/**
 * @brief Resolve one counted name and copy the IPv4 address only in the caller's address space.
 * @return Zero on success, -EAGAIN while pending or another negative error.
 */
static int resolve_user_ipv4(uintptr_t name, size_t length, uintptr_t destination)
{
    uint32_t address;

    if (length == 0 || length > NANOS_DNS_NAME_MAX)
    {
        return -NANOS_EINVAL;
    }

    if (!user_buffer_valid(name, length, MMAP_READ) || !user_buffer_valid(destination, sizeof(address), MMAP_WRITE))
    {
        return -NANOS_EFAULT;
    }

    // The DNS callback stores its result in kernel memory. Only this caller can
    // copy the answer into its own address space once the lookup has completed.
    const int result = net_resolve_ipv4(&current_thread->net_lookup, (const char *)name, length, &address);

    if (result == 0)
    {
        memcpy((void *)destination, &address, sizeof(address));
    }

    return result;
}

/** @brief Copy a possibly unaligned IPv4 address before binding or connecting a socket. */
static int socket_address_call(uintptr_t operation, int fd, uintptr_t source, size_t length)
{
    NanosSockAddr4 address;

    if (length < sizeof(address))
    {
        return -NANOS_EINVAL;
    }

    if (!user_buffer_valid(source, sizeof(address), MMAP_READ))
    {
        return -NANOS_EFAULT;
    }

    // The caller's byte buffer need not have native struct alignment.
    memcpy(&address, (const void *)source, sizeof(address));
    return operation == SYS_bind ? fs_bind(fd, &address, sizeof(address)) : fs_connect(fd, &address, sizeof(address));
}

/**
 * @brief Accept one connection after validating the optional peer outputs.
 * @param fd Listening socket.
 * @param peer Guest destination or zero to omit peer information.
 * @param length Guest address of the capacity, replaced with the full address size on success.
 * @return Accepted descriptor or a negative error.
 */
static int accept_user_socket(int fd, uintptr_t peer, uintptr_t length)
{
    NanosSockAddr4 address = {0};

    // A caller that declines the peer address need not supply a length.
    if (!peer)
    {
        return fs_accept(fd, &address);
    }

    // Validate both outputs on every retry, before consuming the connection.
    // Another thread can change the capacity or unmap either buffer while
    // this thread waits. The length slot may be unaligned on a raw trap.
    uint32_t capacity;
    if (!user_buffer_valid(length, sizeof(capacity), MMAP_READ | MMAP_WRITE))
    {
        return -NANOS_EFAULT;
    }

    memcpy(&capacity, (const void *)length, sizeof(capacity));
    const uint32_t actual = sizeof(address);
    const size_t copied = capacity < actual ? capacity : actual;
    if (!user_buffer_valid(peer, copied, MMAP_WRITE))
    {
        return -NANOS_EFAULT;
    }

    const int accepted = fs_accept(fd, &address);
    if (accepted < 0)
    {
        return accepted;
    }

    if (copied != 0)
    {
        memcpy((void *)peer, &address, copied);
    }

    // Even a truncated result reports the full size of the peer address.
    memcpy((void *)length, &actual, sizeof(actual));
    return accepted;
}

/**
 * @brief Make one network attempt within the original syscall deadline.
 * @return A non-negative result or a negative error for network_should_retry() to classify.
 */
static intptr_t network_call(uintptr_t operation, uintptr_t arg1, uintptr_t arg2, uintptr_t arg3)
{
    if (current != NULL && current_thread->net_deadline_us != 0 && monotonic_us() >= current_thread->net_deadline_us)
    {
        return -ETIMEDOUT;
    }

    if (operation == SYS_socket)
    {
        return fs_socket((int)arg1, (int)arg2, (int)arg3);
    }

    if (operation == SYS_getaddrinfo)
    {
        return resolve_user_ipv4(arg1, arg2, arg3);
    }

    // Report an invalid descriptor before walking any user-supplied buffer.
    const int fd = (int)arg1;
    const int error = fs_check_socket(fd);

    if (error < 0)
    {
        return error;
    }

    if (operation == SYS_connect || operation == SYS_bind)
    {
        return socket_address_call(operation, fd, arg2, arg3);
    }

    if (operation == SYS_listen)
    {
        return fs_listen(fd, (int)arg2);
    }

    if (operation == SYS_accept)
    {
        return accept_user_socket(fd, arg2, arg3);
    }

    const bool sending = operation == SYS_send;

    if (!user_buffer_valid(arg2, arg3, sending ? MMAP_READ : MMAP_WRITE))
    {
        return -NANOS_EFAULT;
    }

    return sending ? fs_send(fd, (const void *)arg2, arg3) : fs_recv(fd, (void *)arg2, arg3);
}

/**
 * @brief Decide whether a transient socket or DNS result should suspend the caller.
 * @note A non-blocking descriptor must expose the transient result to userspace.
 */
static bool network_should_retry(uintptr_t operation, uintptr_t arg1, intptr_t result)
{
    if (result != -NANOS_EAGAIN && result != -EINPROGRESS)
    {
        return false;
    }

    if (current == NULL || operation == SYS_socket || operation == SYS_bind || operation == SYS_listen)
    {
        return false;
    }

    // DNS takes a name as its first argument and has no descriptor flags.
    return operation == SYS_getaddrinfo || !fs_is_nonblocking((int)arg1);
}
#endif

/**
 * @brief Scan a guest string one validated page at a time.
 * @param address Start of the user string.
 * @param limit Maximum bytes to inspect, including the terminating NUL.
 * @param too_long Positive errno to negate if the limit is exhausted.
 * @return Byte count including NUL, -EFAULT on an unreadable page or the supplied length error.
 */
static int user_string_bytes(uintptr_t address, size_t limit, int too_long)
{
    // A terminator in the last byte of a mapping must not require the next page.
    size_t count = 0;
    while (count < limit)
    {
        const uintptr_t page = address + count;
        size_t bytes = PGSIZE - page % PGSIZE;
        if (bytes > limit - count)
        {
            bytes = limit - count;
        }

        if (!user_buffer_valid(page, bytes, MMAP_READ))
        {
            return -EFAULT;
        }

        const char *text = (const char *)page;
        for (size_t i = 0; i < bytes; ++i)
        {
            if (text[i] == '\0')
            {
                return (int)(count + i + 1);
            }
        }

        count += bytes;
    }

    return -too_long;
}

/**
 * @brief Validate common user buffers on each entry, including syscall retries.
 * @return Zero to continue dispatch or a negative error before any side effect.
 * @note Operations with versioned records or descriptor-specific layouts perform additional checks in their handlers.
 */
static int check_user_arguments(uintptr_t operation, uintptr_t arg1, uintptr_t arg2, uintptr_t arg3)
{
    // Another thread may unmap buffers while this caller sleeps. Check both
    // paths of a rename or the whole descriptor pair before committing changes.
    switch (operation)
    {
    case SYS_open:
    case SYS_stat:
    case SYS_unlink:
    case SYS_mkdir:
    case SYS_rmdir:
    case SYS_rename:
    case SYS_truncate:
    {
        int result = user_string_bytes(arg1, FS_NORMALISED_PATH_MAX, ENAMETOOLONG);
        if (result < 0)
        {
            return result;
        }

        if (operation == SYS_rename)
        {
            result = user_string_bytes(arg2, FS_NORMALISED_PATH_MAX, ENAMETOOLONG);
            if (result < 0)
            {
                return result;
            }
        }

        if (operation == SYS_stat && !user_buffer_valid(arg2, sizeof(NanosStat), MMAP_WRITE))
        {
            return -EFAULT;
        }

        break;
    }

    case SYS_memfd_create:
    {
        // The byte scan must include the terminating NUL after a full label.
        int result = user_string_bytes(arg1, FS_MEMFD_NAME_MAX + 1, EINVAL);
        return result < 0 ? result : 0;
    }

    case SYS_write:
        return user_buffer_valid(arg2, arg3, MMAP_READ) ? 0 : -EFAULT;
    case SYS_getdents:
    case SYS_read:
        return user_buffer_valid(arg2, arg3, MMAP_WRITE) ? 0 : -EFAULT;
    case SYS_fstat:
        return user_buffer_valid(arg2, sizeof(NanosStat), MMAP_WRITE) ? 0 : -EFAULT;
    case SYS_pipe2:
        return user_buffer_valid(arg1, 2 * sizeof(int), MMAP_WRITE) ? 0 : -EFAULT;
    case SYS_mmap:
        // The VM layer reports an ABI size mismatch before examining data.
        if (arg2 == sizeof(NanosMmapRequest) && !user_buffer_valid(arg1, arg2, MMAP_READ))
        {
            return -EFAULT;
        }
        break;

    case SYS_waitpid:
        return !arg2 || user_buffer_valid(arg2, sizeof(int), MMAP_WRITE) ? 0 : -EFAULT;
    case SYS_time:
        return !arg1 || user_buffer_valid(arg1, sizeof(time_t), MMAP_WRITE) ? 0 : -EFAULT;
    case SYS_times:
        // Navy passes 1,000,000 / CLOCKS_PER_SEC. The tick size must
        // divide one second exactly in AM's microsecond time base.
        if (arg2 && (arg3 == 0 || arg3 > 1000000 || 1000000u % arg3))
        {
            return -EINVAL;
        }

        if ((arg1 && !user_buffer_valid(arg1, sizeof(NanosTms), MMAP_WRITE)) || (arg2 && !user_buffer_valid(arg2, sizeof(uintptr_t), MMAP_WRITE)))
        {
            return -EFAULT;
        }

        return 0;
    case SYS_gettimeofday:
    case SYS_clock_gettime:
    {
        // A public clock id must never select the larger paired sample.
        // Its required byte count differs from both public layout tags.
        if (operation == SYS_clock_gettime && arg1 == NANOS_CLOCK_PAIR)
        {
            if (arg3 != sizeof(NanosClockPair))
                return -EINVAL;

            return user_buffer_valid(arg2, arg3, MMAP_WRITE) ? 0 : -EFAULT;
        }

        if (arg3 != 0 && arg3 != NANOS_TIME64)
        {
            return -EINVAL;
        }

        const size_t bytes = (arg3 == NANOS_TIME64 ? sizeof(int64_t) : sizeof(long)) + sizeof(long);
        if (operation == SYS_clock_gettime)
        {
            return user_buffer_valid(arg2, bytes, MMAP_WRITE) ? 0 : -EFAULT;
        }

        if ((arg1 && !user_buffer_valid(arg1, bytes, MMAP_WRITE)) || (arg2 && !user_buffer_valid(arg2, sizeof(struct timezone), MMAP_WRITE)))
        {
            return -EFAULT;
        }

        break;
    }

    default:
        break;
    }

    return 0;
}

/**
 * @brief Snapshot a guest argument or environment vector and charge its stack footprint.
 * @param address Guest vector address, or zero for an empty vector.
 * @param[out] pointers Kernel array of borrowed string pointers, terminated with NULL on success.
 * @param[in,out] remaining Shared byte budget after reserving argc and both vector terminators.
 * @return Zero on success, -EFAULT for unreadable memory or -E2BIG for an exhausted budget or vector.
 */
static int exec_vector(uintptr_t address, char **pointers, size_t *remaining)
{
    for (size_t i = 0; i < USTACK_VECTOR_SLOTS; ++i)
    {
        char *value = NULL;
        if (address != 0)
        {
            if (!user_buffer_valid(address, sizeof(value), MMAP_READ))
            {
                return -EFAULT;
            }

            memcpy(&value, (const void *)address, sizeof(value));
            address += sizeof(value);
        }

        pointers[i] = value;
        if (!value)
        {
            return 0;
        }

        if (*remaining < sizeof(value))
        {
            return -E2BIG;
        }

        *remaining -= sizeof(value);
        int bytes = user_string_bytes((uintptr_t)value, *remaining, E2BIG);
        if (bytes < 0)
        {
            return bytes;
        }

        *remaining -= bytes;
    }

    return -E2BIG;
}

/**
 * @brief Validate the executable path and both vectors before replacing the caller's image.
 * @return Zero after committing the image or a negative error with the current image intact.
 */
static int exec_from_user(uintptr_t filename, uintptr_t arguments, uintptr_t environment)
{
    int result = user_string_bytes(filename, FS_NORMALISED_PATH_MAX, ENAMETOOLONG);
    if (result < 0)
    {
        return result;
    }

    // Snapshot possibly unaligned vector slots. The non-preemptible trap
    // path keeps the strings stable until the new image has copied them.
    // Keep the same usable stack as a minimum-sized user thread. Its
    // 16-byte boundary survives both the loader's word alignment and
    // crt0 rounding SP down. Charge argc and both vector terminators now.
    _Static_assert(NANOS_THREAD_STACK_MIN % 16 == 0 && NANOS_THREAD_STACK_MIN + 3 * sizeof(uintptr_t) <= NANOS_STACK_PAGES * PGSIZE,
                   "the initial stack must fit startup frames and the empty argument table");
    char *argv[USTACK_VECTOR_SLOTS];
    char *envp[USTACK_VECTOR_SLOTS];
    size_t remaining = NANOS_STACK_PAGES * PGSIZE - NANOS_THREAD_STACK_MIN - 3 * sizeof(uintptr_t);
    result = exec_vector(arguments, argv, &remaining);
    if (result < 0)
    {
        return result;
    }

    result = exec_vector(environment, envp, &remaining);
    if (result < 0)
    {
        return result;
    }

    return proc_exec((const char *)filename, argv, envp);
}

/**
 * @brief Identify traps that always check deferred cancellation on entry.
 * @note A futex wait opts in through its request flags. Waking a word never cancels the caller.
 */
static bool cancellation_point(uintptr_t operation)
{
    switch (operation)
    {
    case SYS_read:
    case SYS_write:
    case SYS_waitpid:
    case SYS_poll:
    case SYS_nanosleep:
    case SYS_thread_join:
    case SYS_accept:
    case SYS_connect:
    case SYS_send:
    case SYS_recv:
    case SYS_getaddrinfo:
        return true;

    default:
        return false;
    }
}

/**
 * @brief Check the exact record size and copy a possibly unaligned request once.
 * @param operation Thread creation, futex wait or nanosleep.
 * @param address Guest address of the request.
 * @param length Byte count supplied by the caller.
 * @return The selected handler's result or a negative validation error.
 */
static int thread_request(uintptr_t operation, uintptr_t address, size_t length)
{
    union
    {
        NanosThreadCreate create;
        NanosFutexWait wait;
        NanosTimespec duration;
    } request;

    size_t expected = operation == SYS_thread_create ? sizeof(request.create)
                      : operation == SYS_futex       ? sizeof(request.wait)
                                                     : sizeof(request.duration);
    if (length != expected)
    {
        return -EINVAL;
    }

    if (!user_buffer_valid(address, length, MMAP_READ))
    {
        return -EFAULT;
    }

    memcpy(&request, (const void *)address, length);
    if (operation == SYS_thread_create)
    {
        return thread_create(&request.create);
    }

    if (operation == SYS_futex)
    {
        return thread_wait_word(&request.wait);
    }

    return wait_sleep(&request.duration);
}

/**
 * @brief Decode the operation before interpreting the two overloaded argument registers.
 * @param address Wait record for WAIT or aligned user word for WAKE.
 * @param value Record size for WAIT or non-negative wake limit for WAKE.
 * @param command NANOS_FUTEX_WAIT or NANOS_FUTEX_WAKE.
 * @return Zero for a registered wait, a wake count or a negative error.
 */
static int futex_call(uintptr_t address, uintptr_t value, uintptr_t command)
{
    switch (command)
    {
    case NANOS_FUTEX_WAIT:
        return thread_request(SYS_futex, address, value);
    case NANOS_FUTEX_WAKE:
        // Reject negative and oversized counts before narrowing on RV64.
        if (value > INT32_MAX)
            return -EINVAL;

        return thread_wake_word(address, (int)value);
    default:
        return -EINVAL;
    }
}

#ifdef STRACE
/** @brief Return a printable trace label, including a fallback for unrecognised numbers. */
static const char *syscall_name(uintptr_t num)
{
    switch (num)
    {
    case SYS_exit:
        return "exit";
    case SYS_sched_yield:
        return "sched_yield";
    case SYS_waitpid:
        return "waitpid";
    case SYS_futex:
        return "futex";
    case SYS_open:
        return "open";
    case SYS_read:
        return "read";
    case SYS_write:
        return "write";
    case SYS_socket:
        return "socket";
    case SYS_bind:
        return "bind";
    case SYS_listen:
        return "listen";
    case SYS_accept:
        return "accept";
    case SYS_connect:
        return "connect";
    case SYS_send:
        return "send";
    case SYS_recv:
        return "recv";
    case SYS_getaddrinfo:
        return "getaddrinfo";
    case SYS_ioctl:
        return "ioctl";
    case SYS_close:
        return "close";
    case SYS_lseek:
        return "lseek";
    case SYS_brk:
        return "brk";
    case SYS_fstat:
        return "fstat";
    case SYS_execve:
        return "execve";
    case SYS_unlink:
        return "unlink";
    case SYS_gettimeofday:
        return "gettimeofday";
    case SYS_stat:
        return "stat";
    case SYS_getdents:
        return "getdents";
    case SYS_mkdir:
        return "mkdir";
    case SYS_rmdir:
        return "rmdir";
    case SYS_rename:
        return "rename";
    case SYS_truncate:
        return "truncate";
    case SYS_ftruncate:
        return "ftruncate";
    case SYS_clock_gettime:
        return "clock_gettime";
    default:
        return "unknown";
    }
}

/** @brief Log a completed call using its original arguments and raw return register. */
static void strace_log(uintptr_t num, uintptr_t arg1, uintptr_t arg2, uintptr_t arg3, uintptr_t ret)
{
    switch (num)
    {
    case SYS_open:
        Log("strace: open(\"%s\", %d, %d) = %d", (char *)arg1, (int)arg2, (int)arg3, (int)ret);
        break;
    case SYS_read:
        Log("strace: read(%d, 0x%08" PRIxPTR ", %zu) = %d", (int)arg1, arg2, (size_t)arg3, (int)ret);
        break;
    case SYS_write:
        Log("strace: write(%d, 0x%08" PRIxPTR ", %zu) = %d", (int)arg1, arg2, (size_t)arg3, (int)ret);
        break;
    case SYS_close:
        Log("strace: close(%d) = %d", (int)arg1, (int)ret);
        break;
    case SYS_lseek:
        Log("strace: lseek(%d, %zu, %d) = %d", (int)arg1, (size_t)arg2, (int)arg3, (int)ret);
        break;
    case SYS_fstat:
        Log("strace: fstat(%d, 0x%08" PRIxPTR ") = %d", (int)arg1, arg2, (int)ret);
        break;
    case SYS_brk:
        Log("strace: brk(0x%08" PRIxPTR ") = %d", arg1, (int)ret);
        break;
    case SYS_execve:
        Log("strace: execve(\"%s\", 0x%08" PRIxPTR ", 0x%08" PRIxPTR ") = %d", (char *)arg1, arg2, arg3, (int)ret);
        break;
    case SYS_gettimeofday:
        Log("strace: gettimeofday(0x%08" PRIxPTR ", 0x%08" PRIxPTR ") = %d", arg1, arg2, (int)ret);
        break;
    case SYS_unlink:
        Log("strace: unlink(\"%s\") = %d", (char *)arg1, (int)ret);
        break;
    case SYS_stat:
        Log("strace: stat(\"%s\", 0x%08" PRIxPTR ") = %d", (char *)arg1, arg2, (int)ret);
        break;
    case SYS_getdents:
        Log("strace: getdents(%d, 0x%08" PRIxPTR ", %zu) = %d", (int)arg1, arg2, (size_t)arg3, (int)ret);
        break;
    case SYS_mkdir:
        Log("strace: mkdir(\"%s\", %d) = %d", (char *)arg1, (int)arg2, (int)ret);
        break;
    case SYS_rmdir:
        Log("strace: rmdir(\"%s\") = %d", (char *)arg1, (int)ret);
        break;
    case SYS_rename:
        Log("strace: rename(\"%s\", \"%s\") = %d", (char *)arg1, (char *)arg2, (int)ret);
        break;
    case SYS_truncate:
        Log("strace: truncate(\"%s\", %zu) = %d", (char *)arg1, (size_t)arg2, (int)ret);
        break;
    case SYS_ftruncate:
        Log("strace: ftruncate(%d, %zu) = %d", (int)arg1, (size_t)arg2, (int)ret);
        break;
    case SYS_clock_gettime:
        Log("strace: clock_gettime(%d, 0x%08" PRIxPTR ") = %d", (int)arg1, arg2, (int)ret);
        break;
    case SYS_sched_yield:
        Log("strace: sched_yield() = %d", (int)ret);
        break;
    default:
        Log("strace: %s(0x%08" PRIxPTR ", 0x%08" PRIxPTR ", 0x%08" PRIxPTR ") = %d", syscall_name(num), arg1, arg2, arg3, (int)ret);
        break;
    }
}
#endif

/**
 * @brief Dispatch one Navy trap, completing it or preparing its saved frame for resumption.
 * @param[in,out] c Context with the number in GPR1, arguments in GPR2 through GPR4 and result in GPRx.
 * @param restart_pc Address of the trap instruction for calls that must re-enter after a wake.
 * @note The event handler schedules only after this function returns.
 */
void do_syscall(Context *c, uintptr_t restart_pc)
{
    const uintptr_t num = c->GPR1;
    const uintptr_t arg1 = c->GPR2;
    const uintptr_t arg2 = c->GPR3;
    const uintptr_t arg3 = c->GPR4;
#ifdef NANOS_SCHED_STATS
    if (current_thread->wait.restarting)
    {
        current_thread->counters.retries++;
    }
#endif

    // Deliver a pending request before validating arguments or restarting
    // I/O. This also covers a read or write later routed to a socket.
    if (thread_cancelled() && cancellation_point(num))
    {
        thread_cancel_wait();
        c->GPRx = (uintptr_t)-ECANCELED;
        return;
    }

    if (current_thread != NULL && current_thread->wait.restarting && current_thread->wait.kind == WAIT_IO)
    {
        // Revalidate after dispatch as well as at wake-up. Another thread may
        // have reused this descriptor while the original caller was ready.
        if (!wait_io_valid((int)arg1))
        {
            thread_cancel_wait();
            c->GPRx = (uintptr_t)-EBADF;
            return;
        }
    }

    int error = check_user_arguments(num, arg1, arg2, arg3);
    if (error < 0)
    {
        thread_cancel_wait();
        c->GPRx = (uintptr_t)error;
        return;
    }

    // Route socket reads and writes through the same checks and deadline as
    // recv and send. Keep the original syscall number for tracing and retries.
    uintptr_t operation = num;

#ifdef NANOS_NET
    if ((num == SYS_read || num == SYS_write) && fs_check_socket((int)arg1) == 0)
    {
        operation = num == SYS_read ? SYS_recv : SYS_send;
    }
#endif

    switch (operation)
    {
    case SYS_thread_create:
    case SYS_nanosleep:
        c->GPRx = thread_request(operation, arg1, arg2);
        break;

    case SYS_thread_self:
        c->GPRx = current_thread->tid;
        break;

    case SYS_thread_exit:
        c->GPRx = thread_exit(arg1);
        break;

    case SYS_thread_join:
        c->GPRx = thread_join((int)arg1, (uintptr_t *)arg2);
        if (current_thread->state == THREAD_BLOCKED)
        {
            goto retry;
        }
        break;

    case SYS_thread_detach:
        c->GPRx = thread_detach((int)arg1);
        break;

    case SYS_futex:
        // A blocked WAIT completes in wake(). Replaying the comparison could
        // put the thread back to sleep after its one wake has already arrived.
        c->GPRx = futex_call(arg1, arg2, arg3);
        break;

    case SYS_thread_cancel:
        c->GPRx = thread_cancel((int)arg1);
        break;

    case SYS_thread_cancel_state:
        c->GPRx = thread_cancel_state(arg1, arg2, arg3);
        break;

    case SYS_poll:
        c->GPRx = wait_poll(arg1, arg2, (int)arg3);
        if (current_thread->state == THREAD_BLOCKED)
        {
            goto retry;
        }
        break;

    case SYS_exit:
    {
#ifdef STRACE
        // SYS_exit bypasses the common return path, even if other processes survive.
        Log("strace: exit(%d)", (int)arg1);
#endif

        proc_exit((int)arg1);
        return;
    }

    case SYS_sched_yield:
    {
        // Nested yield traps would overwrite the syscall's kernel frame.
        if (current_thread != NULL)
        {
            current_thread->reschedule = true;
        }

        c->GPRx = 0;
        break;
    }

    case SYS_socket:
    case SYS_bind:
    case SYS_listen:
    case SYS_accept:
    case SYS_connect:
    case SYS_send:
    case SYS_recv:
    case SYS_getaddrinfo:
    {
#ifdef NANOS_NET
        const intptr_t result = network_call(operation, arg1, arg2, arg3);

        if (network_should_retry(operation, arg1, result))
        {
            // An idle listener may wait indefinitely for its next client.
            if (operation != SYS_accept && current_thread->net_deadline_us == 0)
            {
                current_thread->net_deadline_us = monotonic_us() + NANOS_NET_TIMEOUT_US;
            }

            if (operation == SYS_getaddrinfo)
            {
                thread_block(WAIT_DNS, 0, current_thread->net_deadline_us, true);
            }
            else
            {
                int events = (operation == SYS_recv || operation == SYS_accept) ? POLLIN : POLLOUT;
                wait_for_io((int)arg1, events, 1, current_thread->net_deadline_us);
            }

            goto retry;
        }

        if (current_thread != NULL)
        {
            thread_cancel_io(current_thread);
        }

        c->GPRx = (uintptr_t)result;
#else
        c->GPRx = (uintptr_t)-NANOS_ENETDOWN;
#endif
        break;
    }

    case SYS_write:
    {
        c->GPRx = fs_write((int)arg1, (const void *)arg2, (size_t)arg3);

        // fs_would_block() reports queue state, so check O_NONBLOCK separately.
        if ((intptr_t)c->GPRx == -NANOS_EAGAIN && !fs_is_nonblocking((int)arg1) && fs_would_block((int)arg1, true, arg3))
        {
            wait_for_io((int)arg1, POLLOUT, arg3, 0);
            goto retry;
        }

        break;
    }

    case SYS_fork:
    {
        c->GPRx = proc_fork(c);
        break;
    }

    case SYS_getpid:
    {
        c->GPRx = current->pid;
        break;
    }

    case SYS_waitpid:
    {
        c->GPRx = proc_waitpid((int)arg1, (int *)arg2, (int)arg3);

        if ((intptr_t)c->GPRx == -NANOS_EAGAIN)
        {
            thread_block(WAIT_CHILD, arg1, 0, true);
            goto retry;
        }

        break;
    }

    case SYS_pipe2:
    {
        int descriptors[2];
        c->GPRx = fs_pipe2(descriptors, (int)arg2);
        if (c->GPRx == 0)
        {
            memcpy((void *)arg1, descriptors, sizeof(descriptors));
        }
        break;
    }

    case SYS_dup:
        c->GPRx = fs_dup((int)arg1);
        break;

    case SYS_dup2:
        c->GPRx = fs_dup2((int)arg1, (int)arg2);
        break;

    case SYS_fcntl:
        c->GPRx = fs_fcntl((int)arg1, (int)arg2, arg3);
        break;

    case SYS_ioctl:
        c->GPRx = fs_ioctl((int)arg1, (unsigned long)arg2, (void *)arg3);
        break;

    case SYS_memfd_create:
        c->GPRx = fs_memfd_create((const char *)arg1, (unsigned)arg2);
        break;

    case SYS_mmap:
        c->GPRx = mm_mmap(current, (const void *)arg1, (size_t)arg2);
        break;

    case SYS_munmap:
        c->GPRx = mm_munmap(current, arg1, (size_t)arg2);
        break;

    case SYS_brk:
    {
        // brk() returns 0 on success, -1 on failure in our convention.
        int mm_brk(uintptr_t brk);
        c->GPRx = mm_brk(arg1);
        break;
    }

    case SYS_open:
    {
        c->GPRx = fs_open((char *)arg1, (int)arg2, (int)arg3);
        break;
    }

    case SYS_read:
    {
        c->GPRx = fs_read((int)arg1, (void *)arg2, (size_t)arg3);

        if ((intptr_t)c->GPRx == -NANOS_EAGAIN && !fs_is_nonblocking((int)arg1) && fs_would_block((int)arg1, false, arg3))
        {
            wait_for_io((int)arg1, POLLIN, arg3, 0);
            goto retry;
        }

        break;
    }

    case SYS_close:
    {
        c->GPRx = fs_close((int)arg1);
        break;
    }

    case SYS_lseek:
    {
        c->GPRx = fs_lseek((int)arg1, (size_t)arg2, (int)arg3);
        break;
    }

    case SYS_stat:
    case SYS_fstat:
    {
        // A validated user range need not be aligned for the ABI record.
        NanosStat info;
        int result = operation == SYS_stat ? fs_stat((const char *)arg1, &info) : fs_fstat((int)arg1, &info);
        if (result == 0)
        {
            memcpy((void *)arg2, &info, sizeof(info));
        }

        c->GPRx = result;
        break;
    }

    case SYS_unlink:
    {
        c->GPRx = fs_unlink((const char *)arg1);
        break;
    }

    case SYS_getdents:
    {
        c->GPRx = fs_getdents((int)arg1, (void *)arg2, (int)arg3);
        break;
    }

    case SYS_mkdir:
    {
        c->GPRx = fs_mkdir((const char *)arg1, (int)arg2);
        break;
    }

    case SYS_rmdir:
    {
        c->GPRx = fs_rmdir((const char *)arg1);
        break;
    }

    case SYS_rename:
    {
        c->GPRx = fs_rename((const char *)arg1, (const char *)arg2);
        break;
    }

    case SYS_truncate:
    {
        c->GPRx = fs_truncate((const char *)arg1, (size_t)arg2);
        break;
    }

    case SYS_ftruncate:
    {
        c->GPRx = fs_ftruncate((int)arg1, (size_t)arg2);
        break;
    }

    case SYS_time:
    {
        const time_t seconds = (time_t)(realtime_us() / 1000000);

        if (arg1)
        {
            memcpy((void *)arg1, &seconds, sizeof(seconds));
        }

        // Raw SYS_time retains its single-register long ABI. Newlib's
        // time() obtains wide seconds through gettimeofday instead.
        c->GPRx = (uintptr_t)seconds;
        break;
    }

    case SYS_times:
    {
        const uintptr_t us_per_tick = arg2 ? arg3 : 1;
        const uintptr_t elapsed = process_ticks(monotonic_us(), us_per_tick);
        if (arg1)
        {
            // Charge the running segment before reporting CPU service
            // accumulated across all threads of this process.
            thread_account();
            const NanosTms usage = {.tms_utime = current ? process_ticks(current->runtime_us, us_per_tick) : 0};
            memcpy((void *)arg1, &usage, sizeof(usage));
        }

        if (arg2)
        {
            memcpy((void *)arg2, &elapsed, sizeof(elapsed));
        }

        c->GPRx = arg2 ? 0 : elapsed;
        break;
    }

    case SYS_gettimeofday:
    {
        if (arg1)
        {
            copy_clock_result(arg1, arg3, realtime_us(), 1);
        }

        if (arg2)
        {
            const struct timezone tz = {0};
            memcpy((void *)arg2, &tz, sizeof(tz));
        }

        c->GPRx = 0;
        break;
    }

    case SYS_clock_gettime:
    {
        if (arg1 == NANOS_CLOCK_PAIR)
        {
            // One non-preemptible trap keeps the samples together. Read
            // uptime first so device read latency cannot extend a wait.
            NanosClockPair sample;
            sample.monotonic_us = monotonic_us();
            sample.realtime_us = realtime_us();
            memcpy((void *)arg2, &sample, sizeof(sample));
            c->GPRx = 0;
            break;
        }

        const clockid_t clockId = (clockid_t)arg1;
        uint64_t us;

        if (clockId == CLOCK_REALTIME)
        {
            us = realtime_us();
        }
        else if (clockId == CLOCK_MONOTONIC)
        {
            us = monotonic_us();
        }
        else
        {
            c->GPRx = (uintptr_t)-NANOS_EINVAL;
            break;
        }

        // AM provides microseconds. timespec expresses the fraction in nanoseconds.
        copy_clock_result(arg2, arg3, us, 1000);
        c->GPRx = 0;
        break;
    }

    case SYS_execve:
    {
        int result = exec_from_user(arg1, arg2, arg3);

        if (result < 0)
        {
            c->GPRx = (uintptr_t)result;
        }

        return;
    }

    default:
        // Reserved ABI numbers and newer user calls must not stop the
        // other processes sharing this kernel.
        c->GPRx = (uintptr_t)-ENOSYS;
        break;
    }

    if (current_thread != NULL && current_thread->wait.restarting)
    {
        current_thread->wait.restarting = false;
        current_thread->wait.kind = WAIT_NONE;
    }

#ifdef STRACE
    // Normal syscalls trace here so return values are always included.
    strace_log(num, arg1, arg2, arg3, c->GPRx);
#endif
    return;

retry:
    // GPRx may alias an argument register. Restore the original trap inputs
    // before rewinding the PC. Calls that transferred bytes must never replay.
    assert(current_thread->state == THREAD_BLOCKED);
    c->GPR1 = num;
    c->GPR2 = arg1;
    c->GPR3 = arg2;
    c->GPR4 = arg3;

#if defined(__ISA_X86__)
    c->eip = restart_pc;
#elif defined(__ISA_MIPS32__)
    c->epc = restart_pc;
#else
    c->mepc = restart_pc;
#endif
}
