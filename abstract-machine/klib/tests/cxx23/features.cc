#include <atomic>
#include <bit>
#include <cstdint>
#include <expected>
#include <mdspan>
#include <ranges>
#include <klib.h>

namespace
{
struct Index
{
    unsigned value;

    constexpr unsigned offset(this Index self)
    {
        if consteval
        {
            return self.value;
        }
        else
        {
            return self.value + 1;
        }
    }
};

static_assert(__cplusplus >= 202302L && __STDC_HOSTED__ == 0);
static_assert(Index{1}.offset() == 1);
static_assert(std::byteswap(std::uint32_t{0x12345678}) == 0x78563412);

// Exercise the ISA's native widths without a hosted runtime or libatomic.
template <class T>
void check_atomic()
{
    std::atomic<T> value{7};
    assert(value.fetch_add(3) == 7);
    T expected = 9;
    assert(!value.compare_exchange_strong(expected, 0) && expected == 10);
    assert(value.compare_exchange_strong(expected, 23) && value.load() == 23);
}
}

void test_cxx23_features()
{
    int values[] = {1, 2, 3, 4};
    int increments[] = {10, 20};
    for (auto [value, increment] : std::views::zip(values, increments))
    {
        value += increment;
    }

    std::mdspan matrix(values, 2, 2);
    assert((matrix[0, 0] == 11 && matrix[0, 1] == 22 && matrix[1, 0] == 3));
    std::expected<int, int> result = matrix[0, Index{0}.offset()];
    assert(result.transform([](int value) { return value + 1; }) == 23);

    check_atomic<std::uint8_t>();
    check_atomic<std::uint16_t>();
    check_atomic<std::uint32_t>();
#if __riscv_xlen == 64
    check_atomic<std::uint64_t>();
#endif
    putstr("AM C++23 features PASS\n");
}
