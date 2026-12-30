/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright © 2020 Keith Packard
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above
 *    copyright notice, this list of conditions and the following
 *    disclaimer in the documentation and/or other materials provided
 *    with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived
 *    from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 * COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT,
 * INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
 * STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED
 * OF THE POSSIBILITY OF SUCH DAMAGE.
 */

// Adapted from Picolibc 1.8.10, test/malloc.c and test/malloc_stress.c.
// See ../../README.md for the pinned sources and AM-specific changes.
#include "trap.h"

enum
{
    BLOCK_COUNT = 128,
    MAX_SIZE = 1024,
    HEAP_SIZE = 512 * 1024
};

typedef struct
{
    uint8_t *data;
    size_t size;
    uint8_t pattern;
} Allocation;

static Allocation blocks[BLOCK_COUNT];
static unsigned order[BLOCK_COUNT];

static void shuffle_order(void)
{
    for (unsigned i = 0; i < BLOCK_COUNT; i++)
    {
        order[i] = i;
    }

    for (unsigned i = 0; i < BLOCK_COUNT - 1; i++)
    {
        unsigned j = i + 1 + rand() % (BLOCK_COUNT - i - 1);
        unsigned tmp = order[i];
        order[i] = order[j];
        order[j] = tmp;
    }
}

static void verify(const Allocation *block)
{
    for (size_t i = 0; i < block->size; i++)
    {
        panic_on(block->data[i] != block->pattern, "Picolibc payload mismatch");
    }
}

static void resize(Allocation *block, size_t size)
{
    uint8_t *data = realloc(block->data, size);
    check(data != NULL && (uintptr_t)data % 16 == 0);

    // Verify the preserved prefix before writing a new pattern. This also
    // checks moved blocks and the retained part of a shrinking allocation.
    block->data = data;
    if (block->size > size)
    {
        block->size = size;
    }

    verify(block);
    block->size = size;
    // Keep old and new fill values distinct across all 128 live blocks.
    block->pattern ^= 0x80;
    memset(data, block->pattern, size);
}

static void check_limits(void)
{
    check(malloc(PTRDIFF_MAX) == NULL);
    check(malloc((size_t)PTRDIFF_MAX + 1) == NULL);
    check(calloc(1, SIZE_MAX) == NULL);
    for (unsigned shift = 0; shift < 4; shift++)
    {
        size_t n = SIZE_MAX >> shift;
        check(calloc(n, n) == NULL);
    }

    for (int i = -1; i >= -128; i--)
    {
        check(malloc((size_t)i) == NULL);
    }
}

static void check_growth(void)
{
    Allocation growing = {0};
    for (unsigned i = 0; i < BLOCK_COUNT; i++)
    {
        resize(&growing, growing.size + 1 + rand() % MAX_SIZE);
    }

    verify(&growing);
    free(growing.data);
}

static void check_shuffled_blocks(void)
{
    for (unsigned i = 0; i < BLOCK_COUNT; i++)
    {
        size_t size = 1 + rand() % MAX_SIZE;
        uint8_t *data = malloc(size);
        check(data != NULL && (uintptr_t)data % 16 == 0);
        blocks[i] = (Allocation){data, size, (uint8_t)i};
        memset(data, blocks[i].pattern, size);
    }

    shuffle_order();
    for (unsigned i = 0; i < BLOCK_COUNT; i++)
    {
        Allocation *block = &blocks[order[i]];
        verify(block);
        resize(block, 1 + rand() % MAX_SIZE);
    }

    shuffle_order();
    for (unsigned i = 0; i < BLOCK_COUNT; i++)
    {
        Allocation *block = &blocks[order[i]];
        verify(block);
        free(block->data);
    }
}

int main(void)
{
#ifndef __ISA_NATIVE__
    // This guest owns the heap from startup. A fixed limit lets us test
    // recovery after each round without depending on mallinfo().
    check((uintptr_t)heap.end - (uintptr_t)heap.start >= HEAP_SIZE);
    heap.end = (uint8_t *)heap.start + HEAP_SIZE;
#endif

    srand(1);
    check_limits();
    check_growth();
    for (int round = 0; round < 10; round++)
    {
        check_shuffled_blocks();
#ifndef __ISA_NATIVE__
        // Allow room for the header and alignment at both heap boundaries.
        void *whole = malloc(HEAP_SIZE - 64);
        check(whole != NULL);
        free(whole);
#endif
    }

    return 0;
}
