#include "pcm.h"

#include <FLAC/stream_decoder.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* libFLAC delivers variable-sized planar blocks. Keep one converted block
 * because the decoder owns the channel pointers only during the callback. */
typedef struct Flac
{
    FLAC__StreamDecoder *decoder;
    off_t cursor;
    bool failed;
    uint64_t first;
    unsigned count, capacity;
    int16_t *samples;
} Flac;

static FLAC__StreamDecoderReadStatus read_bytes(const FLAC__StreamDecoder *decoder, FLAC__byte *dst, size_t *bytes, void *user)
{
    (void)decoder;
    PcmStream *s = user;
    /* Stop the sync search at the next read once corruption has been
     * reported. Otherwise a mislabeled file can stall the whole UI. */
    if (s->flac->failed || !*bytes)
    {
        *bytes = 0;
        return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
    }

    off_t remaining = s->bytes - s->flac->cursor;

    if ((uint64_t)remaining < *bytes)
    {
        *bytes = (size_t)remaining;
    }

    ssize_t n;

    do
    {
        n = read(s->fd, dst, *bytes);
    } while (n < 0 && errno == EINTR);

    if (n < 0)
    {
        *bytes = 0;
        return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
    }

    *bytes = (size_t)n;
    s->flac->cursor += n;
    return n ? FLAC__STREAM_DECODER_READ_STATUS_CONTINUE : FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
}

static FLAC__StreamDecoderSeekStatus seek_bytes(const FLAC__StreamDecoder *decoder, FLAC__uint64 offset, void *user)
{
    (void)decoder;
    PcmStream *s = user;

    /* Check before narrowing and seeking. The flat filesystem does not
     * permit offsets past EOF, and off_t can be 32 bits on the guest. */
    if (offset > (uint64_t)s->bytes || lseek(s->fd, (off_t)offset, SEEK_SET) != (off_t)offset)
    {
        return FLAC__STREAM_DECODER_SEEK_STATUS_ERROR;
    }

    s->flac->cursor = (off_t)offset;
    return FLAC__STREAM_DECODER_SEEK_STATUS_OK;
}

static FLAC__StreamDecoderTellStatus tell_bytes(const FLAC__StreamDecoder *decoder, FLAC__uint64 *offset, void *user)
{
    (void)decoder;
    PcmStream *s = user;
    *offset = s->flac->cursor;
    return FLAC__STREAM_DECODER_TELL_STATUS_OK;
}

static FLAC__StreamDecoderLengthStatus length_bytes(const FLAC__StreamDecoder *decoder, FLAC__uint64 *size, void *user)
{
    (void)decoder;
    PcmStream *s = user;
    *size = s->bytes;
    return FLAC__STREAM_DECODER_LENGTH_STATUS_OK;
}

static FLAC__bool at_end(const FLAC__StreamDecoder *decoder, void *user)
{
    (void)decoder;
    PcmStream *s = user;
    return s->flac->cursor >= s->bytes;
}

static void metadata(const FLAC__StreamDecoder *decoder, const FLAC__StreamMetadata *block, void *user)
{
    (void)decoder;
    PcmStream *s = user;

    if (block->type == FLAC__METADATA_TYPE_STREAMINFO)
    {
        const FLAC__StreamMetadata_StreamInfo *info = &block->data.stream_info;
        s->rate = info->sample_rate;
        s->frames = info->total_samples;
        s->channels = info->channels;
        s->bits = info->bits_per_sample;
        s->flac->capacity = info->max_blocksize;
    }
}

static void decode_error(const FLAC__StreamDecoder *decoder, FLAC__StreamDecoderErrorStatus error, void *user)
{
    (void)decoder;
    (void)error;
    PcmStream *s = user;
    /* The decoder can resynchronise after corruption. Do not let a later
     * block silently stand in for the missing samples on our timeline. */
    s->flac->failed = true;
}

static int16_t to_s16(FLAC__int32 value, unsigned bits)
{
    /* libFLAC sign-extends right-aligned samples. Move their high 16 bits
     * into place using unsigned shifts even for negative 24/32-bit values. */
    uint32_t high = ((uint32_t)value << (32 - bits)) >> 16;
    return (int)(high ^ 0x8000) - 32768;
}

static FLAC__StreamDecoderWriteStatus decoded(const FLAC__StreamDecoder *decoder, const FLAC__Frame *frame,
                                             const FLAC__int32 *const channels[], void *user)
{
    (void)decoder;
    PcmStream *s = user;
    Flac *f = s->flac;
    const FLAC__FrameHeader *h = &frame->header;

    if (f->failed || h->sample_rate != s->rate || h->bits_per_sample != s->bits || h->channels != s->channels ||
        h->number_type != FLAC__FRAME_NUMBER_TYPE_SAMPLE_NUMBER || !h->blocksize || h->blocksize > f->capacity ||
        h->number.sample_number >= s->frames || h->blocksize > s->frames - h->number.sample_number)
    {
        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    }

    f->first = h->number.sample_number;
    f->count = h->blocksize;

    for (unsigned i = 0; i < f->count; ++i)
    {
        f->samples[2 * i] = to_s16(channels[0][i], s->bits);
        f->samples[2 * i + 1] = s->channels == 1 ? f->samples[2 * i] : to_s16(channels[1][i], s->bits);
    }

    return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

void flac_close(struct Flac *f)
{
    if (f)
    {
        if (f->decoder)
        {
            FLAC__stream_decoder_delete(f->decoder);
        }

        free(f->samples);
        free(f);
    }
}

const char *flac_open(PcmStream *s)
{
    s->flac = calloc(1, sizeof(Flac));
    Flac *f = s->flac;

    if (!f || !(f->decoder = FLAC__stream_decoder_new()))
    {
        return "Not enough memory for FLAC";
    }

    /* The default metadata filter delivers STREAMINFO only, so large tags
     * and pictures do not have to be retained for playback. */
    if (FLAC__stream_decoder_init_stream(f->decoder, read_bytes, seek_bytes, tell_bytes, length_bytes, at_end,
                                         decoded, metadata, decode_error, s) != FLAC__STREAM_DECODER_INIT_STATUS_OK ||
        !FLAC__stream_decoder_process_until_end_of_metadata(f->decoder) || f->failed)
    {
        return "Invalid FLAC header";
    }

    /* Streaming encoders may leave the total sample count blank. libFLAC
     * can probe the tail of a seekable file. Its state is unspecified after
     * that call, so rewind and read STREAMINFO again before decoding. */
    if (!s->frames && f->capacity)
    {
        uint64_t frames = FLAC__stream_decoder_find_total_samples(f->decoder);

        if (!frames || frames >= (1ull << 36) || !FLAC__stream_decoder_reset(f->decoder) ||
            !FLAC__stream_decoder_process_until_end_of_metadata(f->decoder) || f->failed)
        {
            return "Cannot determine FLAC duration";
        }

        s->frames = frames;
    }

    if (!f->capacity || s->channels < 1 || s->channels > 2 || s->bits < 4 || s->bits > 32 || s->rate < 8000 || s->rate > 192000)
    {
        return "Unsupported FLAC format";
    }

    f->samples = malloc(2 * f->capacity * sizeof(*f->samples));

    if (!f->samples)
    {
        return "Not enough memory for FLAC";
    }

    /* Validate and keep the first block before replacing a playing track. */
    if (!FLAC__stream_decoder_process_single(f->decoder) || f->failed || !f->count || f->first)
    {
        return "Invalid first FLAC frame";
    }

    return NULL;
}

bool flac_read(PcmStream *s, uint64_t first, int16_t *out, unsigned frames)
{
    Flac *f = s->flac;

    while (frames)
    {
        if (first < f->first || first - f->first >= f->count)
        {
            /* At up to 2x speed, normal playback may skip one sample. A
             * real jump uses the sample seek API, which calls decoded()
             * with the target frame already trimmed to the exact offset. */
            uint64_t next = f->first + f->count;
            bool sequential = f->count && first >= next && first - next <= 1;
            f->count = 0;

            /* A failed read or seek leaves the decoder unable to seek until
             * flushed. Retry only on a new playback request, from its exact
             * position, never by continuing a partially decoded block. */
            if (f->failed)
            {
                if (!FLAC__stream_decoder_flush(f->decoder))
                {
                    return false;
                }

                f->failed = false;
            }

            bool ok = sequential ? FLAC__stream_decoder_process_single(f->decoder) : FLAC__stream_decoder_seek_absolute(f->decoder, first);

            if (!ok || f->failed || first < f->first || first - f->first >= f->count)
            {
                f->count = 0;
                f->failed = true;
                return false;
            }
        }

        unsigned offset = (unsigned)(first - f->first);
        unsigned n = f->count - offset;

        if (n > frames)
        {
            n = frames;
        }

        memcpy(out, f->samples + 2 * offset, 2 * n * sizeof(*out));
        out += 2 * n;
        frames -= n;
        first += n;
    }

    return true;
}
