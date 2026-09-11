#include <assert.h>
#include <stdio.h>

#if defined(__riscv) && defined(__linux__)
#error RISC-V guests must use the non-Linux toolchain
#endif

extern "C" int gnu17_check(void);

static int live_objects;

class LifetimeProbe
{
public:
    LifetimeProbe()
    {
        ++live_objects;
    }

    ~LifetimeProbe()
    {
        --live_objects;
    }
};

static LifetimeProbe global_probe;

constexpr int evaluate(int value)
{
    /* C++23 selects a different path during constant evaluation. Both paths
     * must work, so accepting the source alone does not establish success. */
    if consteval
    {
        return value * 2;
    }
    else
    {
        return value + 3;
    }
}

struct Grid
{
    /* A multi-argument subscript also requires the C++23 language mode. */
    int operator[](int row, int column) const
    {
        return row * 4 + column;
    }
};

static_assert(evaluate(6) == 12);

int main()
{
    assert(live_objects == 1);

    {
        LifetimeProbe local_probe;
        assert(live_objects == 2);
    }

    assert(live_objects == 1);
    assert(gnu17_check());

    volatile int input = 6;
    assert(evaluate(input) == 9);

    Grid grid;
    assert((grid[2, 3] == 11));

    puts("TOOLCHAIN_TEST: PASS");
    return 0;
}
