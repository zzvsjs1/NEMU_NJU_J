#include <fs.h>
#include <thread.h>
#include <errno.h>
#include <net.h>
#include <syscall.h>
#include <syscall_trap.h>
#include <poll.h>
#include <lwip/dns.h>
#include <lwip/mem.h>
#include <lwip/memp.h>
#include <lwip/netif.h>
#include <lwip/sys.h>
#include <lwip/timeouts.h>

#define NEMU_PLATFORM_CONSTANTS_ONLY
#include <nemu.h>
#undef NEMU_PLATFORM_CONSTANTS_ONLY

// Check the Navy descriptor ABI without importing newlib's hosted time and process types.
enum
{
    F_SETFD = 2,
    F_SETFL = 4,
    FD_CLOEXEC = 1,
    O_NONBLOCK = 0x4000
};

static uint8_t *buffers;
static volatile bool timer_expired;
static volatile bool peer_finished;

/**
 * @brief Give the kernel thread two writable pages followed by a read-only page.
 * This exercises syscall access checks without loading a user executable.
 */
void net_test_map_buffers(PCB *process)
{
    protect(&process->as);
    buffers = new_page(3);
    assert(buffers);

    for (int i = 0; i < 3; ++i)
    {
        const int protection = i == 2 ? MMAP_READ : MMAP_READ | MMAP_WRITE;
        map(&process->as, (uint8_t *)process->as.area.start + i * PGSIZE, buffers + i * PGSIZE, protection);
    }

#if defined(__ISA_X86__)
    process->leader->cp->cr3 = process->as.ptr;
#else
    process->leader->cp->pdir = process->as.ptr;
#endif
}

/**
 * @brief Kernel threads may use direct addressing outside traps. Fill and inspect
 * the physical alias, then pass the mapped virtual address to the syscall.
 */
static uintptr_t user_address(const void *ptr)
{
    return (uintptr_t)current->as.area.start + ((const uint8_t *)ptr - buffers);
}

/** @brief Check socket validation, shared status flags and descriptor rollback on pool exhaustion. */
static void check_descriptors(const NanosSockAddr4 *peer)
{
    static FsProcess child;
    NanosStat stat;
    char byte;

    assert(fs_recv(-1, &byte, 1) == -EBADF);
    assert(fs_send(1, &byte, 1) == -ENOTSOCK);
    assert(fs_socket(0, NANOS_SOCK_STREAM, 0) == -EAFNOSUPPORT);
    assert(fs_socket(NANOS_AF_INET, NANOS_SOCK_DGRAM, NANOS_IPPROTO_TCP) == -EPROTONOSUPPORT);

    int fd = fs_socket(NANOS_AF_INET, NANOS_SOCK_DGRAM, 0);
    assert(fd == 3);
    assert(fs_fstat(fd, &stat) == 0 && (stat.mode & NANOS_S_IFMT) == NANOS_S_IFSOCK);
    assert((intptr_t)fs_lseek(fd, 0, SEEK_SET) == -ESPIPE);
    assert(fs_connect(fd, peer, sizeof(*peer) - 1) == -EINVAL);
    assert(fs_connect(fd, peer, sizeof(*peer)) == 0);

    // O_NONBLOCK belongs to the shared socket. FD_CLOEXEC belongs only to the duplicate.
    int copy = fs_dup(fd);
    assert(copy == 4);
    assert(fs_fcntl(copy, F_SETFL, O_NONBLOCK) == 0);
    assert(fs_is_nonblocking(fd));
    assert(fs_fcntl(copy, F_SETFD, FD_CLOEXEC) == 0);

    fs_process_clone(&child, &current->files);
    fs_process_exec(&child);
    fs_process_switch(&child);
    assert(fs_close(copy) == -EBADF);
    assert(fs_close(fd) == 0);
    fs_process_close_all(&child);

    fs_process_switch(&current->files);
    assert(fs_close(fd) == 0);
    assert(fs_recv(copy, &byte, 1) == -EAGAIN);
    assert(fs_close(copy) == 0);

    // The failed open at the socket limit must also return its descriptor to the table.
    for (int pass = 0; pass < 2; ++pass)
    {
        for (int i = 0; i < NANOS_MAX_SOCKETS; ++i)
        {
            assert(fs_socket(NANOS_AF_INET, NANOS_SOCK_STREAM, 0) == i + 3);
        }

        assert(fs_socket(NANOS_AF_INET, NANOS_SOCK_DGRAM, 0) == -ENOBUFS);

        for (int i = 0; i < NANOS_MAX_SOCKETS; ++i)
        {
            assert(fs_close(i + 3) == 0);
        }
    }

    printf("NET DESCRIPTORS PASS\n");
}

/** @brief Confirm that the protocol timer fired while the second group held focus. */
static void timer_callback(void *arg)
{
    assert(foreground_group_id() == 1);
    timer_expired = true;
}

static void check_pending_lease(void)
{
    // Before DHCP supplies an address, the stack cannot start a TCP handshake.
    assert(!net_ready());
    NanosSockAddr4 peer = {.family = NANOS_AF_INET, .port = lwip_htons(NET_TEST_PORT), .address = lwip_htonl(NEMU_NET_GATEWAY)};
    int fd = fs_socket(NANOS_AF_INET, NANOS_SOCK_STREAM, 0);

    assert(fd == 3 && fs_fcntl(fd, F_SETFL, O_NONBLOCK) == 0);
    memcpy(buffers, &peer, sizeof(peer));
    assert(nanos_trap(SYS_connect, fd, user_address(buffers), sizeof(peer)) == -EAGAIN);
    assert(fs_close(fd) == 0);
}

/** @brief Exercise listener readiness, peer-buffer validation and port lifetime across duplicates. */
static void check_listeners(void)
{
    const uintptr_t addr = user_address(buffers + 1);
    const uintptr_t addrlen = user_address(buffers + 33);
    const uintptr_t read_only = user_address(buffers + 2 * PGSIZE);
    NanosSockAddr4 local = {.family = NANOS_AF_INET, .port = lwip_htons(18081)};
    const uint32_t length = sizeof(local);
    const int listener = fs_socket(NANOS_AF_INET, NANOS_SOCK_STREAM, 0);
    assert(listener == 3 && fs_fcntl(listener, F_SETFL, O_NONBLOCK) == 0);

    // Unaligned ABI buffers are valid. Invalid output ranges must fail
    // before the kernel consumes a connection or waits for a new one.
    memcpy(buffers + 1, &local, length);
    memcpy(buffers + 33, &length, sizeof(length));
    assert(nanos_trap(SYS_bind, listener, addr, length) == 0);
    assert(nanos_trap(SYS_bind, listener, addr, length) == -EINVAL);
    assert(nanos_trap(SYS_accept, listener, 0, 0) == -EINVAL);
    assert(nanos_trap(SYS_listen, listener, 1, 0) == 0);
    assert(nanos_trap(SYS_listen, listener, 1000, 0) == 0);
    assert(nanos_trap(SYS_accept, listener, addr, read_only) == -EFAULT);
    assert(nanos_trap(SYS_accept, listener, read_only - length + 1, addrlen) == -EFAULT);
    assert(nanos_trap(SYS_accept, listener, addr, addrlen) == -EAGAIN);
    assert(nanos_trap(SYS_accept, listener, 0, read_only) == -EAGAIN);
    assert(fs_poll_events(&current->files, listener, POLLIN | POLLOUT, 1, current_group_id()) == 0);

    // Duplicating a listener keeps the local port reserved to the last close.
    int copy = fs_dup(listener);
    assert(copy == 4 && fs_close(listener) == 0);
    int other = fs_socket(NANOS_AF_INET, NANOS_SOCK_STREAM, 0);
    assert(other == listener);
    assert(nanos_trap(SYS_bind, other, addr, length - 1) == -EINVAL);
    assert(nanos_trap(SYS_bind, other, addr, length) == -EADDRINUSE);
    assert(fs_close(copy) == 0);
    local.address = lwip_htonl(NEMU_NET_GATEWAY);
    memcpy(buffers + 1, &local, length);
    assert(nanos_trap(SYS_bind, other, addr, length) == -EADDRNOTAVAIL);
    local.address = lwip_htonl(NEMU_NET_GUEST_IP);
    memcpy(buffers + 1, &local, length);
    assert(nanos_trap(SYS_bind, other, addr, length) == 0);
    assert(fs_close(other) == 0);

    // Each unbound listener needs a distinct ephemeral port and must free
    // its lightweight listen PCB even if no remote peer has ever connected.
    for (int i = 0; i < NANOS_MAX_SOCKETS; ++i)
    {
        int fd = fs_socket(NANOS_AF_INET, NANOS_SOCK_STREAM, 0);
        assert(fd == i + 3);
        assert(nanos_trap(SYS_listen, fd, 0, 0) == 0);
    }

    for (int i = 0; i < NANOS_MAX_SOCKETS; ++i)
    {
        assert(fs_close(i + 3) == 0);
    }

    printf("NET LISTENERS PASS\n");
}

static void wait_for_lease(void)
{
    const uint32_t start = sys_now();

    while (!net_ready())
    {
        assert(sys_now() - start < 15000);
        yield();
    }

    assert(ip4_addr_get_u32(netif_ip4_addr(netif_default)) == lwip_htonl(NEMU_NET_GUEST_IP));
    assert(ip4_addr_get_u32(netif_ip4_gw(netif_default)) == lwip_htonl(NEMU_NET_GATEWAY));
    assert(ip4_addr_get_u32(netif_ip4_netmask(netif_default)) == lwip_htonl(0xffffff00u));
    assert(ip4_addr_get_u32(dns_getserver(0)) == lwip_htonl(NEMU_NET_DNS));
    printf("NET DHCP PASS\n");

    // Redirect DNS to the local test peer only after checking the DHCP settings.
    dns_setserver(0, netif_ip4_gw(netif_default));

    for (int i = 1; i < DNS_MAX_SERVERS; ++i)
    {
        dns_setserver(i, NULL);
    }
}

/**
 * @brief Exercise malformed names, negative replies, abandoned requests and a full DNS table.
 * @return The test gateway address in network byte order.
 */
static uint32_t check_resolver(uint8_t *buffer)
{
    char *name = (char *)buffer;
    uint32_t address;
    uint8_t *reply = buffer + 65; // Deliberately unaligned.
    const uintptr_t output = user_address(reply);

    strcpy(name, "bad..test");
    assert(nanos_trap(SYS_getaddrinfo, user_address(name), strlen(name), output) == -EINVAL);

    strcpy(name, "missing.test");
    assert(nanos_trap(SYS_getaddrinfo, user_address(name), strlen(name), output) == -EHOSTUNREACH);

    // Release one lookup before its reply arrives. Its callback must remain
    // independent of a subsequent request for the same name.
    strcpy(name, "gateway.test");
    NetLookup *abandoned = NULL;
    assert(net_resolve_ipv4(&abandoned, name, strlen(name), &address) == -EAGAIN);
    assert(abandoned);
    net_lookup_release(abandoned);

    assert(nanos_trap(SYS_getaddrinfo, user_address(name), strlen(name), output) == 0);
    memcpy(&address, reply, sizeof(address));
    assert(address == lwip_htonl(NEMU_NET_GATEWAY));
    // Interrupts are disabled, so callbacks cannot free a request slot
    // between these raw calls. A full table has no callback to wait for.
    NetLookup *busy[DNS_TABLE_SIZE] = {0};
    for (size_t i = 0; i < LENGTH(busy); ++i)
    {
        assert(net_resolve_ipv4(&busy[i], name, strlen(name), &address) == -EAGAIN);
        assert(busy[i] && !net_lookup_ready(busy[i]));
    }

    NetLookup *full = NULL;
    assert(net_resolve_ipv4(&full, name, strlen(name), &address) == -ENOBUFS && !full);
    for (size_t i = 0; i < LENGTH(busy); ++i)
    {
        net_lookup_release(busy[i]);
    }

    printf("NET DNS PASS\n");
    return address;
}

static int connect_to(int type, const NanosSockAddr4 *peer, uint8_t *buffer, bool start_nonblocking)
{
    int fd = nanos_trap(SYS_socket, NANOS_AF_INET, type, 0);
    assert(fd == 3);

    // The syscall must accept an unaligned peer address on every ISA.
    uint8_t *address = buffer + 1;
    memcpy(address, peer, sizeof(*peer));

    if (start_nonblocking)
    {
        assert(fs_fcntl(fd, F_SETFL, O_NONBLOCK) == 0);
        assert(nanos_trap(SYS_connect, fd, user_address(address), sizeof(*peer)) == -EINPROGRESS);
        assert(fs_fcntl(fd, F_SETFL, 0) == 0);
    }

    intptr_t status = nanos_trap(SYS_connect, fd, user_address(address), sizeof(*peer));

    if (status < 0)
    {
        panic("connect failed: %d", (int)status);
    }

    return fd;
}

static void check_udp(const NanosSockAddr4 *peer, uint8_t *buffer)
{
    int fd = connect_to(NANOS_SOCK_DGRAM, peer, buffer, false);
    uintptr_t data = user_address(buffer);

    // Cross into the read-only page, start beyond the last page, then overflow the range.
    assert(nanos_trap(SYS_recv, fd, data + 2 * PGSIZE - 1, 2) == -EFAULT);
    assert(nanos_trap(SYS_send, fd, data + 3 * PGSIZE, 1) == -EFAULT);
    assert(nanos_trap(SYS_recv, fd, data, UINTPTR_MAX) == -EFAULT);
    assert(nanos_trap(SYS_send, fd, data, 1473) == -EMSGSIZE);

    assert(fs_fcntl(fd, F_SETFL, O_NONBLOCK) == 0);
    assert(nanos_trap(SYS_recv, fd, data, 1) == -EAGAIN);
    assert(fs_fcntl(fd, F_SETFL, 0) == 0);

    // No datagram has been sent, so only the blocking deadline can complete this receive.
    uint64_t before = io_read(AM_TIMER_UPTIME).us;
    assert(nanos_trap(SYS_recv, fd, data, 1) == -ETIMEDOUT);
    assert(io_read(AM_TIMER_UPTIME).us - before >= NANOS_NET_TIMEOUT_US);
    assert(!current_thread->net_deadline_us);

    // With no queued acknowledgement to wait on, a local allocation
    // failure must not restart an immediately writable descriptor.
    void *chunks[MEM_SIZE / 1024];
    size_t used = 0;
    while (used < LENGTH(chunks) && (chunks[used] = mem_malloc(1024)) != NULL)
    {
        ++used;
    }

    assert(fs_send(fd, buffer, 1200) == -ENOBUFS);
    while (used)
    {
        mem_free(chunks[--used]);
    }

    const char message[] = "udp\0echo";
    memcpy(buffer, message, sizeof(message));

    // A truncated datagram must not leave a tail for the next receive.
    assert(nanos_trap(SYS_send, fd, data, sizeof(message)) == sizeof(message));
    assert(nanos_trap(SYS_recv, fd, data + 32, 3) == 3);
    assert(memcmp(buffer + 32, message, 3) == 0);
    assert(fs_recv(fd, buffer, 1) == -EAGAIN);

    assert(nanos_trap(SYS_write, fd, data, sizeof(message)) == sizeof(message));
    assert(nanos_trap(SYS_read, fd, data + 32, 64) == sizeof(message));
    assert(memcmp(buffer + 32, message, sizeof(message)) == 0);
    assert(nanos_trap(SYS_close, fd, 0, 0) == 0);
    printf("NET UDP TIMEOUT PASS\n");
}

static void read_part(int fd, uint8_t *buffer, const char *expected)
{
    size_t length = strlen(expected);

    for (size_t done = 0; done < length;)
    {
        intptr_t n = nanos_trap(SYS_recv, fd, user_address(buffer), 3);
        assert(n > 0 && n <= 3 && (size_t)n <= length - done);
        assert(memcmp(buffer, expected + done, n) == 0);
        done += n;
    }
}

/** @brief Check whether an outstanding acknowledgement can relieve a TCP segment shortage. */
static void check_segment_pressure(int fd, uint8_t *buffer, bool awaiting_ack)
{
    void *segments[MEMP_NUM_TCP_SEG];
    size_t used = 0;
    while (used < LENGTH(segments) && (segments[used] = memp_malloc(MEMP_TCP_SEG)) != NULL)
    {
        ++used;
    }

    // Exercise the same shortage with and without an outstanding segment.
    // Only the former can be woken by a later ACK on this socket.
    assert(fs_send(fd, buffer, TCP_MSS) == (awaiting_ack ? -EAGAIN : -ENOBUFS));
    const int events = fs_poll_events(&current->files, fd, POLLOUT, 1, current_group_id());
    assert(events == (awaiting_ack ? 0 : POLLOUT));
    while (used)
    {
        memp_free(MEMP_TCP_SEG, segments[--used]);
    }
}

/** @brief Verify that a peer FIN still allows writes and that a full send queue suppresses POLLOUT. */
static void check_half_close(int fd, uint8_t *buffer, size_t length)
{
    // The peer sent FIN but still accepts data. Without an intervening
    // trap no ACK can refill our window. EOF must wake only a reader.
    for (size_t i = 0; i < length; ++i)
    {
        buffer[i] = (uint8_t)i;
    }

    assert(TCP_SND_BUF < length && fs_send(fd, buffer, TCP_SND_BUF) == TCP_SND_BUF);
    assert(fs_send(fd, buffer + TCP_SND_BUF, 1) == -EAGAIN);
    assert(fs_poll_events(&current->files, fd, POLLOUT, 1, current_group_id()) == 0);
    assert(fs_poll_events(&current->files, fd, POLLIN, 1, current_group_id()) == POLLIN);

    size_t sent = TCP_SND_BUF;
    while (sent < length)
    {
        intptr_t n = nanos_trap(SYS_send, fd, user_address(buffer + sent), length - sent);
        assert(n > 0 && (size_t)n <= length - sent);
        sent += n;
    }

    printf("NET HALF CLOSE PASS\n");
}

static void check_tcp(const NanosSockAddr4 *peer, uint8_t *buffer)
{
    const size_t length = 6144;

    for (int turn = 0; turn < 3; ++turn)
    {
        int fd = connect_to(NANOS_SOCK_STREAM, peer, buffer, turn == 0);
        assert(fs_connect(fd, peer, sizeof(*peer)) == -EISCONN);

        for (size_t i = 0; i < length; ++i)
        {
            buffer[i] = (uint8_t)i;
        }

        // The request exceeds TCP_SND_BUF. Verify the first short write and
        // submit exactly the remainder, even when the send window is full.
        size_t sent = 0;
        if (turn == 1)
        {
            check_segment_pressure(fd, buffer, false);
            assert(fs_send(fd, buffer, TCP_MSS) == TCP_MSS);
            sent = TCP_MSS;
            check_segment_pressure(fd, buffer + sent, true);
        }

        while (sent < length)
        {
            intptr_t n = nanos_trap(SYS_send, fd, user_address(buffer + sent), length - sent);
            assert(n > 0 && (size_t)n <= length - sent);
            assert(sent || (size_t)n < length);
            sent += n;
        }

        read_part(fd, buffer, "first part");
        buffer[0] = turn == 2 ? '>' : '+';
        assert(nanos_trap(SYS_write, fd, user_address(buffer), 1) == 1);

        // Echo more than one receive window. The pattern must survive
        // segmented packets, window updates, wraparound and unaligned reads.
        for (size_t done = 0; done < length;)
        {
            size_t chunk = LWIP_MIN(257, length - done);
            intptr_t n = nanos_trap(SYS_recv, fd, user_address(buffer + done), chunk);
            assert(n > 0 && (size_t)n <= chunk);

            for (intptr_t i = 0; i < n; ++i)
            {
                assert(buffer[done + i] == (uint8_t)(done + i));
            }

            done += n;
        }

        read_part(fd, buffer, "second part");
        assert(nanos_trap(SYS_read, fd, user_address(buffer), 1) == 0);
        if (turn == 2)
        {
            check_half_close(fd, buffer, length);
        }

        assert(nanos_trap(SYS_close, fd, 0, 0) == 0);
    }

    // The host reserves the TCP port matching the DNS server but never listens on it.
    NanosSockAddr4 closed = *peer;
    closed.port = lwip_htons(NET_TEST_DNS_PORT);
    int fd = nanos_trap(SYS_socket, NANOS_AF_INET, NANOS_SOCK_STREAM, NANOS_IPPROTO_TCP);
    assert(fd == 3);
    memcpy(buffer, &closed, sizeof(closed));
    assert(nanos_trap(SYS_connect, fd, user_address(buffer), sizeof(closed)) == -ECONNREFUSED);
    assert(nanos_trap(SYS_close, fd, 0, 0) == 0);
    printf("NET TCP REUSE EOF PASS\n");
}

void net_test_thread(void *arg)
{
    // Serialise raw API calls as in the normal trap handler and yield explicitly.
    iset(false);

    if (current_group_id() == 1)
    {
        const uint32_t start = sys_now();
        while (!timer_expired)
        {
            assert(sys_now() - start < 5000);
            yield();
        }

        assert(switch_fg_pcb(0));
        peer_finished = true;

        // The first thread can now block in DNS or a socket call. Remain a
        // runnable background task to exercise progress during these waits.
        for (;;)
        {
            yield();
        }
    }

    if (!io_read(AM_NET_CONFIG).present)
    {
        assert(nanos_trap(SYS_socket, NANOS_AF_INET, NANOS_SOCK_STREAM, 0) == -ENETDOWN);
        printf("NET ABSENT PASS\n");
        halt(0);
    }

    check_pending_lease();

    // A focus change is independent of the next scheduling decision. Wait
    // for the peer to observe the timeout and hand focus back explicitly.
    assert(switch_fg_pcb(1));
    const uint32_t start = sys_now();
    sys_timeout(25, timer_callback, NULL);
    while (!peer_finished)
    {
        assert(sys_now() - start < 5000);
        yield();
    }

    assert(timer_expired && foreground_group_id() == 0 && current_group_id() == 0);
    printf("NET FOREGROUND TIMER PASS\n");

    wait_for_lease();
    NanosSockAddr4 peer = {.family = NANOS_AF_INET, .port = lwip_htons(NET_TEST_PORT), .address = check_resolver(buffers)};

    check_descriptors(&peer);
    check_listeners();
    check_udp(&peer, buffers);
    check_tcp(&peer, buffers);

    printf("NET STACK PASS\n");
    halt(0);
}
