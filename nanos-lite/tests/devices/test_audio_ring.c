#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Drive the real producer and callback synchronously. This makes it possible
 * to place a host callback exactly between two page fragments, without a
 * scheduler, sound card or wall-clock assumption. */
#define __COMMON_H__
#define __DEBUG_H__
#define __DEVICE_MAP_H__
#define __ISA_H__
#define __MEMORY_PADDR_H__
#define __UTILS_H__
#define CONFIG_SB_SIZE 16u
#define CONFIG_MBASE 0u
#define CONFIG_MSIZE 8192u
#define Assert(condition, ...) assert(condition)
#define Log(...)
#define new_space(size) calloc(1, size)
#define add_mmio_map(name, addr, space, bytes, handler) ((void)handler)
#define get_time() 0

typedef uint32_t vaddr_t;
typedef uint32_t paddr_t;

enum
{
    MMU_DIRECT,
    MMU_TRANSLATE,
    MEM_RET_OK
};

static uint8_t memory[CONFIG_MSIZE];

#define isa_mmu_check(addr, len, type) MMU_DIRECT
#define isa_mmu_translate(addr, len, type) (addr)
#define in_pmem(addr) ((addr) < CONFIG_MSIZE)
#define guest_to_host(addr) (memory + (addr))

#include "../../../nemu/src/device/audio.c"

static void check_count(uint32_t expected)
{
    audio_io_handler(reg_count * sizeof(uint32_t), sizeof(uint32_t), false);
    assert(audio_base[reg_count] == expected);
}

int main(void)
{
    uint8_t ring[CONFIG_SB_SIZE] = {0};
    uint32_t registers[nr_reg] = {0};
    Uint8 stream[CONFIG_SB_SIZE];

    audio_base = registers;
    sbuf = ring;
    spec.channels = 2;
    reset_audio_stream();

    const uint32_t start = AUDIO_PAGE_SIZE - 1;
    for (unsigned i = 0; i < 2 * CONFIG_SB_SIZE; i++)
    {
        memory[start + i] = i + 1;
    }

    /* Pending writes to reg_count belong to the guest until its MMIO
     * handler runs. The callback must not replace the pending delta. */
    append_audio_bytes(start, 1);
    audio_base[reg_count] = 3;
    sdlAudioCallback(NULL, stream, 4);
    assert(audio_base[reg_count] == 3);
    assert(memcmp(stream, (Uint8[4]){0}, 4) == 0);
    assert(stats.unprimed == 1 && !audio_primed);
    check_count(1);

    append_audio_bytes(start + 1, 3);
    sdlAudioCallback(NULL, stream, 8);
    assert(memcmp(stream, memory + start, 4) == 0);
    assert(memcmp(stream + 4, (Uint8[4]){0}, 4) == 0);
    assert(audio_primed && stats.played_bytes == 4);
    check_count(0);

    /* A full ring starting at a nonzero index wraps on both sides. */
    append_audio_bytes(start, CONFIG_SB_SIZE);
    sdlAudioCallback(NULL, stream, sizeof(stream));
    assert(memcmp(stream, memory + start, sizeof(stream)) == 0);
    check_count(0);

    append_audio_bytes(start, 7);
    sdlAudioCallback(NULL, stream, 8);
    assert(memcmp(stream, memory + start, 4) == 0);
    assert(memcmp(stream + 4, (Uint8[4]){0}, 4) == 0);
    check_count(3);

    /* Focus switches must discard even an incomplete frame. */
    reset_audio_stream();
    assert(!audio_primed && sbufReadIndex == 0);
    spec.channels = 1;
    append_audio_bytes(start + 8, 3);
    sdlAudioCallback(NULL, stream, 4);
    assert(memcmp(stream, (Uint8[4]){9, 10, 0, 0}, 4) == 0);
    check_count(1);

    /* No further append will trigger a periodic report. The last partial
     * interval must still be consumed exactly once when the guest quits. */
    audio_stats_enabled = true;
    assert(stats.callbacks && stats.underrun_callbacks);
    audio_shutdown();
    assert(!stats.callbacks && !stats.underrun_callbacks);

    puts("PASS audio ring, partial frames, wrap and focus reset");
    return 0;
}
