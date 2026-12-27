#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../src/fs/fat32.h"

static void init_lfn_entry(Fat32LfnEntry *entry, const uint16_t chars[13])
{
    memset(entry, 0xff, sizeof(*entry));
    entry->order = 0x41;
    entry->attr = FAT32_ATTR_LONG_NAME;
    entry->type = 0;
    entry->checksum = 0x7a;
    entry->first_cluster_low = 0;
    fat32_test_fill_lfn_entry(entry, chars);
}

static void test_short_name_checksum(void)
{
    const uint8_t name[11] = "LONG-N~1TXT";
    assert(fat32_lfn_checksum(name) == 0x10);
}

static void test_ascii_lfn_piece_decodes(void)
{
    Fat32LfnEntry entry;
    const uint16_t chars[13] = {'l', 'o', 'n', 'g', '-', 'n', 'a', 'm', 'e', '.', 't', 'x', 't'};
    init_lfn_entry(&entry, chars);

    char out[32];
    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out)) == 13);
    assert(strcmp(out, "long-name.txt") == 0);
}

static void test_short_lfn_accepts_zero_terminator_before_padding(void)
{
    Fat32LfnEntry entry;
    const uint16_t chars[13] = {'r', 'e', 'a', 'd', 'm', 'e', 0x0000, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff};
    init_lfn_entry(&entry, chars);

    char out[16];
    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out)) == 6);
    assert(strcmp(out, "readme") == 0);
}

static void test_padding_before_terminator_is_rejected(void)
{
    Fat32LfnEntry entry;
    const uint16_t chars[13] = {'b', 'a', 'd', 0xffff, 0x0000, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff};
    init_lfn_entry(&entry, chars);

    char out[16] = "unchanged";
    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out)) == -1);
}

static void test_non_padding_after_terminator_is_rejected(void)
{
    Fat32LfnEntry entry;
    const uint16_t chars[13] = {'r', 'e', 'a', 'd', 0x0000, 'X', 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff};
    init_lfn_entry(&entry, chars);

    char out[16];
    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out)) == -1);
}

static void test_invalid_attr_is_rejected(void)
{
    Fat32LfnEntry entry;
    const uint16_t chars[13] = {'n', 'a', 'm', 'e', 0x0000, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff};
    init_lfn_entry(&entry, chars);
    entry.attr = FAT32_ATTR_ARCHIVE;

    char out[16];
    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out)) == -1);
}

static void test_non_zero_type_is_rejected(void)
{
    Fat32LfnEntry entry;
    const uint16_t chars[13] = {'n', 'a', 'm', 'e', 0x0000, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff};
    init_lfn_entry(&entry, chars);
    entry.type = 1;

    char out[16];
    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out)) == -1);
}

static void test_non_zero_first_cluster_low_is_rejected(void)
{
    Fat32LfnEntry entry;
    const uint16_t chars[13] = {'n', 'a', 'm', 'e', 0x0000, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff};
    init_lfn_entry(&entry, chars);
    entry.first_cluster_low = 1;

    char out[16];
    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out)) == -1);
}

static void test_utf8_uses_the_exact_byte_budget(void)
{
    Fat32LfnEntry entry;
    const uint16_t chars[13] = {0x00e9, 0x65e5, 0xd83c, 0xdfb5, 0, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff};
    init_lfn_entry(&entry, chars);

    char out[10];
    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out)) == 9);
    assert(strcmp(out, "é日🎵") == 0);

    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out) - 1) == -1);
    assert(out[0] == '\0');
}

static void test_invalid_utf16_is_rejected(void)
{
    Fat32LfnEntry entry;
    uint16_t chars[13] = {'a', 0xd800, 'x', 0, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff};
    char out[16];

    init_lfn_entry(&entry, chars);
    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out)) == -1);

    chars[1] = 0xdc00;
    init_lfn_entry(&entry, chars);
    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out)) == -1);
}

static void test_name_limit_counts_utf8_bytes(void)
{
    Fat32LfnEntry entries[7];
    uint16_t chars[13];
    char out[FAT32_MAX_NAME + 1u];

    /* 86 three-byte characters plus two ASCII bytes fill the 260-byte name. */
    for (unsigned i = 0; i < 13; ++i)
    {
        chars[i] = 0x65e5;
    }

    for (unsigned i = 0; i < 6; ++i)
    {
        init_lfn_entry(&entries[i], chars);
    }

    chars[8] = 'A';
    chars[9] = 'B';
    chars[10] = 0;
    chars[11] = chars[12] = 0xffff;
    init_lfn_entry(&entries[6], chars);
    assert(fat32_lfn_to_utf8(entries, 7, out, sizeof(out)) == 260);
    assert(strlen(out) == 260 && !strcmp(out + 258, "AB"));

    chars[9] = 0x00e9;
    init_lfn_entry(&entries[6], chars);
    assert(fat32_lfn_to_utf8(entries, 7, out, sizeof(out)) == -1);
    assert(out[0] == '\0');
}

static void test_too_small_output_buffer_is_rejected(void)
{
    Fat32LfnEntry entry;
    const uint16_t chars[13] = {'t', 'o', 'o', '-', 'l', 'o', 'n', 'g', 0x0000, 0xffff, 0xffff, 0xffff, 0xffff};
    init_lfn_entry(&entry, chars);

    char out[4];
    assert(fat32_lfn_to_utf8(&entry, 1, out, sizeof(out)) == -1);
}

int main(void)
{
    test_short_name_checksum();
    test_ascii_lfn_piece_decodes();
    test_short_lfn_accepts_zero_terminator_before_padding();
    test_padding_before_terminator_is_rejected();
    test_non_padding_after_terminator_is_rejected();
    test_invalid_attr_is_rejected();
    test_non_zero_type_is_rejected();
    test_non_zero_first_cluster_low_is_rejected();
    test_utf8_uses_the_exact_byte_budget();
    test_invalid_utf16_is_rejected();
    test_name_limit_counts_utf8_bytes();
    test_too_small_output_buffer_is_rejected();
    puts("fat32_lfn tests passed");
    return 0;
}
