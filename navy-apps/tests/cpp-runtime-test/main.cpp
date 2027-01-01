#include <algorithm>
#include <cassert>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <format>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <typeinfo>
#include <vector>

#ifndef __NAVY_CXX_RUNTIME__
#error "This programme requires the optional Navy C++ runtime profile"
#endif

int cleanup_order;
void unwind_across_functions();
void unwind_through_c_library();
void check_cxx23();
void check_termination();

static int owned_objects;
static int exit_callbacks;
static int guard_attempts;
static bool global_destroyed;
static bool main_finished;
static bool early_exception_caught;

__attribute__((constructor(101))) static void early_exception()
{
    // This precedes ordinary global constructors, so late EH registration
    // would break before the normal container/exception tests even start.
    try
    {
        throw 23;
    }
    catch (int value)
    {
        assert(value == 23);
        early_exception_caught = true;
    }
}

struct ExitVerifier
{
    ~ExitVerifier()
    {
        // This object is constructed first and destroyed last. A marker from
        // main alone would miss skipped global destruction or truncated atexit.
        assert(main_finished);
        assert(global_destroyed);
        assert(exit_callbacks == 96);
        assert(owned_objects == 0);
        std::puts("CPP_RUNTIME_TEST: PASS");
    }
};

static ExitVerifier verifier;

struct GlobalObject
{
    std::vector<int> values{8, 3, 5};

    ~GlobalObject()
    {
        assert(values.size() == 3);
        global_destroyed = true;
    }
};

static GlobalObject global_object;

struct Owned
{
    Owned() { ++owned_objects; }
    virtual ~Owned() { --owned_objects; }
};

struct Derived : Owned
{
    int value = 23;
};

struct alignas(256) Aligned
{
    unsigned char data[256];
};

struct RetriedStatic
{
    RetriedStatic()
    {
        if (++guard_attempts == 1)
        {
            throw std::runtime_error("retry local static");
        }
    }
};

static RetriedStatic &local_static()
{
    static RetriedStatic object;
    return object;
}

static void exit_callback()
{
    ++exit_callbacks;
}

static void check_containers()
{
    // Newlib's generic string routines must honour NEMU's alignment traps,
    // including when two otherwise equal strings have different alignments.
    alignas(8) char first[80];
    alignas(8) char second[80];
    std::memset(first, 'x', sizeof(first));
    std::memset(second, 'x', sizeof(second));
    int (*volatile compare)(const void *, const void *, std::size_t) = std::memcmp;

    for (int left = 0; left < 8; ++left)
    {
        for (int right = 0; right < 8; ++right)
        {
            assert(compare(first + left, second + right, 64) == 0);
        }
    }

    assert(global_object.values[0] == 8);
    std::vector<int> values;

    for (int i = 256; i > 0; --i)
    {
        values.push_back(i);
    }

    std::sort(values.begin(), values.end());
    assert(values.size() == 256);
    assert(values.front() == 1 && values.back() == 256);

    std::string text = "Navy";
    text += " C++23";
    assert(text == "Navy C++23");
    assert(text.substr(5) == "C++23");

    {
        auto unique = std::make_unique<Derived>();
        auto shared = std::make_shared<Derived>();
        std::weak_ptr<Derived> weak = shared;

        {
            auto copy = shared;
            assert(copy.use_count() == 2);
            assert(copy->value == 23);
        }

        assert(shared.use_count() == 1);
        shared.reset();
        assert(weak.expired());
        assert(owned_objects == 1);
    }

    assert(owned_objects == 0);
    std::puts("CPP_CONTAINERS: PASS");
}

/** @brief Exercise cross-frame unwinding, RTTI, static initialisation retries and allocation failure. */
static void check_exceptions()
{
    try
    {
        unwind_across_functions();
        assert(false);
    }
    catch (const std::runtime_error &error)
    {
        assert(std::string(error.what()) == "navy unwind");
    }

    assert(cleanup_order == 321);
    cleanup_order = 0;

    try
    {
        unwind_through_c_library();
        assert(false);
    }
    catch (int value)
    {
        assert(value == 23);
    }

    assert(cleanup_order == 4);

    auto object = std::make_unique<Derived>();
    Owned *base = object.get();
    assert(dynamic_cast<Derived *>(base) == object.get());
    assert(typeid(*base) == typeid(Derived));

    try
    {
        local_static();
        assert(false);
    }
    catch (const std::runtime_error &)
    {
    }

    assert(&local_static() == &local_static());
    assert(guard_attempts == 2);

    auto aligned = std::make_unique<Aligned>();
    assert(reinterpret_cast<std::uintptr_t>(aligned.get()) % 256 == 0);

    // A one-GiB request fits size_t on all three ABIs but would consume the
    // entire user address window, including the image and stack. Keep it
    // separate from the allocator overflow case.
    const std::size_t requests[] = {std::numeric_limits<std::size_t>::max(), std::size_t{1} << 30};

    for (std::size_t request : requests)
    {
        // Keep the deliberately impossible size as a runtime input to both overloads.
        volatile std::size_t impossible = request;

        try
        {
            void *memory = ::operator new(impossible);
            ::operator delete(memory);
            assert(false);
        }
        catch (const std::bad_alloc &)
        {
        }

        assert(::operator new(impossible, std::nothrow) == nullptr);
    }

    assert(*std::make_unique<int>(23) == 23);
    std::puts("CPP_EXCEPTIONS: PASS");
}

static void check_services()
{
    char buffer[32];
    auto result = std::to_chars(buffer, buffer + sizeof(buffer), 123456789);
    assert(result.ec == std::errc{});
    assert(std::string(buffer, result.ptr) == "123456789");

    result = std::to_chars(buffer, buffer + sizeof(buffer), 1.25, std::chars_format::fixed, 2);
    assert(result.ec == std::errc{});
    assert(std::string(buffer, result.ptr) == "1.25");
    assert(std::format("{:04d} {:.2f}", 23, 1.25) == "0023 1.25");

    volatile double number = 81.0;
    assert(std::sqrt(number) == 9.0);

    const std::filesystem::path directory = "/cpp-runtime";
    const auto path = directory / "result.txt";
    assert(std::filesystem::create_directory(directory));

    {
        std::ofstream output(path);
        output << "Navy " << 23 << '\n';
        output.close();
        assert(output.good());
    }

    assert(std::filesystem::is_regular_file(path));
    assert(std::filesystem::file_size(path) == 8);
    const auto renamed = directory / "renamed.txt";
    std::filesystem::rename(path, renamed);
    assert(!std::filesystem::exists(path));

    // An unavailable kernel service must become an ordinary error_code,
    // rather than aborting inside a bare-metal syscall placeholder.
    std::error_code error;
    std::filesystem::permissions(renamed, std::filesystem::perms::owner_read, error);
    assert(error == std::errc::function_not_supported);

    {
        std::ifstream input(renamed);
        std::string line;
        std::getline(input, line);
        assert(line == "Navy 23");
    }

    int entries = 0;

    for (const auto &entry : std::filesystem::directory_iterator(directory))
    {
        assert(entry.path().filename() == "renamed.txt");
        ++entries;
    }

    assert(entries == 1);
    assert(std::filesystem::remove(renamed));
    assert(std::filesystem::remove(directory));
    std::cout << "CPP_SERVICES: PASS" << std::endl;
}

int main()
{
    assert(early_exception_caught);
    check_containers();
    check_exceptions();
    check_services();
    check_cxx23();
    check_termination();

    for (int i = 0; i < 96; ++i)
    {
        assert(std::atexit(exit_callback) == 0);
    }

    main_finished = true;
    return 0;
}
