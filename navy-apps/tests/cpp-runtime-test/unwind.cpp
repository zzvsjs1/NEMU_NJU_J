#include <stdexcept>
#include <cstdlib>

extern int cleanup_order;

struct Trace
{
    int id;

    ~Trace()
    {
        // Record destruction without allocating whilst an exception is active.
        cleanup_order = cleanup_order * 10 + id;
    }
};

__attribute__((noinline)) static void leaf()
{
    Trace third{3};
    throw std::runtime_error("navy unwind");
}

__attribute__((noinline)) static void middle()
{
    Trace second{2};
    leaf();
}

__attribute__((noinline)) void unwind_across_functions()
{
    Trace first{1};
    middle();
}

__attribute__((noinline)) static int throwing_compare(const void *, const void *)
{
    throw 23;
}

__attribute__((noinline)) void unwind_through_c_library()
{
    Trace fourth{4};
    int values[] = {3, 2, 1};

    // qsort is compiled as C in Newlib. Its frame also needs unwind metadata
    // for an exception from the callback to reach this C++ cleanup correctly.
    std::qsort(values, 3, sizeof(int), throwing_compare);
}
