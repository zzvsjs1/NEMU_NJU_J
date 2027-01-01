/// @file
/// @brief Nanos-lite trap ABI shared with Navy libos.
///
/// Pass the number in GPR1 and up to three guest words in GPR2 through GPR4.
/// Pass zero for unused arguments. GPRx holds the result. Pointers are guest
/// virtual addresses in the calling process. Paths are NUL-terminated strings.
///
/// Each comment gives the raw arguments in register order. Most failures
/// return -errno. Some older file operations and brk also return plain -1.
/// Navy translates these results at the library boundary. Unknown and retired
/// numbers return -ENOSYS. A blocking call may suspend only the calling thread.
///
/// See nanos_syscall_abi.h for file, time, memory and socket records, and
/// nanos_thread_abi.h for thread, cancellation and futex records.

#pragma once

/// Permanent syscall numbers. Retired slots remain reserved for old binaries.
enum
{
    /// (status) Terminate all threads in this process and close its descriptors.
    /// The low eight bits are available to waitpid. The caller never resumes.
    SYS_exit = 0,

    /// () Request rescheduling at the end of this trap. Return 0 even if the
    /// caller is the only runnable thread and immediately resumes.
    SYS_sched_yield = 1,

    /// (path, flags, mode) Open a file, directory or device and return a new fd.
    /// Flags select access and creation behaviour. The kernel ignores mode.
    SYS_open = 2,

    /// (fd, buffer, bytes) Copy up to bytes into writable memory. Return the
    /// count, possibly short. Zero can indicate EOF or an empty input device.
    /// A non-blocking pipe or socket with no data may return -EAGAIN.
    SYS_read = 3,

    /// (fd, buffer, bytes) Write from readable memory and return the count
    /// accepted. A partial write is final for this call. A pipe with no reader
    /// returns -EPIPE. Non-blocking backpressure can return -EAGAIN.
    SYS_write = 4,

    /// Reserved for sending a signal to a process. Always returns -ENOSYS.
    SYS_kill = 5,

    /// () Return the caller's process ID, shared by all its threads.
    SYS_getpid = 6,

    /// (fd) Release one descriptor and return 0. The open description stays
    /// alive while referenced by duplicates or other processes.
    SYS_close = 7,

    /// (fd, offset, whence) Set the shared file position relative to SEEK_SET,
    /// SEEK_CUR or SEEK_END. Return the resulting byte offset. Directories
    /// only support rewinding to zero. Pipes and sockets return -ESPIPE.
    SYS_lseek = 8,

    /// (address) Grow the heap to this absolute break. Zero and requests at or
    /// below the existing break are no-ops. Return 0 on success or -1 if the
    /// requested range overlaps other mappings or cannot be allocated.
    SYS_brk = 9,

    /// (fd, NanosStat *out) Write metadata for the open description and return 0.
    /// libos converts this fixed-width record to the C library's struct stat.
    SYS_fstat = 10,

    /// (long *out) Return wall-clock seconds since the Unix epoch in a guest
    /// long. Also write the result when out is non-null. For wide seconds on
    /// ILP32 use gettimeofday with the NANOS_TIME64 layout.
    SYS_time = 11,

    /// Reserved for installing a signal handler. Always returns -ENOSYS.
    SYS_signal = 12,

    /// (path, argv, envp) Replace the process image and close FD_CLOEXEC fds.
    /// Each vector is null or terminated by a null pointer. Success enters the
    /// new image. On failure the old image continues with a negative result.
    SYS_execve = 13,

    /// () Copy the calling thread into a new process. Private pages are copied,
    /// shared mappings and open descriptions remain shared. Return the child
    /// PID in the parent and zero in the child.
    SYS_fork = 14,

    /// Reserved for creating a hard link. Always returns -ENOSYS.
    SYS_link = 15,

    /// (path) Remove a file through the selected filesystem backend. Return 0
    /// on success. Use rmdir to remove an empty directory.
    SYS_unlink = 16,

    /// (pid, int *status, options) Reap one child by positive PID or use -1
    /// for any child. Return its PID and optionally store the encoded status.
    /// WNOHANG returns 0 if no matching child has exited. No match gives -ECHILD.
    SYS_waitpid = 17,

    /// (NanosTms *usage, uintptr_t *elapsed, us_per_tick) Report process CPU
    /// time and monotonic elapsed ticks. The tick size must divide 1000000.
    /// Return 0 on success. With null elapsed, return elapsed microseconds in
    /// a guest word and use microseconds for the optional usage record too.
    SYS_times = 18,

    /// (timeval, timezone, layout) Return 0 and fill either non-null output.
    /// Time is Unix seconds plus microseconds. Layout 0 uses two guest longs.
    /// NANOS_TIME64 widens seconds to int64_t. Timezone fields are zero.
    SYS_gettimeofday = 19,

    /// (path, NanosStat *out) Resolve a path and write its metadata without
    /// opening a descriptor. Return 0 on success.
    SYS_stat = 20,

    /// (fd, buffer, capacity) Read whole NanosDirent records from a directory,
    /// advancing its shared cursor. Return bytes written or zero at the end.
    /// Capacity is in bytes and must accommodate at least one record.
    SYS_getdents = 21,

    /// (path, mode) Create a directory and return 0. The filesystem accepts
    /// mode for compatibility but does not persist Unix permissions.
    SYS_mkdir = 22,

    /// (path) Remove an empty directory. Return 0 on success.
    SYS_rmdir = 23,

    /// (old_path, new_path) Rename or move an entry within one volume.
    /// Return 0 on success. Cross-volume moves are unsupported.
    SYS_rename = 24,

    /// (path, bytes) Resize a regular file to an absolute byte length without
    /// opening a descriptor in the calling process. Return 0 on success.
    SYS_truncate = 25,

    /// (fd, bytes) Resize a writable regular file or memory file. Return 0
    /// on success. Shrinking a mapped memory file can return -EBUSY.
    SYS_ftruncate = 26,

    /// (clock, out, layout) Read CLOCK_REALTIME or CLOCK_MONOTONIC in seconds
    /// and nanoseconds, with the same seconds layouts as gettimeofday. Return 0.
    /// Private mode (NANOS_CLOCK_PAIR, NanosClockPair *out, sizeof(*out)) samples
    /// both clocks in microseconds in one trap for timed thread waits.
    SYS_clock_gettime = 27,

    /// (int fds[2], flags) Create a pipe and return 0. Store the read end
    /// first and write end second. Only O_NONBLOCK and O_CLOEXEC are accepted.
    /// The ordinary pipe wrapper supplies zero flags.
    SYS_pipe2 = 28,

    /// (fd) Return the lowest free descriptor sharing the open description,
    /// including its offset and file status flags. FD_CLOEXEC starts clear.
    SYS_dup = 29,

    /// (fd, target) Replace target with a duplicate and return target. Equal
    /// valid descriptors are a no-op. Otherwise clear FD_CLOEXEC on target.
    SYS_dup2 = 30,

    /// (fd, command, argument) Duplicate with F_DUPFD or F_DUPFD_CLOEXEC,
    /// get/set FD_CLOEXEC with F_GETFD/F_SETFD, or access shared status flags
    /// with F_GETFL/F_SETFL. Only O_APPEND and O_NONBLOCK can be changed.
    /// Return the new fd, queried flags or zero for a setter.
    SYS_fcntl = 31,

    /// (name, flags) Create an empty page-backed file and return its fd.
    /// The label is at most 249 bytes excluding NUL. Only MFD_CLOEXEC is
    /// supported. Grow the file with ftruncate before mapping it.
    SYS_memfd_create = 32,

    /// (NanosMmapRequest *request, sizeof(*request)) Map private anonymous
    /// pages or a shared memory file. The versioned record carries all six
    /// mmap arguments. Return the selected guest address or a negative error.
    SYS_mmap = 33,

    /// (address, bytes) Unmap a page-aligned range, rounding a positive length
    /// up to whole pages. Partial removal can split a mapping. Kernel-managed
    /// thread mappings are protected. Return 0 on success.
    SYS_munmap = 34,

    /// (fd, request, argument) Dispatch a device-specific operation. The
    /// framebuffer, audio and synthesiser headers specify each argument layout.
    /// Return the device result or -ENOTTY for an unsupported operation.
    SYS_ioctl = 35,

    /// (domain, type, protocol) Return an IPv4 TCP stream or UDP datagram fd.
    /// Use AF_INET and zero or the matching protocol. Network calls return
    /// -ENETDOWN when the kernel is built without networking.
    SYS_socket = 36,

    /// (fd, NanosSockAddr4 *peer, bytes) Set the UDP peer or establish TCP.
    /// Return 0 on success. A non-blocking TCP connect can return -EINPROGRESS.
    /// Retry with the same peer to observe completion.
    SYS_connect = 37,

    /// (fd, buffer, bytes) Send to the connected peer. Return the accepted
    /// byte count. TCP may accept a prefix. UDP sends one datagram. The raw
    /// call has no flags register, so libos accepts only zero send flags.
    SYS_send = 38,

    /// (fd, buffer, capacity) Receive bytes and return the count. TCP returns
    /// zero at EOF for a non-empty request. A short UDP buffer discards the
    /// rest of that datagram. Only zero receive flags are supported by libos.
    SYS_recv = 39,

    /// (name, length, uint32_t *out) Resolve one DNS name to one IPv4 address.
    /// Length is 1..NANOS_DNS_NAME_MAX bytes excluding the terminating NUL.
    /// Return 0 after writing four bytes in network order, or a negative error.
    /// This Nanos ABI has no IPv6, service names, hints or result lists.
    /// Navy exposes this restricted operation through resolve_ipv4().
    SYS_getaddrinfo = 40,

    /// (NanosThreadCreate *request, sizeof(*request)) Start a thread in the
    /// current address space and return its positive TID. The versioned record
    /// supplies the entry point, argument, stack, guard and detach flag.
    /// A null stack requests kernel allocation. Failure starts no thread.
    SYS_thread_create = 41,

    /// () Return the caller's thread ID. TIDs are local to the process.
    /// A forked child retains the calling thread's ID.
    SYS_thread_self = 42,

    /// (result) Terminate the calling thread, retaining its result for join
    /// unless detached. Only the last live thread returns, with 1, so libos
    /// can run process cleanup with valid TLS before issuing SYS_exit.
    SYS_thread_exit = 43,

    /// (tid, uintptr_t *out) Wait for a joinable thread in this process,
    /// optionally copy its result and reclaim its slot. Return 0 on success.
    /// Only one joiner is allowed. A join cycle returns -EDEADLK.
    SYS_thread_join = 44,

    /// (tid) Give up the right to join a thread. Reclaim its slot on exit
    /// or immediately if it has exited. Return 0, or -EINVAL for an already
    /// detached thread or one with a joiner.
    SYS_thread_detach = 45,

    /// (pointer, value, operation) Process-private futex on an aligned uint32_t.
    /// This is the three-register Nanos ABI. The last argument selects the
    /// operation and determines the meaning of the first two arguments.
    ///
    /// NANOS_FUTEX_WAIT (0) takes a NanosFutexWait pointer and its byte size.
    /// Compare the word and enqueue atomically. A mismatch returns -EAGAIN.
    /// deadline_us is absolute monotonic time, or zero to wait indefinitely.
    /// Return 0 on wake, -ETIMEDOUT on expiry, or -ECANCELED for an enabled
    /// cancellation request if NANOS_FUTEX_CANCELLABLE was specified.
    ///
    /// NANOS_FUTEX_WAKE (1) takes the word address itself and a non-negative
    /// int limit. Return how many threads were woken, possibly zero. Neither
    /// operation writes the word. Callers must recheck their own condition.
    /// Unknown operations return -EINVAL.
    SYS_futex = 46,

    // 47 was the separate wake call. Both operations now use SYS_futex.

    /// (tid) Request deferred cancellation in the current process. Return 0
    /// after marking the request pending, or -ESRCH for a missing or exited
    /// thread. An enabled target blocked at a cancellation point is woken.
    SYS_thread_cancel = 48,

    /// (action, address, size) Control cancellation of the calling thread.
    /// NANOS_CANCEL_ENABLE/DISABLE return the previous enable flag. PENDING
    /// reports whether a request can be delivered. BIND registers a uint32_t
    /// in this thread's TLS, copies the current flag there and returns 0.
    /// Only BIND uses the address and size arguments.
    SYS_thread_cancel_state = 49,

    /// (NanosTimespec *duration, sizeof(*duration)) Sleep for a non-negative
    /// relative interval, rounding up to microseconds. Return 0 on completion.
    /// The reserved field must be zero. No remaining-time buffer is used.
    SYS_nanosleep = 50,

    /// (pollfd *fds, count, timeout_ms) Fill revents and return the number
    /// of ready records, or zero on timeout. Negative timeout waits indefinitely,
    /// zero checks once. A descriptor closed and reused during the wait reports
    /// POLLNVAL. At most FS_MAX_DESCRIPTORS records are accepted.
    SYS_poll = 51,

    // 52–54 belonged to the retired window manager. Keep them unassigned.

    /// (fd, NanosSockAddr4 *local, bytes) Bind a TCP or UDP socket and return 0.
    /// INADDR_ANY permits any local interface. Port zero selects an ephemeral
    /// port. The port and IPv4 address are in network byte order.
    SYS_bind = 55,

    /// (fd, backlog) Start or update a TCP listener. An unbound socket gets
    /// a wildcard address and ephemeral port. The queue limit is clamped to
    /// the available socket pool's range. Return 0 on success.
    SYS_listen = 56,

    /// (fd, peer, uint32_t *length) Return a new fd for one pending connection.
    /// A null peer ignores length. Otherwise length supplies the capacity and
    /// receives the full NanosSockAddr4 size, even if the copy was truncated.
    /// An empty queue blocks or returns -EAGAIN for a non-blocking listener.
    SYS_accept = 57
};
