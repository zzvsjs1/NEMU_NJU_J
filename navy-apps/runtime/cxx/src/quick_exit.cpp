#include <atomic>
#include <cstdlib>

namespace
{
struct Handler
{
    void (*call)();
    Handler *next;
};

// Newlib 4.6 walks a snapshot of its list, so a registration made by a
// callback can succeed and then be skipped. Pop one entry at a time in
// the C++ profile. The OS reclaims all entries with the process, keeping
// the exit path free of allocator locks and previously read pointers valid.
constinit std::atomic<Handler *> pending;
static_assert(decltype(pending)::is_always_lock_free);

void run_handlers() noexcept
{
    Handler *head = pending.load();
    while (head)
    {
        if (pending.compare_exchange_weak(head, head->next))
        {
            // The noexcept boundary turns escaping exceptions into terminate().
            head->call();
            head = pending.load();
        }
    }
}
}

// The Navy adapter is linked before Newlib. C and C++ callers in the same
// executable therefore use one process-wide stack of quick exit handlers.
extern "C" int at_quick_exit(void (*call)()) noexcept
{
    auto *entry = static_cast<Handler *>(std::malloc(sizeof(Handler)));
    if (!entry)
    {
        return 1;
    }

    entry->call = call;
    entry->next = pending.load();
    while (!pending.compare_exchange_weak(entry->next, entry))
    {
        // A competing registration updated the head and thus entry->next.
    }

    return 0;
}

extern "C" [[noreturn]] void quick_exit(int status) noexcept
{
    run_handlers();
    std::_Exit(status);
}
