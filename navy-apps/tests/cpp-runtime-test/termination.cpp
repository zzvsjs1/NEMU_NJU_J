#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <sys/wait.h>
#include <type_traits>
#include <unistd.h>

// Check the types exported by <cstdlib>. A direct call alone may benefit
// from compiler knowledge of a C function even if its declaration is wrong.
static_assert(std::is_nothrow_invocable_v<decltype(&std::quick_exit), int>);
static_assert(std::is_nothrow_invocable_v<decltype(&std::at_quick_exit), void (*)()>);

namespace
{
// Report callback execution through a pipe. Neither quick_exit nor _Exit
// should flush stdio, run normal exit handlers or destroy live objects.
int report_fd;

void unexpected_cleanup()
{
    std::_Exit(90);
}

struct Guard
{
    ~Guard()
    {
        unexpected_cleanup();
    }
};

void report(char value)
{
    if (write(report_fd, &value, 1) != 1)
    {
        std::_Exit(91);
    }
}

enum class Mode
{
    Quick,
    Immediate,
    Throw
};

void check_child(Mode mode, int expected_status)
{
    int channel[2];
    assert(pipe(channel) == 0);
    pid_t child = fork();
    assert(child >= 0);
    if (child == 0)
    {
        close(channel[0]);
        report_fd = channel[1];
        Guard local;
        thread_local Guard tls;
        (void)tls;
        assert(std::atexit(unexpected_cleanup) == 0);
        assert(std::at_quick_exit([] { report('A'); }) == 0);
        assert(std::at_quick_exit([] {
            report('B');
            // A successful registration from inside a callback must be
            // honoured before the older handler, even during termination.
            assert(std::at_quick_exit([] { report('C'); }) == 0);
        }) == 0);

        if (mode == Mode::Immediate)
        {
            std::_Exit(37);
        }

        if (mode == Mode::Throw)
        {
            std::set_terminate([] { std::_Exit(38); });
            assert(std::at_quick_exit([] { throw 23; }) == 0);
        }

        try
        {
            void (*volatile finish)(int) = std::quick_exit;
            finish(39);
            std::_Exit(93);
        }
        catch (...)
        {
            // An exception escaping the callback must not reach the caller.
            std::_Exit(92);
        }
    }

    close(channel[1]);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status));
    assert(WEXITSTATUS(status) == expected_status);
    char value;
    if (mode == Mode::Quick)
    {
        assert(read(channel[0], &value, 1) == 1 && value == 'B');
        assert(read(channel[0], &value, 1) == 1 && value == 'C');
        assert(read(channel[0], &value, 1) == 1 && value == 'A');
    }

    assert(read(channel[0], &value, 1) == 0);
    close(channel[0]);
}
}

void check_termination()
{
    check_child(Mode::Quick, 39);
    check_child(Mode::Immediate, 37);
    check_child(Mode::Throw, 38);

    // The parent must return normally without invoking its quick handlers.
    assert(std::at_quick_exit(unexpected_cleanup) == 0);
    std::puts("CPP_TERMINATION: PASS");
}
