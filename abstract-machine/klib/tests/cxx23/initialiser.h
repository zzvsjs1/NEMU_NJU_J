#pragma once

// Catch through a polymorphic base so the handler can inspect the dynamic
// type and check both successful and failed casts across translation units.
struct Failure
{
    virtual ~Failure() = default;
};

struct Retry final : Failure {}; // Thrown by the first initialisation attempt.
struct Other final : Failure {}; // Sibling type used to exercise failed casts.

/**
 * @brief Exercise exception cleanup and retry of a function-local static.
 * @param[in,out] attempts Count of calls, incremented before deciding whether to throw.
 * @param[in,out] cleanups Number of cleanups performed during stack unwinding.
 * @throws Retry On the first attempt, after installing the cleanup object.
 * @return The value 23 on subsequent attempts.
 */
int initialise(int &attempts, int &cleanups);
