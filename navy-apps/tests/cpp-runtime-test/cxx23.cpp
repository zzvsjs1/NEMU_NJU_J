#include <bit>
#include <cassert>
#include <cstdint>
#include <expected>
#include <flat_map>
#include <functional>
#include <generator>
#include <mdspan>
#include <memory>
#include <ostream>
#include <print>
#include <ranges>
#include <spanstream>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
struct Number
{
    int value;

    constexpr int read(this Number self)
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

static_assert(__cplusplus >= 202302L);
static_assert(Number{22}.read() == 22);
static_assert(std::byteswap(std::uint32_t{0x12345678}) == 0x78563412);

void check_values()
{
    assert(Number{22}.read() == 23);
    std::expected<int, int> value = 21;
    auto twice = [](int n) { return 2 * n; };
    assert(value.transform(twice) == 42);
    value = std::unexpected(7);
    assert(value.transform(twice) == std::unexpected(7));

    std::move_only_function<int()> read = [p = std::make_unique<int>(23)] { return *p; };
    auto moved = std::move(read);
    assert(moved() == 23);

    int data[] = {1, 2, 3, 4, 5, 6};
    std::mdspan matrix(data, 2, 3);
    matrix[1, 0] = 42;
    assert((matrix[0, 2] == 3 && data[3] == 42));
}

std::generator<int> numbers()
{
    co_yield 11;
    co_yield 22;
    co_yield 33;
}

void check_ranges()
{
    auto values = std::ranges::to<std::vector<int>>(numbers());
    assert((values == std::vector<int>{11, 22, 33}));

    // Zip must stop at the shorter range. Sorting the keys must preserve their associated values.
    int keys[] = {2, 1};
    std::flat_map<int, int> table;
    for (auto [key, value] : std::views::zip(keys, values))
    {
        table.emplace(key, value);
    }

    assert(table.size() == 2 && (*table.begin()).first == 1);
    assert(table.at(1) == 22 && table.at(2) == 11);
}
}

void check_cxx23()
{
    check_values();
    check_ranges();

    char buffer[32];
    std::ospanstream output(buffer);
    output << "Navy ";
    std::println(output, "C++{}", 23);
    assert(output.good() && std::string_view(buffer, output.span().size()) == "Navy C++23\n");
    std::println("CPP_CXX{}: PASS", 23);
}
