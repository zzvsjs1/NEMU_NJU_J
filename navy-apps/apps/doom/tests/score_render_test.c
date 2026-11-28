/* Native integration check. Pass the retail IWAD and an output path for
 * four seconds of raw signed, little-endian, 44.1 kHz stereo PCM. */
#define _POSIX_C_SOURCE 200809L
#include "../navy_score.h"
#include "../sc55/navy_sc55.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum
{
    RATE = 44100,
    BLOCK = 512,
    TOTAL_FRAMES = 4 * RATE
};

static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static NavyScore *read_level_music(FILE *file)
{
    unsigned char header[12], entry[16];

    if (fseek(file, 0, SEEK_END))
        return NULL;

    long file_size = ftell(file);
    rewind(file);

    if (file_size < 12 || fread(header, 1, sizeof(header), file) != sizeof(header) || memcmp(header, "IWAD", 4))
        return NULL;

    uint32_t count = le32(header + 4), dir = le32(header + 8);
    if ((uint64_t)dir + (uint64_t)count * 16 > (uint64_t)file_size || fseek(file, (long)dir, SEEK_SET))
        return NULL;

    /* Doom resolves duplicate lump names to the last entry in the directory. */
    uint32_t offset = 0, size = 0;

    while (count--)
    {
        if (fread(entry, 1, sizeof(entry), file) != sizeof(entry))
            return NULL;

        if (!memcmp(entry + 8, "D_E1M1\0\0", 8))
        {
            offset = le32(entry);
            size = le32(entry + 4);
        }
    }

    if (!size || size > INT_MAX || (uint64_t)offset + size > (uint64_t)file_size || fseek(file, (long)offset, SEEK_SET))
        return NULL;

    unsigned char *bytes = malloc(size);
    NavyScore *score = NULL;

    if (bytes && fread(bytes, 1, size, file) == size)
        score = navy_score_load(bytes, (int)size);

    free(bytes);

    return score;
}

static double seconds(void)
{
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now))
    {
        perror("clock_gettime");
        exit(EXIT_FAILURE);
    }

    return now.tv_sec + now.tv_nsec * 1e-9;
}

static unsigned events, notes;

static void send_midi(const unsigned char *bytes, int length)
{
    ++events;

    if ((bytes[0] >> 4) == 9 && length == 3 && bytes[2])
        ++notes;

    navy_sc55_midi(bytes, length);
}

static int render_excerpt(NavyScore *score, FILE *out)
{
    int peak = 0, clips = 0, stereo_difference = 0, nonzero = 0;
    double square_sum = 0, render_seconds = 0, worst_block = 0;

    for (int pos = 0; pos < TOTAL_FRAMES; pos += BLOCK)
    {
        short pcm[BLOCK * 2] = {0};
        unsigned char bytes[BLOCK * 4];
        int frames = TOTAL_FRAMES - pos < BLOCK ? TOTAL_FRAMES - pos : BLOCK;

        double begin = seconds();
        int count = navy_score_render(score, RATE, pcm, frames, send_midi, navy_sc55_render);
        double elapsed = seconds() - begin;
        render_seconds += elapsed;

        if (elapsed > worst_block)
            worst_block = elapsed;

        if (count != frames)
        {
            fprintf(stderr, "D_E1M1 ended at frame %d\n", pos + count);
            return 0;
        }

        for (int i = 0; i < count * 2; ++i)
        {
            int sample = pcm[i];
            uint16_t bits = (uint16_t)sample;
            bytes[2 * i] = (unsigned char)bits;
            bytes[2 * i + 1] = (unsigned char)(bits >> 8);

            if (abs(sample) > peak)
                peak = abs(sample);

            square_sum += (double)sample * sample;
            nonzero += sample != 0;
            clips += sample == -32768 || sample == 32767;

            if (i & 1)
                stereo_difference += sample != pcm[i - 1];
        }

        if (fwrite(bytes, 4, (size_t)count, out) != (size_t)count)
        {
            perror("writing PCM");
            return 0;
        }
    }

    printf("frames=%d rate=%d midi_events=%u note_ons=%u nonzero_samples=%d "
           "peak=%d rms=%.3f clipped_samples=%d unequal_stereo_frames=%d\n",
           TOTAL_FRAMES, RATE, events, notes, nonzero, peak, sqrt(square_sum / (TOTAL_FRAMES * 2)), clips, stereo_difference);
    printf("render_seconds=%.6f realtime_factor=%.3f max_block_ms=%.3f block_budget_ms=%.3f\n", render_seconds,
           TOTAL_FRAMES / (RATE * render_seconds), worst_block * 1000, BLOCK * 1000.0 / RATE);

    return notes && peak > 32 && stereo_difference;
}

int main(int argc, char **argv)
{
    if (argc != 3)
    {
        fprintf(stderr, "usage: %s DOOM.WAD output.s16le\n", argv[0]);
        return EXIT_FAILURE;
    }

    FILE *wad = fopen(argv[1], "rb");
    if (!wad)
    {
        perror(argv[1]);
        return EXIT_FAILURE;
    }

    NavyScore *score = read_level_music(wad);
    fclose(wad);

    if (!score)
    {
        fputs("Could not decode D_E1M1 from the supplied IWAD\n", stderr);
        return EXIT_FAILURE;
    }

    double before = seconds();
    if (!navy_sc55_open(RATE))
    {
        fputs("Could not initialise the SC-55 bridge\n", stderr);
        navy_score_free(score);
        return EXIT_FAILURE;
    }

    printf("rom_boot_seconds=%.6f\n", seconds() - before);

    FILE *out = fopen(argv[2], "wb");
    int ok = 0;

    if (out)
    {
        ok = render_excerpt(score, out);

        if (fclose(out))
            ok = 0;
    }
    else
        perror(argv[2]);

    navy_sc55_close();
    navy_score_free(score);

    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
