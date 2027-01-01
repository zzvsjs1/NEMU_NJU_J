#include "fat32.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define FAT32_SECTOR_SIZE 512u
#define FAT32_DIR_ENTRY_SIZE 32u
#define FAT32_DIR_ENTRIES_PER_SECTOR (FAT32_SECTOR_SIZE / FAT32_DIR_ENTRY_SIZE)
#define FAT32_MAX_PATH 1024u
#define FAT32_EOC_VALUE 0x0fffffffu

typedef struct
{
    // Slots arrive in descending order. A nonzero count and an expected
    // sequence of zero mean every piece has been filled exactly once.
    unsigned count;
    unsigned expected_sequence;
    uint8_t checksum;
    Fat32LfnEntry pieces[FAT32_MAX_LFN_PIECES];
} Fat32LfnState;

typedef struct
{
    Fat32DirEntry entry;
    uint32_t parent_cluster;
    uint32_t entry_index;
    uint32_t lfn_start_index;
    uint32_t lfn_entry_count;
} Fat32LocatedEntry;

/** @brief Decode a little-endian 16-bit value from a raw FAT directory entry. */
static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

/** @brief Decode a little-endian 32-bit value from a raw FAT directory entry. */
static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/** @brief Store a little-endian 16-bit value into a raw FAT directory entry. */
static void put_le16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

/** @brief Store a little-endian 32-bit value into a raw FAT directory entry. */
static void put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

/** @brief Convert one ASCII letter to lower case for FAT's case-insensitive matching. */
static char ascii_lower(char ch)
{
    if (ch >= 'A' && ch <= 'Z')
    {
        return (char)(ch - 'A' + 'a');
    }

    return ch;
}

/**
 * @brief Fold ASCII letters and compare all other bytes exactly. This preserves
 * UTF-8 names without depending on a Unicode case table in the kernel.
 */
static int ascii_case_equal(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0')
    {
        if (ascii_lower(*a) != ascii_lower(*b))
        {
            return 0;
        }
        a++;
        b++;
    }

    return *a == '\0' && *b == '\0';
}

/** @brief Return non-zero if a NUL-terminated string contains one byte value. */
static int string_contains_char(const char *text, char ch)
{
    while (*text != '\0')
    {
        if (*text == ch)
        {
            return 1;
        }
        text++;
    }

    return 0;
}

/**
 * @brief Find the last dot in a filename, returning NULL when the name has no
 * extension separator.
 */
static const char *find_last_dot(const char *name)
{
    const char *last = 0;

    while (*name != '\0')
    {
        if (*name == '.')
        {
            last = name;
        }

        name++;
    }

    return last;
}

/**
 * @brief Discard a pending long filename without clearing its stored slots.
 */
static void lfn_reset(Fat32LfnState *state)
{
    // Only a complete new sequence can make any stored slot visible.
    state->count = 0;
}

/**
 * @brief Accumulate one long filename (LFN) slot in logical character order.
 * @param[in,out] state Pending sequence, reset on a bad ordinal or checksum mismatch.
 * @param raw_entry Directory slot already identified by its long-name attribute.
 */
static void lfn_add(Fat32LfnState *state, const uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE])
{
    const Fat32LfnEntry *entry = (const Fat32LfnEntry *)raw_entry;
    // Bits 0..4 hold the one-based ordinal. Bit 6 marks the last piece,
    // encountered first on disk. Bits 5 and 7 are reserved.
    const unsigned sequence = entry->order & 0x1fu;

    if ((entry->order & 0xa0u) || sequence == 0 || sequence > FAT32_MAX_LFN_PIECES)
    {
        lfn_reset(state);
        return;
    }

    if (entry->order & 0x40u)
    {
        state->count = sequence;
        state->expected_sequence = sequence;
        state->checksum = entry->checksum;
    }

    if (!state->count || sequence != state->expected_sequence || entry->checksum != state->checksum)
    {
        lfn_reset(state);
        return;
    }

    // Keep UTF-16 intact until the entire name is available. A surrogate
    // pair can straddle any two adjacent 13-unit slots.
    memcpy(&state->pieces[sequence - 1u], raw_entry, sizeof(*entry));
    --state->expected_sequence;
}

/**
 * @brief Decode a complete LFN run only if it belongs to the following short entry.
 * @param state Slots collected immediately before the short entry.
 * @param short_name Raw 11-byte alias used to verify the checksum.
 * @param[out] out UTF-8 name, valid only on success.
 * @param out_size Destination capacity in bytes, including the NUL.
 * @return Zero on success, or -1 when the caller should use the short alias.
 */
static int lfn_build_name(const Fat32LfnState *state, const uint8_t short_name[11], char *out, size_t out_size)
{
    if (!state->count || state->expected_sequence || state->checksum != fat32_lfn_checksum(short_name))
    {
        return -1;
    }

    return fat32_lfn_to_utf8(state->pieces, state->count, out, out_size) < 0 ? -1 : 0;
}

/** @brief Render an on-disk short 8.3 name to the lower-case alias accepted by lookup. */
static void short_name_to_alias(const uint8_t short_name[11], char out[13])
{
    size_t pos = 0;
    int base_end = 7;
    int ext_end = 10;

    while (base_end >= 0 && short_name[base_end] == ' ')
    {
        base_end--;
    }

    for (int i = 0; i <= base_end; i++)
    {
        out[pos++] = ascii_lower((char)short_name[i]);
    }

    while (ext_end >= 8 && short_name[ext_end] == ' ')
    {
        ext_end--;
    }

    if (ext_end >= 8)
    {
        out[pos++] = '.';

        for (int i = 8; i <= ext_end; i++)
        {
            out[pos++] = ascii_lower((char)short_name[i]);
        }
    }

    out[pos] = '\0';
}

/** @brief Render a short 8.3 name in its canonical uppercase form for LFN decisions. */
static void render_short_name(const uint8_t short_name[11], char out[13])
{
    size_t pos = 0;
    int base_end = 7;
    int ext_end = 10;

    while (base_end >= 0 && short_name[base_end] == ' ')
    {
        base_end--;
    }

    for (int i = 0; i <= base_end; i++)
    {
        out[pos++] = (char)short_name[i];
    }

    while (ext_end >= 8 && short_name[ext_end] == ' ')
    {
        ext_end--;
    }

    if (ext_end >= 8)
    {
        out[pos++] = '.';

        for (int i = 8; i <= ext_end; i++)
        {
            out[pos++] = (char)short_name[i];
        }
    }

    out[pos] = '\0';
}

/**
 * @brief Validate one new FAT pathname component before encoding it as short/LFN
 * directory entries.
 */
static int validate_new_name(const char *name)
{
    const size_t len = name == 0 ? 0 : strlen(name);

    if (len == 0 || len > FAT32_MAX_NAME || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
    {
        return -1;
    }

    for (size_t i = 0; i < len; i++)
    {
        const unsigned char ch = (unsigned char)name[i];

        if (ch < 0x20 || ch > 0x7e || string_contains_char("/\\:*?\"<>|", (char)ch))
        {
            return -1;
        }
    }

    return 0;
}

/**
 * @brief Keep only FAT short-name characters, replacing unsupported characters with
 * underscores in the generated alias.
 */
static void clean_short_part(const char *src, size_t len, char *out, size_t out_size)
{
    static const char allowed[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789$%'-_@~`!(){}^#&";
    size_t pos = 0;

    for (size_t i = 0; i < len && pos + 1 < out_size; i++)
    {
        char ch = src[i];

        if (ch >= 'a' && ch <= 'z')
        {
            ch = (char)(ch - 'a' + 'A');
        }

        out[pos++] = string_contains_char(allowed, ch) ? ch : '_';
    }

    out[pos] = '\0';
}

/**
 * @brief Split a name into base and extension parts using the last dot, mirroring the
 * deterministic FAT image builder.
 */
static void split_short_parts(const char *name, char *base, size_t base_size, char *ext, size_t ext_size)
{
    const char *dot = find_last_dot(name);

    if (dot != 0)
    {
        clean_short_part(name, (size_t)(dot - name), base, base_size);
        clean_short_part(dot + 1, strlen(dot + 1), ext, ext_size);
    }
    else
    {
        clean_short_part(name, strlen(name), base, base_size);
        ext[0] = '\0';
    }

    if (base[0] == '\0')
    {
        strcpy(base, "_");
    }
}

/** @brief Pad a generated base/ext pair into the raw 11-byte FAT short-name field. */
static void format_short_name(const char *base, const char *ext, uint8_t out[11])
{
    memset(out, ' ', 11);

    for (size_t i = 0; i < 8 && base[i] != '\0'; i++)
    {
        out[i] = (uint8_t)base[i];
    }

    for (size_t i = 0; i < 3 && ext[i] != '\0'; i++)
    {
        out[8 + i] = (uint8_t)ext[i];
    }
}

/**
 * @brief Render the decimal part of a generated ~N short-name suffix without relying
 * on stdio, which keeps this code usable in the small Nanos-lite kernel build.
 */
static int make_tilde_suffix(unsigned value, char out[8])
{
    char digits[10];
    size_t count = 0;
    size_t pos = 0;

    out[pos++] = '~';
    do
    {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0 && count < sizeof(digits));

    if (value != 0 || pos + count >= 8)
    {
        return -1;
    }

    while (count > 0)
    {
        out[pos++] = digits[--count];
    }

    out[pos] = '\0';
    return 0;
}

/** @brief Return the number of 32-byte directory slots in one cluster. */
static uint32_t entries_per_cluster(const Fat32Volume *vol)
{
    return (uint32_t)vol->sectors_per_cluster * FAT32_DIR_ENTRIES_PER_SECTOR;
}

/**
 * @brief Read a raw slot by following the directory's cluster chain.
 * @param vol Volume containing the directory.
 * @param dir_cluster First cluster of the directory.
 * @param entry_index Zero-based slot index, counting deleted and long-name entries.
 * @param[out] raw_entry Destination for one complete 32-byte entry.
 * @param[out] entry_offset Optional volume-relative byte offset of the slot.
 * @return One for a slot, zero beyond the chain, or -1 on invalid geometry or I/O failure.
 */
static int read_directory_slot(const Fat32Volume *vol, uint32_t dir_cluster, uint32_t entry_index, uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE],
                               uint64_t *entry_offset)
{
    uint32_t cluster = dir_cluster;
    uint32_t index = entry_index;
    const uint32_t per_cluster = entries_per_cluster(vol);

    if (per_cluster == 0)
    {
        return -1;
    }

    for (uint32_t links = 0; links < vol->cluster_count; links++)
    {
        if (index < per_cluster)
        {
            uint32_t first_sector;
            const uint32_t sector_index = index / FAT32_DIR_ENTRIES_PER_SECTOR;
            const uint32_t slot_index = index % FAT32_DIR_ENTRIES_PER_SECTOR;

            if (fat32_first_sector_of_cluster(vol, cluster, &first_sector) != 0)
            {
                return -1;
            }

            const uint64_t real_sector = (uint64_t)first_sector + sector_index;
            const uint64_t offset = real_sector * FAT32_SECTOR_SIZE + slot_index * FAT32_DIR_ENTRY_SIZE;

            if (fat32_read_bytes(vol, raw_entry, offset, FAT32_DIR_ENTRY_SIZE) != FAT32_DIR_ENTRY_SIZE)
            {
                return -1;
            }

            if (entry_offset != 0)
            {
                *entry_offset = offset;
            }

            return 1;
        }

        uint32_t next_cluster;

        index -= per_cluster;

        if (fat32_read_fat_entry(vol, cluster, &next_cluster) != 0)
        {
            return -1;
        }

        if (fat32_is_bad_cluster(next_cluster))
        {
            return -1;
        }

        if (fat32_is_end_of_chain(next_cluster))
        {
            return 0;
        }
        cluster = next_cluster;
    }

    return -1;
}

/** @brief Write a raw 32-byte directory slot at an existing slot index. */
static int write_directory_slot(const Fat32Volume *vol, uint32_t dir_cluster, uint32_t entry_index, const uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE])
{
    uint8_t old_entry[FAT32_DIR_ENTRY_SIZE];
    uint64_t offset;
    const int ret = read_directory_slot(vol, dir_cluster, entry_index, old_entry, &offset);

    (void)old_entry;

    if (ret != 1)
    {
        return -1;
    }

    return fat32_write_bytes(vol, raw_entry, offset, FAT32_DIR_ENTRY_SIZE) == FAT32_DIR_ENTRY_SIZE ? 0 : -1;
}

/**
 * @brief Read the first cluster field from a short directory entry, normalising the
 * root ".." entry to the mounted root cluster for traversal.
 */
static uint32_t entry_first_cluster(const Fat32Volume *vol, const uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE])
{
    uint32_t cluster = ((uint32_t)get_le16(&raw_entry[20]) << 16) | get_le16(&raw_entry[26]);

    if (cluster == 0 && memcmp(raw_entry, "..         ", 11) == 0)
    {
        cluster = vol->root_cluster;
    }

    return cluster;
}

/** @brief Convert a raw short directory entry into the public Fat32DirEntry shape. */
static void fill_dir_entry(const Fat32Volume *vol, const uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE], uint64_t dir_entry_offset, Fat32DirEntry *out)
{
    out->attr = raw_entry[11];
    out->first_cluster = entry_first_cluster(vol, raw_entry);
    out->size = get_le32(&raw_entry[28]);
    out->dir_entry_offset = dir_entry_offset;
}

/**
 * @brief Test a short entry against a requested component using both its short alias
 * and any valid preceding LFN run.
 */
static int entry_name_matches(const Fat32LfnState *lfn, const uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE], const char *component)
{
    char alias[13];
    char long_name[FAT32_MAX_NAME + 1u];

    short_name_to_alias(raw_entry, alias);

    if (ascii_case_equal(alias, component))
    {
        return 1;
    }

    if (lfn_build_name(lfn, raw_entry, long_name, sizeof(long_name)) == 0 && ascii_case_equal(long_name, component))
    {
        return 1;
    }

    return 0;
}

/**
 * @brief Resolve a name and record the slots that a rename or deletion may modify.
 * @param vol Volume containing the directory.
 * @param dir_cluster Directory's first cluster.
 * @param component Single name to match against the long name or short alias.
 * @param[out] out Short entry and the range of validated LFN slots preceding it.
 * @return Zero for a match, or -1 if absent or the directory cannot be read.
 */
static int find_in_directory_full(const Fat32Volume *vol, uint32_t dir_cluster, const char *component, Fat32LocatedEntry *out)
{
    Fat32LfnState lfn;
    uint32_t lfn_start_index = 0;

    lfn_reset(&lfn);

    for (uint32_t entry_index = 0; entry_index < vol->cluster_count * entries_per_cluster(vol); entry_index++)
    {
        uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE];
        uint64_t entry_offset;
        const int ret = read_directory_slot(vol, dir_cluster, entry_index, raw_entry, &entry_offset);

        if (ret < 0)
        {
            return -1;
        }

        if (ret == 0)
        {
            return -1;
        }

        const uint8_t first_byte = raw_entry[0];
        const uint8_t attr = raw_entry[11];

        // 0x00 ends the directory. A deleted slot (0xe5) ends only the
        // current long-name sequence, as later entries can still be live.
        if (first_byte == 0x00)
        {
            return -1;
        }

        if (first_byte == 0xe5)
        {
            lfn_reset(&lfn);
            continue;
        }

        if (attr == FAT32_ATTR_LONG_NAME)
        {
            if ((raw_entry[0] & 0x40u) != 0)
            {
                lfn_start_index = entry_index;
            }

            lfn_add(&lfn, raw_entry);
            continue;
        }

        if ((attr & FAT32_ATTR_VOLUME_ID) != 0)
        {
            lfn_reset(&lfn);
            continue;
        }

        if (entry_name_matches(&lfn, raw_entry, component))
        {
            // An alias can match even when the preceding LFN run is stale.
            // Include those slots in a later deletion only after validation.
            char long_name[FAT32_MAX_NAME + 1u];
            const int has_valid_lfn = lfn_build_name(&lfn, raw_entry, long_name, sizeof(long_name)) == 0;

            fill_dir_entry(vol, raw_entry, entry_offset, &out->entry);
            out->parent_cluster = dir_cluster;
            out->entry_index = entry_index;
            out->lfn_start_index = has_valid_lfn ? lfn_start_index : entry_index;
            out->lfn_entry_count = has_valid_lfn ? lfn.count : 0;
            return 0;
        }

        lfn_reset(&lfn);
    }

    return -1;
}

/** @brief Resolve one component in a directory when only the public entry is needed. */
static int find_in_directory(const Fat32Volume *vol, uint32_t dir_cluster, const char *component, Fat32DirEntry *out)
{
    Fat32LocatedEntry located;

    if (find_in_directory_full(vol, dir_cluster, component, &located) != 0)
    {
        return -1;
    }

    *out = located.entry;
    return 0;
}

/**
 * @brief Split a path cursor into the next component and whether more components
 * follow it.
 */
static int next_component(const char **cursor, char *component, size_t component_size, int *has_more)
{
    size_t len = 0;
    const char *p = *cursor;

    while (*p == '/')
    {
        p++;
    }

    if (*p == '\0')
    {
        *cursor = p;
        *has_more = 0;
        return 0;
    }

    while (p[len] != '\0' && p[len] != '/')
    {
        if (len + 1 >= component_size)
        {
            return -1;
        }
        component[len] = p[len];
        len++;
    }

    component[len] = '\0';

    p += len;

    while (*p == '/')
    {
        p++;
    }

    *has_more = *p != '\0';
    *cursor = p;
    return 1;
}

/** @brief Split an absolute path into parent path and final component. */
static int split_parent_path(const char *path, char parent[FAT32_MAX_PATH], char name[FAT32_MAX_NAME + 1u])
{
    size_t len;
    size_t end;
    size_t slash;
    size_t name_len;

    if (path == 0 || path[0] != '/')
    {
        return -1;
    }

    len = strlen(path);

    if (len == 0 || len >= FAT32_MAX_PATH)
    {
        return -1;
    }

    end = len;

    while (end > 1 && path[end - 1] == '/')
    {
        end--;
    }

    if (end == 1)
    {
        return -1;
    }

    slash = end;

    while (slash > 0 && path[slash - 1] != '/')
    {
        slash--;
    }

    if (slash == 0)
    {
        return -1;
    }

    name_len = end - slash;

    if (name_len == 0 || name_len > FAT32_MAX_NAME)
    {
        return -1;
    }

    memcpy(name, &path[slash], name_len);
    name[name_len] = '\0';

    if (slash == 1)
    {
        strcpy(parent, "/");
    }
    else
    {
        memcpy(parent, path, slash - 1);
        parent[slash - 1] = '\0';
    }

    return validate_new_name(name);
}

/** @brief Resolve the parent directory and final component for a mutating path. */
static int lookup_parent(const Fat32Volume *vol, const char *path, uint32_t *parent_cluster, char name[FAT32_MAX_NAME + 1u])
{
    char parent[FAT32_MAX_PATH];
    Fat32DirEntry parent_entry;

    if (split_parent_path(path, parent, name) != 0)
    {
        return -1;
    }

    if (fat32_lookup_path(vol, parent, &parent_entry) != 0 || (parent_entry.attr & FAT32_ATTR_DIRECTORY) == 0)
    {
        return -1;
    }

    *parent_cluster = parent_entry.first_cluster;
    return 0;
}

/** @brief Check whether a raw short-name candidate already exists in a directory. */
static int short_name_in_use(const Fat32Volume *vol, uint32_t dir_cluster, const uint8_t short_name[11])
{
    for (uint32_t entry_index = 0; entry_index < vol->cluster_count * entries_per_cluster(vol); entry_index++)
    {
        uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE];
        const int ret = read_directory_slot(vol, dir_cluster, entry_index, raw_entry, 0);

        if (ret < 0)
        {
            return 1;
        }

        if (ret == 0 || raw_entry[0] == 0x00)
        {
            return 0;
        }

        if (raw_entry[0] == 0xe5 || raw_entry[11] == FAT32_ATTR_LONG_NAME)
        {
            continue;
        }

        if (memcmp(raw_entry, short_name, 11) == 0)
        {
            return 1;
        }
    }

    return 1;
}

/**
 * @brief Select an unused 8.3 alias, adding a numbered suffix when necessary.
 * @param vol Volume containing the parent directory.
 * @param dir_cluster First cluster of the parent.
 * @param name Validated ASCII path component.
 * @param[out] out Space-padded 11-byte alias without a dot or terminator.
 * @return Zero on success, or -1 if no available alias can be established.
 */
static int make_short_alias(const Fat32Volume *vol, uint32_t dir_cluster, const char *name, uint8_t out[11])
{
    char base[FAT32_MAX_NAME + 1u];
    char ext[FAT32_MAX_NAME + 1u];
    char candidate_base[9];
    char candidate_ext[4];

    split_short_parts(name, base, sizeof(base), ext, sizeof(ext));
    memset(candidate_base, 0, sizeof(candidate_base));
    memset(candidate_ext, 0, sizeof(candidate_ext));
    strncpy(candidate_ext, ext, 3);

    if (strlen(base) <= 8)
    {
        strncpy(candidate_base, base, 8);
        format_short_name(candidate_base, candidate_ext, out);

        if (!short_name_in_use(vol, dir_cluster, out))
        {
            return 0;
        }
    }

    // The eight-byte base must fit a prefix byte, '~' and at most six digits.
    for (unsigned index = 1; index < 1000000u; index++)
    {
        char suffix[8];
        size_t suffix_len;
        size_t prefix_len;

        if (make_tilde_suffix(index, suffix) != 0)
        {
            return -1;
        }

        suffix_len = strlen(suffix);
        prefix_len = 8u > suffix_len ? 8u - suffix_len : 1u;

        if (prefix_len > strlen(base))
        {
            prefix_len = strlen(base);
        }

        if (prefix_len == 0)
        {
            prefix_len = 1;
        }

        memset(candidate_base, 0, sizeof(candidate_base));
        strncpy(candidate_base, base, prefix_len);
        strcat(candidate_base, suffix);
        format_short_name(candidate_base, candidate_ext, out);

        if (!short_name_in_use(vol, dir_cluster, out))
        {
            return 0;
        }
    }

    return -1;
}

/** @brief Decide whether a visible name needs LFN entries before its short entry. */
static int name_needs_lfn(const char *name, const uint8_t short_name[11])
{
    char rendered[13];

    render_short_name(short_name, rendered);
    return strcmp(name, rendered) != 0;
}

/**
 * @brief Count the long-name slots for a validated ASCII component.
 * @return Number of 13-unit slots, excluding the short entry. A name
 *         filling its last slot exactly needs no extra slot for a terminator.
 */
static uint32_t lfn_entry_count_for_name(const char *name)
{
    const size_t len = strlen(name);

    return (uint32_t)((len + 12u) / 13u);
}

/**
 * @brief Encode one piece of a new ASCII name into a long-name slot.
 * @param[out] raw_entry Destination slot, including checksum and padding.
 * @param name Validated component with one UTF-16 unit per input byte.
 * @param sequence One-based ordinal in logical name order.
 * @param total_count Highest ordinal, written first on disk with bit 6 set.
 * @param short_name Raw alias whose checksum identifies every slot in the run.
 */
static void fill_lfn_entry(uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE], const char *name, uint32_t sequence, uint32_t total_count,
                           const uint8_t short_name[11])
{
    const size_t name_len = strlen(name);
    const size_t start = (size_t)(sequence - 1u) * 13u;
    uint16_t units[13];
    Fat32LfnEntry *entry = (Fat32LfnEntry *)raw_entry;

    for (size_t i = 0; i < 13; i++)
    {
        const size_t pos = start + i;

        if (pos < name_len)
        {
            units[i] = (uint16_t)(uint8_t)name[pos];
        }
        else if (pos == name_len)
        {
            units[i] = 0x0000;
        }
        else
        {
            units[i] = 0xffff;
        }
    }

    memset(raw_entry, 0, FAT32_DIR_ENTRY_SIZE);
    entry->order = (uint8_t)(sequence | (sequence == total_count ? 0x40u : 0u));
    entry->attr = FAT32_ATTR_LONG_NAME;
    entry->type = 0;
    entry->checksum = fat32_lfn_checksum(short_name);
    entry->first_cluster_low = 0;

    for (int i = 0; i < 5; i++)
    {
        entry->name1[i] = units[i];
    }

    for (int i = 0; i < 6; i++)
    {
        entry->name2[i] = units[5 + i];
    }

    for (int i = 0; i < 2; i++)
    {
        entry->name3[i] = units[11 + i];
    }
}

/** @brief Fill one short directory entry with FAT32 cluster and size metadata. */
static void fill_short_entry(uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE], const uint8_t short_name[11], uint8_t attr, uint32_t first_cluster,
                             uint32_t size)
{
    memset(raw_entry, 0, FAT32_DIR_ENTRY_SIZE);
    memcpy(raw_entry, short_name, 11);
    raw_entry[11] = attr;
    put_le16(&raw_entry[20], (uint16_t)(first_cluster >> 16));
    put_le16(&raw_entry[26], (uint16_t)first_cluster);
    put_le32(&raw_entry[28], size);
}

/** @brief Fill a dot or dotdot entry for a newly created directory cluster. */
static void fill_dot_entry(uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE], const char *name, uint32_t first_cluster)
{
    uint8_t short_name[11];

    memset(short_name, ' ', sizeof(short_name));

    for (size_t i = 0; i < 2 && name[i] != '\0'; i++)
    {
        short_name[i] = (uint8_t)name[i];
    }

    fill_short_entry(raw_entry, short_name, FAT32_ATTR_DIRECTORY, first_cluster, 0);
}

/** @brief Find the final cluster of a directory chain and count allocated clusters. */
static int find_directory_tail(const Fat32Volume *vol, uint32_t dir_cluster, uint32_t *out_tail, uint32_t *out_cluster_count)
{
    uint32_t cluster = dir_cluster;

    for (uint32_t links = 0; links < vol->cluster_count; links++)
    {
        uint32_t next;

        if (fat32_read_fat_entry(vol, cluster, &next) != 0)
        {
            return -1;
        }

        if (fat32_is_bad_cluster(next))
        {
            return -1;
        }

        if (fat32_is_end_of_chain(next))
        {
            *out_tail = cluster;
            *out_cluster_count = links + 1u;
            return 0;
        }
        cluster = next;
    }

    return -1;
}

/** @brief Append enough zeroed clusters to a directory to hold a new entry run. */
static int append_directory_clusters(Fat32Volume *vol, uint32_t dir_cluster, uint32_t needed_entries, uint32_t *out_start_index)
{
    uint32_t tail;
    uint32_t cluster_count;
    uint32_t clusters_needed;
    const uint32_t per_cluster = entries_per_cluster(vol);

    if (find_directory_tail(vol, dir_cluster, &tail, &cluster_count) != 0 || per_cluster == 0)
    {
        return -1;
    }

    *out_start_index = cluster_count * per_cluster;
    clusters_needed = (needed_entries + per_cluster - 1u) / per_cluster;

    for (uint32_t i = 0; i < clusters_needed; i++)
    {
        uint32_t new_cluster;

        const int result = fat32_alloc_cluster(vol, tail, &new_cluster);
        if (result != 0)
            return result;

        if (fat32_write_fat_entry(vol, tail, new_cluster) != 0)
        {
            (void)fat32_free_chain(vol, new_cluster);
            return -1;
        }

        tail = new_cluster;
    }

    return 0;
}

/** @brief Find or create a consecutive run of free directory slots for a new entry set. */
static int find_free_entry_run(Fat32Volume *vol, uint32_t dir_cluster, uint32_t needed_entries, uint32_t *out_start_index)
{
    uint32_t run_start = 0;
    uint32_t run_count = 0;
    const uint64_t limit = (uint64_t)vol->cluster_count * entries_per_cluster(vol);

    for (uint32_t entry_index = 0; (uint64_t)entry_index < limit; entry_index++)
    {
        uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE];
        const int ret = read_directory_slot(vol, dir_cluster, entry_index, raw_entry, 0);
        const int free_slot = ret == 1 && (raw_entry[0] == 0x00 || raw_entry[0] == 0xe5);

        if (ret < 0)
        {
            return -1;
        }

        if (ret == 0)
        {
            break;
        }

        if (free_slot)
        {
            if (run_count == 0)
            {
                run_start = entry_index;
            }

            run_count++;

            if (run_count >= needed_entries)
            {
                *out_start_index = run_start;
                return 0;
            }
        }
        else
        {
            run_count = 0;
        }
    }

    // Continue a partial run across the cluster boundary. Leaving an unused
    // 0x00 slot before the new name would hide it from directory readers.
    const int result = append_directory_clusters(vol, dir_cluster, needed_entries - run_count, out_start_index);
    if (result != 0)
        return result;

    if (run_count)
        *out_start_index = run_start;

    return 0;
}

/** @brief Write all LFN slots followed by the final short entry into a directory. */
static int write_entry_set(Fat32Volume *vol, uint32_t parent_cluster, uint32_t start_index, const char *name, const uint8_t short_name[11],
                           uint8_t attr, uint32_t first_cluster, uint32_t size, Fat32DirEntry *out)
{
    const uint32_t lfn_count = name_needs_lfn(name, short_name) ? lfn_entry_count_for_name(name) : 0;
    uint32_t slot = start_index;
    uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE];
    uint64_t short_offset;

    for (uint32_t sequence = lfn_count; sequence >= 1; sequence--)
    {
        fill_lfn_entry(raw_entry, name, sequence, lfn_count, short_name);

        if (write_directory_slot(vol, parent_cluster, slot, raw_entry) != 0)
        {
            return -1;
        }

        slot++;

        if (sequence == 1)
        {
            break;
        }
    }

    fill_short_entry(raw_entry, short_name, attr, first_cluster, size);

    if (write_directory_slot(vol, parent_cluster, slot, raw_entry) != 0)
    {
        return -1;
    }

    if (read_directory_slot(vol, parent_cluster, slot, raw_entry, &short_offset) != 1)
    {
        return -1;
    }

    if (out != 0)
    {
        fill_dir_entry(vol, raw_entry, short_offset, out);
    }

    return 0;
}

/** @brief Create a directory entry in a known parent directory. */
static int create_entry_in_directory(Fat32Volume *vol, uint32_t parent_cluster, const char *name, uint8_t attr, uint32_t first_cluster, uint32_t size,
                                     Fat32DirEntry *out)
{
    uint8_t short_name[11];
    uint32_t start_index;
    uint32_t needed_entries;

    if (validate_new_name(name) != 0 || make_short_alias(vol, parent_cluster, name, short_name) != 0)
    {
        return -1;
    }

    needed_entries = 1u + (name_needs_lfn(name, short_name) ? lfn_entry_count_for_name(name) : 0u);

    const int result = find_free_entry_run(vol, parent_cluster, needed_entries, &start_index);
    if (result != 0)
        return result;

    return write_entry_set(vol, parent_cluster, start_index, name, short_name, attr, first_cluster, size, out);
}

/** @brief Create the initial dot and dotdot entries in a newly allocated directory. */
static int initialise_directory_cluster(Fat32Volume *vol, uint32_t dir_cluster, uint32_t parent_cluster)
{
    uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE];
    const uint32_t parent_for_dotdot = parent_cluster == vol->root_cluster ? 0 : parent_cluster;

    fill_dot_entry(raw_entry, ".", dir_cluster);

    if (write_directory_slot(vol, dir_cluster, 0, raw_entry) != 0)
    {
        return -1;
    }

    fill_dot_entry(raw_entry, "..", parent_for_dotdot);

    if (write_directory_slot(vol, dir_cluster, 1, raw_entry) != 0)
    {
        return -1;
    }

    return 0;
}

/** @brief Check whether a directory has visible entries other than dot and dotdot. */
static int directory_is_empty(Fat32Volume *vol, uint32_t dir_cluster)
{
    Fat32Dir dir;
    Fat32Dirent entry;
    int ret;

    dir.first_cluster = dir_cluster;
    dir.next_entry_index = 0;

    while ((ret = fat32_readdir(vol, &dir, &entry)) == 1)
    {
        if (strcmp(entry.name, ".") != 0 && strcmp(entry.name, "..") != 0)
        {
            return 0;
        }
    }

    return ret == 0 ? 1 : -1;
}

/**
 * @brief Mark a raw directory slot as deleted while preserving the remaining bytes for
 * FAT-compatible undelete/debug behaviour.
 */
static int mark_entry_deleted(const Fat32Volume *vol, uint32_t dir_cluster, uint32_t entry_index)
{
    uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE];

    if (read_directory_slot(vol, dir_cluster, entry_index, raw_entry, 0) != 1)
    {
        return -1;
    }

    raw_entry[0] = 0xe5;
    return write_directory_slot(vol, dir_cluster, entry_index, raw_entry);
}

/**
 * @brief Delete the LFN slots and short entry for a located path, optionally freeing
 * its cluster chain.
 */
static int delete_located_entry(Fat32Volume *vol, const Fat32LocatedEntry *located, int free_chain)
{
    const uint32_t start = located->lfn_entry_count != 0 ? located->lfn_start_index : located->entry_index;
    const uint32_t end = located->entry_index;

    if (free_chain && located->entry.first_cluster != 0)
    {
        if (fat32_free_chain(vol, located->entry.first_cluster) != 0)
        {
            return -1;
        }
    }

    for (uint32_t index = start; index <= end; index++)
    {
        if (mark_entry_deleted(vol, located->parent_cluster, index) != 0)
        {
            return -1;
        }
    }

    return 0;
}

/** @brief Locate a full absolute path and return mutation metadata for its final entry. */
static int locate_path(const Fat32Volume *vol, const char *path, Fat32LocatedEntry *out)
{
    uint32_t parent_cluster;
    char name[FAT32_MAX_NAME + 1u];

    if (lookup_parent(vol, path, &parent_cluster, name) != 0)
    {
        return -1;
    }

    return find_in_directory_full(vol, parent_cluster, name, out);
}

/**
 * @brief Parse the system disk's boot sector and load optional FSInfo hints.
 * @param disk_block_size Device block size in bytes.
 * @param[out] out Mounted volume on success.
 * @return Zero for supported geometry even with absent or invalid hints,
 *         or -1 for an invalid argument, unsupported volume or failed read.
 */
int fat32_mount_from_disk(uint32_t disk_block_size, Fat32Volume *out)
{
    uint8_t sector[FAT32_SECTOR_SIZE];

    if (out == 0)
    {
        return -1;
    }

    if (disk_read(sector, 0, sizeof(sector)) != sizeof(sector))
    {
        return -1;
    }

    if (fat32_parse_bpb(sector, disk_block_size, out) != 0)
    {
        return -1;
    }

    return fat32_load_fsinfo(out);
}

/** @brief Resolve an absolute path to a file or directory entry. */
int fat32_lookup_path(const Fat32Volume *vol, const char *path, Fat32DirEntry *out)
{
    const char *cursor = path;
    uint32_t current_cluster;
    Fat32DirEntry current;
    char component[FAT32_MAX_NAME + 1u];

    if (vol == 0 || path == 0 || out == 0 || path[0] != '/')
    {
        return -1;
    }

    current_cluster = vol->root_cluster;
    current.attr = FAT32_ATTR_DIRECTORY;
    current.first_cluster = current_cluster;
    current.size = 0;
    current.dir_entry_offset = 0;

    while (1)
    {
        int has_more;
        const int ret = next_component(&cursor, component, sizeof(component), &has_more);

        if (ret < 0)
        {
            return -1;
        }

        if (ret == 0)
        {
            *out = current;
            return 0;
        }

        if ((current.attr & FAT32_ATTR_DIRECTORY) == 0)
        {
            return -1;
        }

        if (strcmp(component, ".") == 0)
        {
            continue;
        }

        if (strcmp(component, "..") == 0 && current_cluster == vol->root_cluster)
        {
            current.attr = FAT32_ATTR_DIRECTORY;
            current.first_cluster = vol->root_cluster;
            current.size = 0;
            current.dir_entry_offset = 0;
            continue;
        }

        if (find_in_directory(vol, current_cluster, component, &current) != 0)
        {
            return -1;
        }

        if (has_more && (current.attr & FAT32_ATTR_DIRECTORY) == 0)
        {
            return -1;
        }

        current_cluster = current.first_cluster;
    }
}

/** @brief Open a directory path for sequential visible-entry iteration. */
int fat32_opendir_path(const Fat32Volume *vol, const char *path, Fat32Dir *out)
{
    Fat32DirEntry entry;

    if (vol == 0 || path == 0 || out == 0)
    {
        return -1;
    }

    if (fat32_lookup_path(vol, path, &entry) != 0 || (entry.attr & FAT32_ATTR_DIRECTORY) == 0)
    {
        return -1;
    }

    out->volume = vol;
    out->first_cluster = entry.first_cluster;
    out->next_entry_index = 0;
    return 0;
}

/**
 * @brief Read the next visible name, falling back to its 8.3 alias if LFN decoding fails.
 * @param vol Volume holding the open directory.
 * @param[in,out] dir Iterator advanced by raw slots, including skipped entries.
 * @param[out] out Name and short-entry metadata when an entry is returned.
 * @return One for an entry, zero at the end of the directory, or -1 on error.
 */
int fat32_readdir(const Fat32Volume *vol, Fat32Dir *dir, Fat32Dirent *out)
{
    Fat32LfnState lfn;

    if (vol == 0 || dir == 0 || out == 0)
    {
        return -1;
    }

    lfn_reset(&lfn);

    for (;;)
    {
        uint8_t raw_entry[FAT32_DIR_ENTRY_SIZE];
        uint64_t entry_offset;
        const int ret = read_directory_slot(vol, dir->first_cluster, dir->next_entry_index, raw_entry, &entry_offset);

        if (ret < 0)
        {
            return -1;
        }

        if (ret == 0)
        {
            return 0;
        }

        const uint8_t first_byte = raw_entry[0];
        const uint8_t attr = raw_entry[11];

        if (first_byte == 0x00)
        {
            return 0;
        }

        dir->next_entry_index++;

        if (first_byte == 0xe5)
        {
            lfn_reset(&lfn);
            continue;
        }

        if (attr == FAT32_ATTR_LONG_NAME)
        {
            lfn_add(&lfn, raw_entry);
            continue;
        }

        if ((attr & FAT32_ATTR_VOLUME_ID) != 0)
        {
            lfn_reset(&lfn);
            continue;
        }

        if (lfn_build_name(&lfn, raw_entry, out->name, sizeof(out->name)) != 0)
        {
            short_name_to_alias(raw_entry, out->name);
        }

        fill_dir_entry(vol, raw_entry, entry_offset, &out->entry);
        return 1;
    }
}

/** @brief Create a regular file or directory entry at an absolute path. */
int fat32_create_path(Fat32Volume *vol, const char *path, uint8_t attr, Fat32DirEntry *out)
{
    uint32_t parent_cluster;
    uint32_t first_cluster = 0;
    char name[FAT32_MAX_NAME + 1u];

    if (vol == 0 || path == 0 || lookup_parent(vol, path, &parent_cluster, name) != 0)
    {
        return -1;
    }

    if (fat32_lookup_path(vol, path, &(Fat32DirEntry){0}) == 0)
    {
        return -1;
    }

    if ((attr & FAT32_ATTR_DIRECTORY) != 0)
    {
        // A child directory starts a new chain. Asking for the cluster
        // after its parent can scan all installed game data from the root.
        // Let the allocator validate the volume's next-free hint instead.
        const int result = fat32_alloc_cluster(vol, 0, &first_cluster);
        if (result != 0)
            return result;

        if (initialise_directory_cluster(vol, first_cluster, parent_cluster) != 0)
        {
            (void)fat32_free_chain(vol, first_cluster);
            return -1;
        }
    }

    const int result = create_entry_in_directory(vol, parent_cluster, name, attr, first_cluster, 0, out);
    if (result != 0)
    {
        if (first_cluster != 0)
        {
            (void)fat32_free_chain(vol, first_cluster);
        }

        return result;
    }

    return 0;
}

/** @brief Remove a regular file path and free its allocated cluster chain. */
int fat32_unlink_path(Fat32Volume *vol, const char *path)
{
    Fat32LocatedEntry located;

    if (vol == 0 || path == 0 || locate_path(vol, path, &located) != 0)
    {
        return -1;
    }

    if ((located.entry.attr & FAT32_ATTR_DIRECTORY) != 0)
    {
        return -1;
    }

    return delete_located_entry(vol, &located, 1);
}

/** @brief Remove an empty directory path and free its directory cluster chain. */
int fat32_rmdir_path(Fat32Volume *vol, const char *path)
{
    Fat32LocatedEntry located;

    if (vol == 0 || path == 0 || strcmp(path, "/") == 0 || locate_path(vol, path, &located) != 0)
    {
        return -1;
    }

    if ((located.entry.attr & FAT32_ATTR_DIRECTORY) == 0)
    {
        return -1;
    }

    if (directory_is_empty(vol, located.entry.first_cluster) != 1)
    {
        return -1;
    }

    return delete_located_entry(vol, &located, 1);
}

/**
 * @brief Rename a file or directory by creating a new entry pointing at the same
 * cluster chain, then deleting the old entry without freeing that chain.
 */
int fat32_rename_path(Fat32Volume *vol, const char *old_path, const char *new_path)
{
    Fat32LocatedEntry old_entry;
    Fat32LocatedEntry new_entry;
    uint32_t new_parent_cluster;
    char new_name[FAT32_MAX_NAME + 1u];
    int new_exists;
    int old_is_dir;
    int new_is_dir;

    if (vol == 0 || locate_path(vol, old_path, &old_entry) != 0)
    {
        return -1;
    }

    if (lookup_parent(vol, new_path, &new_parent_cluster, new_name) != 0)
    {
        return -1;
    }

    new_exists = find_in_directory_full(vol, new_parent_cluster, new_name, &new_entry) == 0;

    if (new_exists && new_entry.parent_cluster == old_entry.parent_cluster && new_entry.entry_index == old_entry.entry_index)
    {
        return 0;
    }

    old_is_dir = (old_entry.entry.attr & FAT32_ATTR_DIRECTORY) != 0;
    new_is_dir = new_exists && (new_entry.entry.attr & FAT32_ATTR_DIRECTORY) != 0;

    if (old_is_dir && old_entry.parent_cluster != new_parent_cluster)
    {
        return -1;
    }

    if (new_exists)
    {
        if (old_is_dir != new_is_dir)
        {
            return -1;
        }

        if (new_is_dir && directory_is_empty(vol, new_entry.entry.first_cluster) != 1)
        {
            return -1;
        }

        if (delete_located_entry(vol, &new_entry, 1) != 0)
        {
            return -1;
        }
    }

    const int result = create_entry_in_directory(vol, new_parent_cluster, new_name, old_entry.entry.attr, old_entry.entry.first_cluster,
                                                 old_entry.entry.size, 0);
    if (result != 0)
        return result;

    if (delete_located_entry(vol, &old_entry, 0) != 0)
    {
        return -1;
    }

    return 0;
}
