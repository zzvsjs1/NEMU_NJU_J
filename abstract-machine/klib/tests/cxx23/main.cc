#include <exception>
#include <new>
#include <typeinfo>
#include <klib.h>
#include "initialiser.h"

static_assert(__cplusplus > 202002L, "This test requires C++23");

extern "C" int __cxa_atexit(void (*)(void *), void *, void *);
extern "C" void __cxa_finalize(void *);
extern "C" int __cxa_guard_acquire(uint64_t *);
extern "C" void __cxa_guard_release(uint64_t *);
extern "C" void __cxa_guard_abort(uint64_t *);

namespace
{
constinit int phase;

void step(int expected)
{
    assert(phase == expected);
    ++phase;
}

void preinit()
{
    step(0);
}

__attribute__((used, section(".preinit_array"))) void (*const before_init)() = preinit;

struct Recorder
{
    int last_step;

    Recorder(int first, int last) : last_step(last)
    {
        step(first);
    }

    ~Recorder()
    {
        step(last_step);
    }
};

// Deliberately reverse the declaration order to test linker priority sorting.
Recorder normal{3, 7};
Recorder later __attribute__((init_priority(300))) {2, 8};
Recorder early __attribute__((init_priority(200))) {1, 9};

__attribute__((constructor(250))) void test_early_unwind()
{
    // Frame and destructor registration must leave the heap untouched.
    // The first throw builds libgcc's frame index, retained until CRT exit.
    assert(phase == 2 && klib_heap_stats().free_bytes == 0);
    try
    {
        throw 23;
    }
    catch (int value)
    {
        assert(value == 23);
    }
}

Recorder &local()
{
    static Recorder instance{4, 6};
    return instance;
}

__attribute__((destructor(101))) void finish()
{
    step(11);
    // Even the last guest callback must still have registered unwind frames.
    try
    {
        throw 23;
    }
    catch (int value)
    {
        assert(value == 23);
        putstr("AM C++23 PASS\n");
    }
}

__attribute__((destructor(200))) void after_objects()
{
    step(10);
}

void test_guards()
{
    Recorder &first = local();
    assert(&local() == &first);
    step(5);

    // Check the guard ABI directly as well as through a throwing initialiser.
    uint64_t guard = 0;
    assert(__cxa_guard_acquire(&guard) == 1);
    __cxa_guard_abort(&guard);
    assert(__cxa_guard_acquire(&guard) == 1);
    __cxa_guard_release(&guard);
    assert(__cxa_guard_acquire(&guard) == 0);
}

int attempts;
int cleanups;

int guarded_value()
{
    static int value = initialise(attempts, cleanups);
    return value;
}

void test_exceptions()
{
    std::exception_ptr saved;
    try
    {
        try
        {
            guarded_value();
            panic("first initialisation did not throw");
        }
        catch (const Failure &failure)
        {
            assert(attempts == 1 && cleanups == 1);
            assert(typeid(failure) == typeid(Retry));
            assert(dynamic_cast<const Retry *>(&failure) != nullptr);
            assert(dynamic_cast<const Other *>(&failure) == nullptr);
            saved = std::current_exception();
            throw;
        }
    }
    catch (const Retry &)
    {
        // The first attempt must have aborted its guard. The second commits
        // it, so the third call must not enter the initialiser again.
        assert(guarded_value() == 23);
        assert(guarded_value() == 23);
        assert(attempts == 2 && cleanups == 1);
    }

    // Keep the original exception alive after leaving both handlers.
    assert(saved && !std::current_exception());
    try
    {
        std::rethrow_exception(saved);
    }
    catch (const Failure &failure)
    {
        try
        {
            (void)dynamic_cast<const Other &>(failure);
            panic("invalid reference cast succeeded");
        }
        catch (const std::bad_cast &)
        {
            putstr("AM RTTI PASS\n");
        }
    }

    assert(std::uncaught_exceptions() == 0);
    putstr("AM exceptions PASS\n");
}

void test_bad_alloc()
{
    // Consume every free span, including holes before the frame index.
    // Throwing bad_alloc must now use GCC's static emergency pool.
    KlibHeapStats before = klib_heap_stats();
    void *blocks[8];
    size_t count = 0;
    while (size_t available = klib_heap_stats().largest_free)
    {
        assert(count < LENGTH(blocks));
        void *block = malloc(available);
        assert(block);
        blocks[count++] = block;
    }

    assert(klib_heap_stats().free_bytes == 0);
    assert(::operator new(1, std::nothrow) == nullptr);
    try
    {
        ::operator delete(::operator new(1));
        panic("ordinary new returned on allocation failure");
    }
    catch (const std::bad_alloc &)
    {
        putstr("AM bad_alloc PASS\n");
    }

    while (count)
    {
        free(blocks[--count]);
    }

    assert(klib_heap_stats().free_bytes == before.free_bytes);
}

void test_finalize()
{
    int a = 0, b = 0;
    auto increment = [](void *p) { ++*static_cast<int *>(p); };
    assert(__cxa_atexit(increment, &a, &a) == 0);
    assert(__cxa_atexit(increment, &b, &b) == 0);
    // Select an entry below the top and leave all real objects registered.
    __cxa_finalize(&a);
    __cxa_finalize(&a);
    assert(a == 1 && b == 0);
    __cxa_finalize(&b);
    assert(b == 1);
}

int live;
struct alignas(128) Block
{
    int id = ++live;
    ~Block()
    {
        assert(id == live);
        --live;
    }
};

void stop_retrying()
{
    assert(std::set_new_handler(nullptr) == stop_retrying);
}

void test_allocations()
{
    // The unwinder's one-off allocations are already in the baseline.
    KlibHeapStats before = klib_heap_stats();
    assert(before.free_bytes != 0);

    int *scalar = new int(23);
    assert(*scalar == 23 && klib_malloc_capacity(scalar) >= sizeof(*scalar));
    delete scalar;

    int *array = new (std::nothrow) int[3]{1, 2, 3};
    assert(array && array[2] == 3);
    delete[] array;

    Block *one = new (std::nothrow) Block;
    // Read actual addresses even when the optimiser assumes new is aligned.
    volatile uintptr_t address = reinterpret_cast<uintptr_t>(one);
    assert(one && address % alignof(Block) == 0);
    Block *many = new Block[3];
    address = reinterpret_cast<uintptr_t>(many);
    assert(address % alignof(Block) == 0);
    assert(live == 4);
    delete[] many;
    delete one;
    assert(live == 0);

    void *a = ::operator new(0);
    void *b = ::operator new(0);
    assert(a && b && a != b);
    ::operator delete(a);
    ::operator delete(b, size_t{0});
    ::operator delete(nullptr, std::align_val_t{128});

    volatile size_t impossible = SIZE_MAX;
    assert(std::set_new_handler(stop_retrying) == nullptr);
    assert(::operator new(impossible, std::nothrow) == nullptr);
    assert(std::get_new_handler() == nullptr);
    assert(::operator new[](impossible, std::align_val_t{128}, std::nothrow) == nullptr);

    KlibHeapStats after = klib_heap_stats();
    assert(before.free_bytes == after.free_bytes && before.largest_free == after.largest_free);
}
}

extern "C" int main(const char *args)
{
    assert(phase == 4);
    if (strcmp(args, "halt") == 0)
    {
        putstr("AM immediate halt\n");
        halt(0);
    }

    if (strcmp(args, "recursive") == 0)
    {
        uint64_t guard = 0;
        assert(__cxa_guard_acquire(&guard) == 1);
        __cxa_guard_acquire(&guard);
        panic("recursive guard acquisition returned");
    }

    if (strcmp(args, "uncaught") == 0)
    {
        throw Retry{};
    }

    test_guards();
    test_finalize();
    test_allocations();
    test_exceptions();

    if (strcmp(args, "oom") == 0)
    {
        test_bad_alloc();
        return 0;
    }

    if (strcmp(args, "exit") == 0)
    {
        exit(0);
    }

    assert(strcmp(args, "return") == 0);
    return 0;
}
