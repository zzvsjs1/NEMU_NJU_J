#include "fat32.h"

#include <stdbool.h>

/**
 * @brief Compute the checksum linking long filename (LFN) slots to their short entry.
 * @param short_name Raw 11-byte DIR_Name field, including spaces and no separator.
 * @return Eight-bit checksum that must match every slot in the preceding run.
 */
uint8_t fat32_lfn_checksum(const uint8_t short_name[11])
{
    uint8_t sum = 0;

    // Rotate the eight-bit sum right once before adding each 8.3 name byte.
    for (int i = 0; i < 11; i++)
    {
        sum = (uint8_t)(((sum & 1u) ? 0x80u : 0u) + (sum >> 1) + short_name[i]);
    }

    return sum;
}

/**
 * @brief Decode one UTF-16LE code unit from an unaligned LFN slot.
 * @param entry Raw long-name slot.
 * @param index Logical code unit index in the range 0 through 12.
 * @return Decoded code unit, including any terminator or padding.
 */
static uint16_t lfn_unit_at(const Fat32LfnEntry *entry, unsigned index)
{
    // Each slot splits 13 UTF-16LE units across potentially unaligned fields
    // of 5, 6 and 2 units. Their logical starting indices are 0, 5 and 11.
    const uint8_t *raw = (const uint8_t *)entry;
    size_t offset;

    if (index < 5)
    {
        offset = offsetof(Fat32LfnEntry, name1) + index * 2;
    }
    else if (index < 11)
    {
        offset = offsetof(Fat32LfnEntry, name2) + (index - 5) * 2;
    }
    else
    {
        offset = offsetof(Fat32LfnEntry, name3) + (index - 11) * 2;
    }

    return (uint16_t)(raw[offset] | (uint16_t)raw[offset + 1] << 8);
}

/**
 * @brief Encode one Unicode scalar while reserving space for the caller's NUL.
 * @return Bytes written, or zero without writing if the entire character cannot fit.
 */
static size_t append_utf8(char *out, size_t remaining, uint32_t code)
{
    const size_t length = code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;

    if (length >= remaining)
    {
        return 0;
    }

    for (size_t i = length - 1; i > 0; --i)
    {
        out[i] = (char)(0x80u | (code & 0x3fu));
        code >>= 6;
    }

    static const uint8_t prefix[] = {0, 0, 0xc0, 0xe0, 0xf0};
    out[0] = (char)(prefix[length] | code);
    return length;
}

/**
 * @brief Decode a complete long filename, allowing surrogate pairs to span slots.
 * @param pieces Slots in ascending ordinal order after sequence and checksum checks.
 * @param count Number of slots in the name.
 * @param[out] out NUL-terminated UTF-8 name, or an empty string on failure if space permits.
 * @param out_size Destination capacity in bytes, including the terminating NUL.
 * @return Byte length excluding the NUL, or -1 for malformed input or insufficient space.
 */
int fat32_lfn_to_utf8(const Fat32LfnEntry *pieces, size_t count, char *out, size_t out_size)
{
    size_t used = 0;
    uint16_t high = 0;
    bool terminated = false;

    if (!out || !out_size)
    {
        return -1;
    }

    if (!pieces || !count || count > FAT32_MAX_LFN_PIECES)
    {
        goto invalid;
    }

    for (size_t i = 0; i < count; ++i)
    {
        const Fat32LfnEntry *entry = &pieces[i];

        if (entry->attr != FAT32_ATTR_LONG_NAME || entry->type != 0 || entry->first_cluster_low != 0)
        {
            goto invalid;
        }

        for (unsigned j = 0; j < 13; ++j)
        {
            uint32_t code = lfn_unit_at(entry, j);

            // An exactly full last slot needs no NUL. If a NUL is present,
            // every remaining unit in that final slot must be padding.
            if (terminated)
            {
                if (code != 0xffff)
                {
                    goto invalid;
                }

                continue;
            }

            if (code == 0)
            {
                if (i + 1 != count)
                {
                    goto invalid;
                }

                terminated = true;
                continue;
            }

            if (high)
            {
                if (code < 0xdc00 || code > 0xdfff)
                {
                    goto invalid;
                }

                // Two ten-bit surrogate payloads encode the offset from U+10000.
                code = 0x10000u + ((uint32_t)(high - 0xd800) << 10) + (code - 0xdc00);
                high = 0;
            }
            else if (code >= 0xd800 && code <= 0xdbff)
            {
                high = (uint16_t)code;
                continue;
            }
            else if ((code >= 0xdc00 && code <= 0xdfff) || code == 0xffff || code < 0x20 || code == 0x7f || code == '/')
            {
                goto invalid;
            }

            size_t length = append_utf8(out + used, out_size - used, code);

            if (!length)
            {
                goto invalid;
            }

            used += length;
        }
    }

    if (!used || high)
    {
        goto invalid;
    }

    out[used] = '\0';
    return (int)used;

invalid:
    out[0] = '\0';
    return -1;
}

#ifdef FAT32_HOST_TEST
void fat32_test_fill_lfn_entry(Fat32LfnEntry *entry, const uint16_t chars[13])
{
    for (int i = 0; i < 5; i++)
    {
        entry->name1[i] = chars[i];
    }

    for (int i = 0; i < 6; i++)
    {
        entry->name2[i] = chars[5 + i];
    }

    for (int i = 0; i < 2; i++)
    {
        entry->name3[i] = chars[11 + i];
    }
}
#endif
