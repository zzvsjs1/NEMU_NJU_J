#pragma once
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static void save_wav(const char *name)
{
    static const uint8_t wav[] = {
        'R', 'I', 'F', 'F', 40, 0, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0, 0x44, 0xac, 0, 0,
        0x88, 0x58, 1, 0, 2, 0, 16, 0, 'd', 'a', 't', 'a', 4, 0, 0, 0, 0, 0, 1, 0
    };
    FILE *file = fopen(name, "wb");
    assert(file && fwrite(wav, 1, sizeof(wav), file) == sizeof(wav) && !fclose(file));
}
