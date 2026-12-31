#pragma once

struct Failure
{
    virtual ~Failure() = default;
};

struct Retry final : Failure {};
struct Other final : Failure {};

int initialise(int &attempts, int &cleanups);
