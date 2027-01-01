#include <array>
#include <atomic>
#include <barrier>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <future>
#include <latch>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <semaphore>
#include <shared_mutex>
#include <stop_token>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

using namespace std::chrono_literals;

#define CHECK(test) \
    do \
    { \
        if (!(test)) \
        { \
            std::fprintf(stderr, "CPP-THREAD-TEST FAIL line %d %s\n", __LINE__, #test); \
            std::_Exit(1); \
        } \
    } while (0)

static std::atomic<unsigned> initialisations;
static std::atomic<unsigned> destructors;
// Keep the lock-free counter at word width on RV32, RV32E and RV64.
static std::atomic<std::uint32_t> total;
static std::mutex mutex;
static std::condition_variable condition;
static unsigned waiting;
static bool start;

// All three fields share an LR/SC word. Updating one byte or the halfword
// must preserve the neighbours even when the other thread is preempted.
struct alignas(4) PackedCounters
{
    std::atomic<unsigned char> bytes[2];
    std::atomic<unsigned short> half;
};

static_assert(sizeof(PackedCounters) == 4);
static PackedCounters packed;

struct Local
{
    unsigned value = 23;

    ~Local()
    {
        CHECK(value == 1 || value == 2);
        ++destructors;
    }
};

static thread_local Local local;

static int shared_value()
{
    static const int value = []
    {
        ++initialisations;
        std::this_thread::yield();
        return 42;
    }();
    return value;
}

/**
 * @brief Suspend inside an exception handler, then exercise atomic updates with a sibling.
 * @param id One-based worker number, also used to select the private byte counter.
 * @param[out] result Receives the value rethrown after the condition variable wakes this worker.
 */
static void worker(unsigned id, std::unique_ptr<unsigned> &result)
{
    CHECK(local.value == 23);
    local.value = id;

    try
    {
        throw id;
    }
    catch (unsigned value)
    {
        CHECK(value == id);

        // Both threads must retain their own caught exception whilst blocked
        // in libstdc++. A process-wide exception stack breaks the rethrow.
        std::unique_lock lock(mutex);
        ++waiting;
        condition.notify_all();
        condition.wait(lock, [] { return start; });
        lock.unlock();
        CHECK(shared_value() == 42);

        try
        {
            throw;
        }
        catch (unsigned original)
        {
            CHECK(original == id && local.value == id);
            result = std::make_unique<unsigned>(original);
        }
    }

    for (unsigned i = 0; i < 10000; ++i)
    {
        total.fetch_add(1, std::memory_order_relaxed);
    }

    // Each byte wraps once to 1. The shared halfword must preserve all 514 increments.
    for (unsigned i = 0; i < 257; ++i)
    {
        packed.bytes[id - 1].fetch_add(1, std::memory_order_relaxed);
        packed.half.fetch_add(1, std::memory_order_relaxed);
    }
}

/** @brief Check thread-local exception state, one-time initialisation and atomic totals after both joins. */
static void test_workers()
{
    static_assert(decltype(total)::is_always_lock_free);
    CHECK(std::thread::hardware_concurrency() == 1);
    std::unique_ptr<unsigned> first, second;
    std::thread one(worker, 1, std::ref(first));
    std::thread two(worker, 2, std::ref(second));
    CHECK(one.get_id() != two.get_id() && one.get_id() != std::this_thread::get_id());

    {
        std::unique_lock lock(mutex);
        condition.wait(lock, [] { return waiting == 2; });
        CHECK(!std::current_exception());
        start = true;
    }

    condition.notify_all();
    one.join();
    two.join();

    CHECK(first && *first == 1 && second && *second == 2);
    first.reset();
    second.reset();
    CHECK(destructors == 2 && initialisations == 1 && total == 20000);
    CHECK(packed.bytes[0] == 1 && packed.bytes[1] == 1 && packed.half == 514);

#if __riscv_xlen == 64
    // Carry into the upper half, then reject a comparison that only matches the low word.
    std::atomic<std::uint64_t> wide{0xffff'ffffULL};
    static_assert(decltype(wide)::is_always_lock_free);
    CHECK(wide.fetch_add(2) == 0xffff'ffffULL);
    std::uint64_t expected = 1;
    CHECK(!wide.compare_exchange_strong(expected, 0) && expected == 0x1'0000'0001ULL);
    CHECK(wide.compare_exchange_strong(expected, 0x2'0000'0001ULL));
    CHECK(wide.load() == 0x2'0000'0001ULL);
#endif

    std::puts("CPP-THREAD-TEST atomics TLS exceptions guards PASS");
}

static void test_cooperative_stop()
{
    struct Guard
    {
        bool &destroyed;
        ~Guard() { destroyed = true; }
    };

    std::latch ready(1);
    std::binary_semaphore wake(0);
    bool destroyed = false;
    {
        std::jthread worker(
            [&](std::stop_token token)
            {
                Guard guard{destroyed};
                CHECK(token.stop_possible() && !token.stop_requested());
                std::stop_callback on_stop(token, [&] { wake.release(); });
                ready.count_down();
                wake.acquire();
                CHECK(token.stop_requested());
            });

        ready.wait();
        CHECK(worker.request_stop());
        CHECK(!worker.request_stop());
    }

    // The worker returns normally and the jthread destructor joins it.
    CHECK(destroyed);
}

static void test_async_publication()
{
    std::barrier phase(2);
    std::atomic<unsigned> ready{0};
    unsigned input = 0;
    std::future<unsigned> result = std::async(
        std::launch::async,
        [&]
        {
            phase.arrive_and_wait();
            const unsigned first = input;
            phase.arrive_and_wait();
            ready.wait(0, std::memory_order_acquire);
            return first + input;
        });

    // The second phase protects the worker's first read. Release/acquire
    // publishes the second input even when notify_one precedes wait.
    input = 19;
    phase.arrive_and_wait();
    phase.arrive_and_wait();
    input = 23;
    ready.store(1, std::memory_order_release);
    ready.notify_one();
    CHECK(result.get() == 42);
}

// libstdc++ implements these specialisations with internal synchronisation.
// They must work even when the target cannot atomically copy two raw pointers.
static void test_atomic_ownership()
{
    std::atomic<std::shared_ptr<int>> owner;
    std::atomic<std::weak_ptr<int>> observer;
    std::thread producer([&] {
        auto value = std::make_shared<int>(23);
        observer.store(value);
        owner.store(std::move(value));
    });
    producer.join();

    // A failed comparison gives the caller a strong reference. A successful
    // retry removes the published owner but must leave that reference alive.
    std::shared_ptr<int> expected;
    CHECK(!owner.compare_exchange_strong(expected, {}));
    CHECK(expected && *expected == 23 && observer.load().lock() == expected);
    CHECK(owner.compare_exchange_strong(expected, {}));
    CHECK(!owner.load() && !observer.load().expired());
    expected.reset();
    CHECK(observer.load().expired());
}

static void test_independent_locks()
{
    constexpr unsigned worker_count = 4;
    constexpr unsigned per_worker = 96;
    std::array<std::thread, worker_count> workers;
    std::array<std::mutex, worker_count * per_worker> exclusive;
    std::array<std::shared_mutex, worker_count * per_worker> shared;
    unsigned ready = 0;
    bool release = false;

    for (unsigned i = 0; i < worker_count; ++i)
    {
        workers[i] = std::thread(
            [&, i]
            {
                for (unsigned j = i; j < exclusive.size(); j += worker_count)
                {
                    exclusive[j].lock();
                    shared[j].lock_shared();
                }

                {
                    std::unique_lock lock(mutex);
                    ++ready;
                    condition.notify_all();
                    condition.wait(lock, [&] { return release; });
                }

                for (unsigned j = i; j < exclusive.size(); j += worker_count)
                {
                    shared[j].unlock_shared();
                    exclusive[j].unlock();
                }
            });
    }

    {
        std::unique_lock lock(mutex);
        condition.wait(lock, [&] { return ready == worker_count; });
        for (unsigned j = 0; j < exclusive.size(); ++j)
        {
            CHECK(!exclusive[j].try_lock() && !shared[j].try_lock());
        }

        release = true;
    }

    condition.notify_all();
    for (auto &thread : workers)
    {
        thread.join();
    }
}

static void test_once_contention()
{
    std::once_flag once;
    std::array<std::thread, 4> workers;
    unsigned arrived = 0;
    std::atomic<unsigned> attempts = 0, exceptions = 0;
    unsigned published = 0;
    auto initialise = [&]
    {
        if (++attempts == 1)
        {
            // Let the other threads contend for this flag before unwinding.
            // One contender must retry while the others wait for publication.
            std::unique_lock lock(mutex);
            condition.wait(lock, [&] { return arrived == workers.size(); });
            throw 7;
        }

        published = 42;
    };

    for (auto &thread : workers)
    {
        thread = std::thread(
            [&]
            {
                {
                    std::lock_guard lock(mutex);
                    ++arrived;
                    condition.notify_all();
                }

                try
                {
                    std::call_once(once, initialise);
                }
                catch (int error)
                {
                    CHECK(error == 7);
                    ++exceptions;
                    std::call_once(once, initialise);
                }

                CHECK(published == 42);
            });
    }

    for (auto &thread : workers)
    {
        thread.join();
    }

    CHECK(attempts == 2 && exceptions == 1);
}

static void test_exit_notification()
{
    struct Completion
    {
        std::atomic<unsigned> &state;

        ~Completion()
        {
            state.store(2);
        }
    };

    std::atomic<unsigned> state = 0;
    std::unique_lock lock(mutex);
    std::thread worker(
        [&]
        {
            std::unique_lock held(mutex);
            thread_local Completion completion{state};
            completion.state.store(1);
            std::notify_all_at_thread_exit(condition, std::move(held));
        });

    // The waiter must not observe the intermediate value before the TLS
    // destructor runs, even if the implementation uses a thread key.
    condition.wait(lock, [&] { return state.load() != 0; });
    CHECK(state.load() == 2);
    lock.unlock();
    worker.join();
}

static void test_synchronisation()
{
    std::unique_lock lock(mutex);
    CHECK(!condition.wait_for(lock, 1ms, [] { return false; }));
    CHECK(lock.owns_lock());
    lock.unlock();

    // libstdc++ can leave a statically initialised native mutex with a
    // trivial destructor. An idle mutex must release any external storage.
    for (unsigned i = 0; i < 1200; ++i)
    {
        std::mutex temporary;
        std::shared_mutex shared;
        std::lock_guard held(temporary);
        std::shared_lock reader(shared);
    }

    std::once_flag once;
    unsigned calls = 0;
    try
    {
        std::call_once(once,
                       [&]
                       {
                           ++calls;
                           throw 7;
                       });
        CHECK(false);
    }
    catch (int error)
    {
        CHECK(error == 7);
    }

    std::call_once(once, [&] { ++calls; });
    std::call_once(once, [&] { ++calls; });
    CHECK(calls == 2);

    test_independent_locks();
    test_once_contention();
    test_exit_notification();
    std::puts("CPP-THREAD-TEST timed waits mutex lifetime once PASS");
}

static unsigned exit_order;

struct ExitLocal
{
    unsigned digit;

    ~ExitLocal()
    {
        exit_order = exit_order * 10 + digit;
    }
};

static void prepare_exit()
{
    thread_local ExitLocal first{1};
    thread_local ExitLocal second{2};
    CHECK(first.digit == 1 && second.digit == 2);
}

static void check_order()
{
    CHECK(exit_order == 21);
}

struct ExitRequest
{
    pthread_key_t key;
    bool cancel;
};

static void *exit_worker(void *arg)
{
    auto &request = *static_cast<ExitRequest *>(arg);
    prepare_exit();
    CHECK(pthread_setspecific(request.key, &exit_order) == 0);
    auto cleanup = [](void *) { exit_order = exit_order * 10 + 3; };
    pthread_cleanup_push(cleanup, nullptr);
    if (request.cancel)
    {
        CHECK(pthread_cancel(pthread_self()) == 0);
        pthread_testcancel();
        CHECK(false);
    }

    pthread_exit(&exit_order);
    pthread_cleanup_pop(0);
    return nullptr;
}

static void test_implicit_flush()
{
    int channel[2];
    CHECK(pipe(channel) == 0);
    FILE *reader = fdopen(channel[0], "r");
    FILE *writer = fdopen(channel[1], "w");
    CHECK(reader && writer);
    CHECK(std::setvbuf(reader, nullptr, _IONBF, 0) == 0 && std::setvbuf(writer, nullptr, _IOLBF, 128) == 0);

    // The C++ sysroot walks a different stream table on input refill.
    // Only an available line-buffered writer should be flushed.
    CHECK(std::fputc('X', writer) == 'X' && std::fgetc(reader) == 'X');
    CHECK(std::fputs("Y\n", writer) >= 0);
    flockfile(writer);
    std::thread worker([reader] { CHECK(std::fgetc(reader) == 'Y'); });
    worker.join();
    funlockfile(writer);

    // Newlib holds the stream table throughout fclose. Its close callback
    // lets us exercise a fresh reader while the table is unavailable.
    auto read_eof = [](void *, char *, int) { return 0; };
    auto close_reader = [](void *cookie)
    {
        std::thread fresh([cookie] { CHECK(std::fgetc(static_cast<FILE *>(cookie)) == '\n'); });
        fresh.join();
        return 0;
    };
    FILE *closing = funopen(reader, read_eof, nullptr, nullptr, close_reader);
    CHECK(closing && std::fclose(closing) == 0);
    CHECK(std::fclose(reader) == 0 && std::fclose(writer) == 0);
}

static void test_exit_paths()
{
    auto key_destructor = [](void *value)
    {
        CHECK(value == &exit_order);
        exit_order = exit_order * 10 + 4;
    };
    ExitRequest request{};
    CHECK(pthread_key_create(&request.key, key_destructor) == 0);
    for (bool cancel : {false, true})
    {
        request.cancel = cancel;
        pthread_t worker;
        CHECK(pthread_create(&worker, nullptr, exit_worker, &request) == 0);
        void *result = nullptr;
        CHECK(pthread_join(worker, &result) == 0);
        CHECK(result == (cancel ? PTHREAD_CANCELED : &exit_order));
        // Cleanup handler (3), reverse TLS destruction (2,1), then the key destructor (4).
        CHECK(exit_order == 3214);
        exit_order = 0;
    }

    CHECK(pthread_key_delete(request.key) == 0);

    // Direct std::exit bypasses return from main. Isolate that path in a
    // child and check its status without ending the remaining tests.
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0)
    {
        prepare_exit();
        CHECK(std::atexit(check_order) == 0);

        // Newlib 4.6 uses a separate global stdio exit hook.
        // Its stream walk must also skip an indefinitely blocked reader.
        int input[2];
        CHECK(pipe(input) == 0);
        FILE *stream = fdopen(input[0], "r");
        CHECK(stream);
        std::thread reader(
            [stream]
            {
                CHECK(pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, nullptr) == 0);
                std::fgetc(stream);
                CHECK(false);
            });
        while (ftrylockfile(stream) == 0)
        {
            funlockfile(stream);
            std::this_thread::yield();
        }

        // An explicit all-output flush must also leave the busy reader
        // alone, while reporting a failed write through this thread's errno.
        int output[2];
        CHECK(pipe(output) == 0);
        FILE *writer = fdopen(output[1], "w");
        char buffer[128];
        CHECK(writer && std::setvbuf(writer, buffer, _IOFBF, sizeof(buffer)) == 0);
        CHECK(std::fputc('X', writer) == 'X' && close(output[0]) == 0);
        errno = 0;
        CHECK(std::fflush(nullptr) == EOF && errno == EPIPE);
        CHECK(std::fclose(writer) == 0);

        std::exit(37);
    }

    int status;
    CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 37);
    std::puts("CPP-THREAD-TEST pthread exit cancellation cleanup TLS keys PASS");
}

static void check_exit()
{
    check_order();
    std::puts("CPP-THREAD-TEST PASS");
}

int main()
{
    test_implicit_flush();
    test_exit_paths();
    test_workers();

    test_cooperative_stop();
    test_async_publication();
    test_atomic_ownership();
    std::puts("CPP-THREAD-TEST stop barrier atomic wait future PASS");

    test_synchronisation();

    // Thread-local objects must be destroyed before process callbacks,
    // including a callback registered after the objects were constructed.
    prepare_exit();
    CHECK(std::atexit(check_exit) == 0);
}
