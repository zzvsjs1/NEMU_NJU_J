#include <amtest.h>

#ifdef __PLATFORM_NEMU
#define NEMU_PLATFORM_CONSTANTS_ONLY
#include <nemu.h>
#undef NEMU_PLATFORM_CONSTANTS_ONLY

// Two DMA blocks of signed 16-bit stereo. The second run divides the same
// note at a different frame so a lost or repeated boundary sample shows up.
static uint8_t whole[2 * NEMU_SYNTH_BLOCK_BYTES], split[sizeof(whole)];

/** @brief Open a fresh SC-55 session at the reference rate and queue one note on port A. */
static void start_note(void)
{
    AM_SYNTH_CTRL_T ctrl = {.model = NEMU_SYNTH_SC55, .sample_rate = 44100};
    ioe_write(AM_SYNTH_CTRL, &ctrl);
    panic_on(!ctrl.ok, "SC-55 test requires prepared synth sources and ROMs");

    const uint8_t note[] = {0x90, 60, 110};
    AM_SYNTH_MIDI_T midi = {.model = NEMU_SYNTH_SC55, .data = note, .bytes = sizeof(note), .port_b = false};
    ioe_write(AM_SYNTH_MIDI, &midi);
    assert(midi.bytes == sizeof(note));
}

/**
 * @brief Require the SC-55 to fill the entire requested PCM span.
 * @param[out] dest Destination for interleaved stereo samples.
 * @param bytes Requested length in whole frames, expressed in bytes.
 */
static void render(uint8_t *dest, size_t bytes)
{
    AM_SYNTH_RENDER_T pcm = {.model = NEMU_SYNTH_SC55, .data = dest, .bytes = bytes};
    ioe_write(AM_SYNTH_RENDER, &pcm);
    assert(pcm.bytes == bytes);
}

/** @brief Release the SC-55 by sending the zero-rate control command. */
static void close_synth(void)
{
    AM_SYNTH_CTRL_T ctrl = {.model = NEMU_SYNTH_SC55, .sample_rate = 0};
    ioe_write(AM_SYNTH_CTRL, &ctrl);
    assert(ctrl.ok);
}

/**
 * @brief Check SC-55 rate validation, input backpressure and reproducible PCM output.
 * @pre The SC-55 sources and ROMs are available to NEMU.
 */
void sc55_test(void)
{
    AM_SYNTH_CTRL_T invalid_rate = {.model = NEMU_SYNTH_SC55, .sample_rate = 1};
    ioe_write(AM_SYNTH_CTRL, &invalid_rate);
    assert(!invalid_rate.ok);

    start_note();
    render(whole, sizeof(whole));
    // Fill the MIDI receiver without advancing the sample clock. A short
    // submission signals saturation. Closing must discard any queued bytes.
    memset(split, 0xf8, sizeof(split)); // MIDI timing clock
    AM_SYNTH_MIDI_T burst = {.model = NEMU_SYNTH_SC55, .data = split, .bytes = sizeof(split), .port_b = false};
    for (int i = 0; i < 32; ++i)
    {
        ioe_write(AM_SYNTH_MIDI, &burst);
        if (burst.bytes < sizeof(split))
            break;
    }
    assert(burst.bytes < sizeof(split));
    close_synth();

    start_note();
    const size_t first_bytes = 801 * NEMU_SYNTH_FRAME_BYTES;
    render(split, first_bytes);
    render(split + first_bytes, sizeof(split) - first_bytes);
    close_synth();

    assert(memcmp(whole, split, sizeof(whole)) == 0);
    // FNV-1a over the reference v1.21 PCM also catches two identical but
    // incorrect results, including an all-silent buffer.
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < sizeof(whole); ++i)
        hash = (hash ^ whole[i]) * 16777619u;

    assert(hash == 0xfb6a2109u);
    printf("SC-55 block rendering passed (PCM hash %x)\n", hash);
}
#endif
