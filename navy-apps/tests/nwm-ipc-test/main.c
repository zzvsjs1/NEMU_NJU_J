#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

enum
{
    PAGE_BYTES = 4096,
    INITIAL_VALUE = 0x1234,
    CHILD_VALUE = 0x5678,
    EXEC_VALUE = 0x4321
};

static volatile int private_global = INITIAL_VALUE;

static void expect_child(pid_t child, int expected_status)
{
    int status = -1;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status));
    assert(WEXITSTATUS(status) == expected_status);
}

static void check_nonblocking_pipe(void)
{
    int descriptors[2];
    char bytes[256] = {0};
    assert(pipe2(descriptors, O_NONBLOCK | O_CLOEXEC) == 0);
    assert(fcntl(descriptors[0], F_GETFD) == FD_CLOEXEC);
    assert((fcntl(descriptors[0], F_GETFL) & O_NONBLOCK) != 0);

    errno = 0;
    assert(read(descriptors[0], bytes, 1) == -1);
    assert(errno == EAGAIN);

    /* Fill the queue rather than assuming a particular kernel pipe capacity. */
    size_t queued = 0;

    for (;;)
    {
        ssize_t written = write(descriptors[1], bytes, sizeof(bytes));

        if (written < 0)
        {
            assert(errno == EAGAIN);
            break;
        }

        assert(written > 0);
        queued += (size_t)written;
        assert(queued <= 1024 * 1024);
    }

    assert(close(descriptors[1]) == 0);

    size_t drained = 0;

    for (;;)
    {
        ssize_t count = read(descriptors[0], bytes, sizeof(bytes));
        assert(count >= 0);

        if (count == 0)
            break;

        drained += (size_t)count;
    }

    assert(drained == queued);
    assert(close(descriptors[0]) == 0);
    puts("NWM_IPC_TEST: nonblocking pipe and EOF passed");
}

static void check_fork(uint32_t *shared, uint32_t *private_page)
{
    int report[2], gate[2];
    assert(pipe(report) == 0);
    assert(pipe(gate) == 0);
    pid_t parent = getpid();
    assert(parent > 0);
    pid_t child = fork();
    assert(child >= 0);

    if (child == 0)
    {
        char token;
        assert(getpid() != parent);
        assert(close(report[0]) == 0);
        assert(close(gate[1]) == 0);

        /* The gate keeps the child alive until the parent checks WNOHANG. */
        assert(read(gate[0], &token, 1) == 1 && token == 'G');
        assert(private_global == INITIAL_VALUE);
        assert(private_page[0] == INITIAL_VALUE);
        assert(shared[0] == INITIAL_VALUE);
        private_global = CHILD_VALUE;
        private_page[0] = CHILD_VALUE;
        shared[0] = CHILD_VALUE;
        assert(write(report[1], "R", 1) == 1);
        _exit(37);
    }

    assert(close(report[1]) == 0);
    assert(close(gate[0]) == 0);
    int status = -1;
    assert(waitpid(child, &status, WNOHANG) == 0);
    assert(write(gate[1], "G", 1) == 1);
    assert(close(gate[1]) == 0);

    char token;
    assert(read(report[0], &token, 1) == 1 && token == 'R');
    expect_child(child, 37);
    assert(read(report[0], &token, 1) == 0);
    assert(close(report[0]) == 0);
    assert(private_global == INITIAL_VALUE);
    assert(private_page[0] == INITIAL_VALUE);
    assert(shared[0] == CHILD_VALUE);

    errno = 0;
    assert(waitpid(child, &status, WNOHANG) == -1 && errno == ECHILD);
    puts("NWM_IPC_TEST: fork isolation, shared memory and wait passed");
}

static int exec_child(int argc, char **argv)
{
    assert(argc == 4);
    int inherited_fd = atoi(argv[2]);
    int closed_fd = atoi(argv[3]);
    errno = 0;
    assert(fcntl(closed_fd, F_GETFD) == -1 && errno == EBADF);
    assert(fcntl(inherited_fd, F_GETFD) == 0);

    uint32_t *shared = mmap(NULL, PAGE_BYTES, PROT_READ | PROT_WRITE,
                            MAP_SHARED, inherited_fd, 0);
    assert(shared != MAP_FAILED && shared[0] == CHILD_VALUE);
    assert(close(inherited_fd) == 0);

    /* The shared object must survive even after its last descriptor is closed. */
    shared[1] = EXEC_VALUE;
    assert(shared[1] == EXEC_VALUE);
    assert(munmap(shared, PAGE_BYTES) == 0);
    return 23;
}

static void check_exec(int memfd, uint32_t *shared)
{
    int inherited_fd = fcntl(memfd, F_DUPFD, 10);
    assert(inherited_fd >= 10);
    assert(fcntl(inherited_fd, F_GETFD) == 0);
    pid_t child = fork();
    assert(child >= 0);

    if (child == 0)
    {
        char inherited_text[16], closed_text[16];
        snprintf(inherited_text, sizeof(inherited_text), "%d", inherited_fd);
        snprintf(closed_text, sizeof(closed_text), "%d", memfd);
        char *const arguments[] = {
            "/bin/nwm-ipc-test", "--exec-child", inherited_text, closed_text, NULL,
        };
        char *const environment[] = {NULL};
        execve(arguments[0], arguments, environment);
        perror("NWM_IPC_TEST: execve");
        _exit(127);
    }

    assert(close(inherited_fd) == 0);
    assert(close(memfd) == 0);
    expect_child(child, 23);
    assert(shared[1] == EXEC_VALUE);
    puts("NWM_IPC_TEST: exec inheritance, CLOEXEC and mapping lifetime passed");
}

static void check_partial_unmap(void)
{
    uint8_t *pages = mmap(NULL, 3 * PAGE_BYTES, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(pages != MAP_FAILED);
    pages[0] = 11;
    pages[PAGE_BYTES] = 22;
    pages[2 * PAGE_BYTES] = 33;

    /* Removing the middle splits the mapping without disturbing either edge. */
    assert(munmap(pages + PAGE_BYTES, PAGE_BYTES) == 0);
    assert(pages[0] == 11 && pages[2 * PAGE_BYTES] == 33);
    assert(munmap(pages, PAGE_BYTES) == 0);
    assert(pages[2 * PAGE_BYTES] == 33);
    assert(munmap(pages + 2 * PAGE_BYTES, PAGE_BYTES) == 0);
    puts("NWM_IPC_TEST: partial unmap passed");
}

static void check_page_reclamation(void)
{
    const size_t mapping_bytes = 4 * 1024 * 1024;

    /*
     * Forty separate 4 MiB mappings account for 160 MiB in total, exceeding a
     * 128 MiB guest without holding more than 4 MiB at once. A bump allocator
     * that forgets to reclaim unmapped pages cannot complete this loop.
     */
    for (int iteration = 0; iteration < 40; iteration++)
    {
        uint8_t *pages = mmap(NULL, mapping_bytes, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        assert(pages != MAP_FAILED);
        assert(pages[0] == 0 && pages[mapping_bytes - 1] == 0);
        pages[0] = 0xa5;
        pages[mapping_bytes - 1] = 0x5a;
        assert(munmap(pages, mapping_bytes) == 0);
    }

    puts("NWM_IPC_TEST: page reclamation and zero-fill passed");
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--exec-child") == 0)
        return exec_child(argc, argv);

    puts("NWM_IPC_TEST: begin");
    check_nonblocking_pipe();
    int memfd = memfd_create("nwm-ipc-test", MFD_CLOEXEC);
    assert(memfd >= 0);
    assert(fcntl(memfd, F_GETFD) == FD_CLOEXEC);
    assert(dup2(memfd, memfd) == memfd);
    assert(fcntl(memfd, F_GETFD) == FD_CLOEXEC);
    assert(ftruncate(memfd, PAGE_BYTES) == 0);

    uint32_t *shared = mmap(NULL, PAGE_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
    uint32_t *private_page = mmap(NULL, PAGE_BYTES, PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(shared != MAP_FAILED && private_page != MAP_FAILED);

    errno = 0;
    assert(ftruncate(memfd, 0) == -1 && errno == EBUSY);

    for (size_t i = 0; i < PAGE_BYTES / sizeof(*shared); i++)
        assert(shared[i] == 0 && private_page[i] == 0);

    private_page[0] = INITIAL_VALUE;
    uint32_t initial = INITIAL_VALUE;
    assert(write(memfd, &initial, sizeof(initial)) == sizeof(initial));
    assert(shared[0] == INITIAL_VALUE);

    /* Duplicated descriptors share an offset and status flags, but not FD flags. */
    int alias = dup(memfd);
    assert(alias >= 0 && fcntl(alias, F_GETFD) == 0);
    assert(fcntl(alias, F_SETFL, O_NONBLOCK) == 0);
    assert((fcntl(memfd, F_GETFL) & O_NONBLOCK) != 0);
    assert(lseek(alias, 0, SEEK_SET) == 0);
    uint32_t value = 0;
    assert(read(memfd, &value, sizeof(value)) == sizeof(value));
    assert(value == INITIAL_VALUE);
    assert(lseek(alias, 0, SEEK_CUR) == sizeof(value));
    assert(close(alias) == 0);

    errno = 0;
    assert(mmap(NULL, 0, PROT_READ, MAP_SHARED, memfd, 0) == MAP_FAILED);
    assert(errno == EINVAL);
    assert(mmap(NULL, PAGE_BYTES, PROT_EXEC, MAP_SHARED, memfd, 0) == MAP_FAILED);
    check_fork(shared, private_page);
    check_exec(memfd, shared);
    assert(munmap(shared, PAGE_BYTES) == 0);
    assert(munmap(private_page, PAGE_BYTES) == 0);
    check_partial_unmap();
    check_page_reclamation();
    puts("NWM_IPC_TEST: PASS");
    return 0;
}
