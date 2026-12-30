/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2018-2020 Microsoft Research, Daan Leijen
 *
 * MIT License
 *
 * Copyright (c) 2018-2025 Microsoft Corporation, Daan Leijen
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

// Single-threaded port of mimalloc v2.2.4, test/test-stress.c.
// See ../../README.md for source and licence details.
#include "trap.h"

enum
{
    SHORT_COUNT = 256,
    RETAIN_COUNT = SHORT_COUNT / 2,
    GROW_STEP = 32,
    TRANSFERS = 32,
    ROUNDS = 4
};

typedef struct
{
    uintptr_t *words;
    size_t count;
} Object;

// Some objects outlive a round, just as objects in the upstream transfer
// buffer outlive their allocating thread. There is no concurrent access.
static Object transfer[TRANSFERS];
static const uintptr_t cookie = (uintptr_t)UINT64_C(0xbf58476d1ce4e5b9);

static bool chance(unsigned percent)
{
    return (unsigned)rand() % 100 < percent;
}

static Object alloc_items(unsigned size_classes)
{
    size_t count = (size_t)1 << ((unsigned)rand() % size_classes);
    if (chance(1))
    {
        count *= 100;
    }

    uintptr_t *words = calloc(count, sizeof(*words));
    check(words != NULL && (uintptr_t)words % 16 == 0);
    for (size_t i = 0; i < count; i++)
    {
        panic_on(words[i] != 0, "mimalloc stress: calloc returned dirty memory");
        words[i] = (count - i) ^ cookie;
    }

    return (Object){words, count};
}

static void free_items(Object *object)
{
    // Keep the length outside the payload so corrupting the first word
    // cannot turn verification into an out-of-bounds read.
    for (size_t i = 0; i < object->count; i++)
    {
        panic_on((object->words[i] ^ cookie) != object->count - i, "mimalloc stress: payload mismatch");
    }

    free(object->words);
    *object = (Object){0};
}

static void stress_round(void)
{
    Object *data = NULL;
    Object *retained = calloc(RETAIN_COUNT, sizeof(*retained));
    check(retained != NULL);
    size_t used = 0;
    size_t kept = 0;

    while (used < SHORT_COUNT || kept < RETAIN_COUNT)
    {
        if (kept == RETAIN_COUNT || (used < SHORT_COUNT && chance(50)))
        {
            // Grow in small batches to exercise realloc while other objects
            // remain live. Earlier entries must still point to their payloads.
            if (used % GROW_STEP == 0)
            {
                data = realloc(data, (used + GROW_STEP) * sizeof(*data));
                check(data != NULL);
            }

            data[used++] = alloc_items(5);
        }
        else
        {
            retained[kept++] = alloc_items(7);
        }

        if (used && chance(66))
        {
            free_items(&data[rand() % used]);
        }

        if (used && chance(25))
        {
            size_t local = rand() % used;
            size_t shared = rand() % TRANSFERS;
            Object tmp = transfer[shared];
            transfer[shared] = data[local];
            data[local] = tmp;
        }
    }

    for (size_t i = 0; i < kept; i++)
    {
        free_items(&retained[i]);
    }

    for (size_t i = 0; i < used; i++)
    {
        free_items(&data[i]);
    }

    free(retained);
    free(data);
}

int main(void)
{
    srand(43);
    for (int round = 0; round < ROUNDS; round++)
    {
        stress_round();
        for (size_t i = 0; i < TRANSFERS; i++)
        {
            if (round + 1 == ROUNDS || chance(50))
            {
                free_items(&transfer[i]);
            }
        }
    }

    return 0;
}
