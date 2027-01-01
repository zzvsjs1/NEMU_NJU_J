#include "fat32.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#ifdef __PLATFORM_NEMU
#include <debug.h>
#endif

#define FAT32_EOC_MIN 0x0ffffff8u
#define FAT32_EOC_VALUE 0x0fffffffu
#define FAT32_BAD_CLUSTER 0x0ffffff7u
#define FAT32_ENTRY_MASK 0x0fffffffu
#define FAT32_SECTOR_SIZE 512u
// Each FAT entry holds a 28-bit chain value and four reserved bits.
#define FAT32_ENTRY_SIZE 4u
#define FAT32_UNKNOWN_COUNT 0xffffffffu
// These signatures identify an FSInfo sector. Allocation still checks the FAT.
#define FAT32_FSINFO_LEAD_SIG 0x41615252u
#define FAT32_FSINFO_STRUCT_SIG 0x61417272u
#define FAT32_FSINFO_TRAIL_SIG 0xaa550000u

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static int checked_fat_copy_end_offset(const Fat32Volume *vol, unsigned fat_index, uint64_t *out)
{
    if (vol == 0 || out == 0 || fat_index >= vol->fat_count)
    {
        return -1;
    }

    const uint64_t fat_end_sector = (uint64_t)vol->reserved_sector_count + (uint64_t)(fat_index + 1u) * (uint64_t)vol->fat_size_sectors;

    if (fat_end_sector > vol->total_sectors)
    {
        return -1;
    }

    *out = fat_end_sector * FAT32_SECTOR_SIZE;
    return 0;
}

static int fat_cache_contains(const Fat32Volume *vol, unsigned fat_index, uint64_t sector_offset, size_t entry_offset)
{
    if (vol == 0 || !vol->fat_sector_cache_valid || vol->fat_sector_cache_fat_index != fat_index)
    {
        return 0;
    }

    const uint64_t entry_start = sector_offset + entry_offset;
    const uint64_t cache_start = vol->fat_sector_cache_offset;
    const uint64_t cache_end = cache_start + (uint64_t)vol->fat_sector_cache_size;

    return entry_start >= cache_start && entry_start + FAT32_ENTRY_SIZE <= cache_end;
}

static int checked_fat_entry_location(const Fat32Volume *vol, uint32_t cluster, unsigned fat_index, uint64_t *byte_offset, size_t *entry_offset)
{
    if (vol == 0 || byte_offset == 0 || entry_offset == 0)
    {
        return -1;
    }

    // Data clusters start at 2.  A validated volume has cluster_count usable
    // data clusters, so the highest legal data cluster number is count + 1.
    if (cluster < 2 || (uint64_t)cluster > (uint64_t)vol->cluster_count + 1u)
    {
        return -1;
    }

    if (fat_index >= vol->fat_count)
    {
        return -1;
    }

    const uint64_t fat_entry_count = (uint64_t)vol->fat_size_sectors * FAT32_SECTOR_SIZE / FAT32_ENTRY_SIZE;
    const uint64_t fat_offset = (uint64_t)cluster * FAT32_ENTRY_SIZE;

    if ((uint64_t)cluster >= fat_entry_count)
    {
        return -1;
    }

    const uint64_t fat_sector_index = fat_offset / FAT32_SECTOR_SIZE;
    const uint64_t sector_number = (uint64_t)vol->reserved_sector_count + (uint64_t)fat_index * (uint64_t)vol->fat_size_sectors + fat_sector_index;
    const uint64_t fat_end = (uint64_t)vol->reserved_sector_count + (uint64_t)(fat_index + 1u) * (uint64_t)vol->fat_size_sectors;

    if (sector_number >= fat_end || fat_end > vol->total_sectors)
    {
        return -1;
    }

    *byte_offset = sector_number * FAT32_SECTOR_SIZE;
    *entry_offset = (size_t)(fat_offset % FAT32_SECTOR_SIZE);
    return 0;
}

static int is_data_cluster(const Fat32Volume *vol, uint32_t cluster)
{
    return vol != 0 && cluster >= 2 && (uint64_t)cluster <= (uint64_t)vol->cluster_count + 1u;
}

static int zero_cluster(const Fat32Volume *vol, uint32_t cluster)
{
    uint8_t zero[FAT32_SECTOR_SIZE];
    uint32_t first_sector;

    if (fat32_first_sector_of_cluster(vol, cluster, &first_sector) != 0)
    {
        return -1;
    }

    memset(zero, 0, sizeof(zero));

    for (uint32_t sector_index = 0; sector_index < vol->sectors_per_cluster; sector_index++)
    {
        const uint64_t byte_offset = ((uint64_t)first_sector + sector_index) * FAT32_SECTOR_SIZE;

        if (fat32_write_bytes(vol, zero, byte_offset, sizeof(zero)) != sizeof(zero))
        {
            return -1;
        }
    }

    return 0;
}

static void mark_cluster_allocated(Fat32Volume *vol, uint32_t cluster)
{
    if (vol->free_cluster_count != FAT32_UNKNOWN_COUNT && vol->free_cluster_count > 0)
    {
        vol->free_cluster_count--;
    }

    const uint32_t next = cluster + 1u;
    vol->next_free_cluster = is_data_cluster(vol, next) ? next : FAT32_UNKNOWN_COUNT;
}

static void mark_cluster_freed(Fat32Volume *vol, uint32_t cluster)
{
    if (vol->free_cluster_count != FAT32_UNKNOWN_COUNT && vol->free_cluster_count < vol->cluster_count)
    {
        vol->free_cluster_count++;
    }

    if (vol->next_free_cluster == FAT32_UNKNOWN_COUNT || cluster < vol->next_free_cluster)
    {
        vol->next_free_cluster = cluster;
    }
}

int fat32_is_end_of_chain(uint32_t value)
{
    return (value & FAT32_ENTRY_MASK) >= FAT32_EOC_MIN;
}

int fat32_is_bad_cluster(uint32_t value)
{
    return (value & FAT32_ENTRY_MASK) == FAT32_BAD_CLUSTER;
}

/**
 * @brief Follow one FAT link and batch further consecutive links in the same cache window.
 * @param vol Mounted volume whose active FAT supplies the links. The cache may be refilled.
 * @param cluster First data cluster to inspect.
 * @param limit Maximum number of links to follow, at least one.
 * @param[out] next_cluster Masked value of the last link. The caller must check for markers.
 * @return Number of links followed, or -1 on invalid input or read failure.
 *
 * A single link may lead to a fragment, an end marker or an invalid value.
 * For a longer run, each link advances the physical cluster number by one.
 */
int fat32_read_fat_run(const Fat32Volume *vol, uint32_t cluster, uint32_t limit, uint32_t *next_cluster)
{
    uint64_t byte_offset;
    size_t entry_offset;
    size_t cache_offset;

    if (vol == 0 || next_cluster == 0 || limit == 0)
    {
        return -1;
    }

    if (checked_fat_entry_location(vol, cluster, vol->active_fat, &byte_offset, &entry_offset) != 0)
    {
        return -1;
    }

    // A single disk transfer can fill the cache. Cap the last window at
    // the end of this FAT copy so a walk cannot enter the next copy.
    Fat32Volume *cache = (Fat32Volume *)vol;

    if (!fat_cache_contains(cache, vol->active_fat, byte_offset, entry_offset))
    {
        uint64_t fat_end_offset;
        size_t cache_read_size;

        if (checked_fat_copy_end_offset(vol, vol->active_fat, &fat_end_offset) != 0 || byte_offset >= fat_end_offset)
        {
            return -1;
        }

        const uint64_t remaining = fat_end_offset - byte_offset;
        cache_read_size = remaining < FAT32_FAT_CACHE_SIZE ? (size_t)remaining : FAT32_FAT_CACHE_SIZE;

        cache->fat_sector_cache_valid = 0;
        if (fat32_read_bytes(vol, cache->fat_sector_cache, byte_offset, cache_read_size) != cache_read_size)
        {
            return -1;
        }

        cache->fat_sector_cache_valid = 1;
        cache->fat_sector_cache_fat_index = vol->active_fat;
        cache->fat_sector_cache_offset = byte_offset;
        cache->fat_sector_cache_size = cache_read_size;
    }

    cache_offset = (size_t)((byte_offset + entry_offset) - cache->fat_sector_cache_offset);
    const uint8_t *entries = &cache->fat_sector_cache[cache_offset];
    *next_cluster = get_le32(entries) & FAT32_ENTRY_MASK;

    if (limit == 1 || *next_cluster != cluster + 1u)
    {
        return 1;
    }

    // A far seek through an archive can visit millions of entries in a
    // non-preemptible syscall. Check every link, but pay for the cache lookup
    // and FAT geometry checks just once per window. Stop before a fragment
    // so the caller can remember the exact end of the contiguous prefix.
    const size_t available = (cache->fat_sector_cache_size - cache_offset) / FAT32_ENTRY_SIZE;
    const uint32_t remaining = vol->cluster_count - (cluster - 1u);

    if (limit > available)
    {
        limit = (uint32_t)available;
    }

    if (limit > remaining)
    {
        limit = remaining;
    }

    uint32_t links = 1;

    while (links < limit && (get_le32(&entries[links * FAT32_ENTRY_SIZE]) & FAT32_ENTRY_MASK) == cluster + links + 1u)
    {
        links++;
    }

    *next_cluster = cluster + links;
    return (int)links;
}

/**
 * @brief Read one masked FAT entry, including free, bad and end-of-chain markers.
 * @return Zero on success, or -1 if the slot cannot be located or read.
 */
int fat32_read_fat_entry(const Fat32Volume *vol, uint32_t cluster, uint32_t *next_cluster)
{
    return fat32_read_fat_run(vol, cluster, 1, next_cluster) == 1 ? 0 : -1;
}

/**
 * @brief Update one FAT link and any cached copy of the written entry.
 * @param vol Volume selecting mirrored writes or a single active FAT.
 * @param cluster Data cluster whose outgoing link changes.
 * @param value New link or marker. Only its low 28 bits are stored.
 * @return Zero on success, or -1 on error. Earlier mirrored writes may already be visible.
 */
int fat32_write_fat_entry(const Fat32Volume *vol, uint32_t cluster, uint32_t value)
{
    if (vol == 0)
    {
        return -1;
    }

    const unsigned start = vol->mirror_fats == 0 ? vol->active_fat : 0u;
    const unsigned end = vol->mirror_fats == 0 ? start + 1u : vol->fat_count;

    for (unsigned fat_index = start; fat_index < end; fat_index++)
    {
        uint8_t sector[FAT32_SECTOR_SIZE];
        uint64_t byte_offset;
        size_t entry_offset;

        if (checked_fat_entry_location(vol, cluster, fat_index, &byte_offset, &entry_offset) != 0)
        {
            return -1;
        }

        if (fat32_read_bytes(vol, sector, byte_offset, sizeof(sector)) != sizeof(sector))
        {
            return -1;
        }

        // FAT32 stores reserved flags in the high nibble.  Preserve the high bits
        // from each FAT copy separately, because mirrored copies are allowed to
        // carry different reserved-bit values.
        const uint32_t old_value = get_le32(&sector[entry_offset]);
        const uint32_t new_value = (old_value & 0xf0000000u) | (value & FAT32_ENTRY_MASK);
        put_le32(&sector[entry_offset], new_value);

        if (fat32_write_bytes(vol, sector, byte_offset, sizeof(sector)) != sizeof(sector))
        {
            return -1;
        }

        Fat32Volume *cache = (Fat32Volume *)vol;

        if (fat_cache_contains(cache, fat_index, byte_offset, entry_offset))
        {
            const size_t cache_offset = (size_t)((byte_offset + entry_offset) - cache->fat_sector_cache_offset);

            put_le32(&cache->fat_sector_cache[cache_offset], new_value);
        }
    }

    return 0;
}

/**
 * @brief Load optional allocation hints from the primary FSInfo sector.
 * @param[in,out] vol Mounted volume with the appropriate read callback already selected.
 * @return Zero even when the sector is absent or its signatures are invalid,
 *         or -1 for a null volume or failed sector read.
 *
 * A valid signature permits future updates. Each out-of-range hint becomes
 * FAT32_UNKNOWN_COUNT independently, preserving the other hint if usable.
 */
int fat32_load_fsinfo(Fat32Volume *vol)
{
    uint8_t sector[FAT32_SECTOR_SIZE];
    uint64_t byte_offset;

    if (vol == 0)
    {
        return -1;
    }

    vol->fsinfo_valid = 0;
    vol->free_cluster_count = FAT32_UNKNOWN_COUNT;
    vol->next_free_cluster = FAT32_UNKNOWN_COUNT;

    if (vol->fsinfo_sector == 0 || vol->fsinfo_sector >= vol->reserved_sector_count)
    {
        return 0;
    }

    byte_offset = (uint64_t)vol->fsinfo_sector * FAT32_SECTOR_SIZE;

    if (fat32_read_bytes(vol, sector, byte_offset, sizeof(sector)) != sizeof(sector))
    {
        return -1;
    }

    // FSInfo fixes its three signatures at byte offsets 0, 484 and 508.
    // The two 32-bit hints follow the middle signature at 488 and 492.
    if (get_le32(&sector[0]) != FAT32_FSINFO_LEAD_SIG || get_le32(&sector[484]) != FAT32_FSINFO_STRUCT_SIG ||
        get_le32(&sector[508]) != FAT32_FSINFO_TRAIL_SIG)
    {
        return 0;
    }

    vol->fsinfo_valid = 1;
    vol->free_cluster_count = get_le32(&sector[488]);
    vol->next_free_cluster = get_le32(&sector[492]);

    if (vol->free_cluster_count != FAT32_UNKNOWN_COUNT && vol->free_cluster_count > vol->cluster_count)
    {
        vol->free_cluster_count = FAT32_UNKNOWN_COUNT;
    }

    if (vol->next_free_cluster != FAT32_UNKNOWN_COUNT && !is_data_cluster(vol, vol->next_free_cluster))
    {
        vol->next_free_cluster = FAT32_UNKNOWN_COUNT;
    }

    return 0;
}

/**
 * @brief Write the free count and next candidate to eligible FSInfo copies.
 * @param vol Volume holding the current allocation hints.
 * @return Zero on success or when no copy qualifies, or -1 on invalid input or I/O failure.
 *
 * Check each primary and backup sector independently. Only sectors inside
 * the reserved area with all three signatures may be updated.
 */
int fat32_flush_fsinfo(const Fat32Volume *vol)
{
    if (vol == 0)
    {
        return -1;
    }

    if (!vol->fsinfo_valid)
    {
        return 0;
    }

    const uint32_t sectors[] = {
        vol->fsinfo_sector,
        vol->backup_boot_sector != 0 ? (uint32_t)vol->backup_boot_sector + vol->fsinfo_sector : 0,
    };

    for (size_t i = 0; i < sizeof(sectors) / sizeof(sectors[0]); i++)
    {
        uint8_t sector[FAT32_SECTOR_SIZE];
        uint64_t byte_offset;

        if (sectors[i] == 0 || sectors[i] >= vol->reserved_sector_count)
        {
            continue;
        }

        byte_offset = (uint64_t)sectors[i] * FAT32_SECTOR_SIZE;

        if (fat32_read_bytes(vol, sector, byte_offset, sizeof(sector)) != sizeof(sector))
        {
            return -1;
        }

        if (get_le32(&sector[0]) != FAT32_FSINFO_LEAD_SIG || get_le32(&sector[484]) != FAT32_FSINFO_STRUCT_SIG ||
            get_le32(&sector[508]) != FAT32_FSINFO_TRAIL_SIG)
        {
            continue;
        }

        put_le32(&sector[488], vol->free_cluster_count);
        put_le32(&sector[492], vol->next_free_cluster);

        if (fat32_write_bytes(vol, sector, byte_offset, sizeof(sector)) != sizeof(sector))
        {
            return -1;
        }
    }

    return 0;
}

/**
 * @brief Persist hints after a committed FAT change and disable further updates on error.
 *
 * Reporting allocation failure here would leak the new cluster. Reporting
 * a failed free could leave a live directory entry pointing at freed space.
 */
static void flush_allocation_hints(Fat32Volume *vol)
{
    if (fat32_flush_fsinfo(vol) != 0)
    {
        vol->fsinfo_valid = 0;
#ifdef __PLATFORM_NEMU
        Log("FAT32: cannot update FSInfo on %s, disabling allocation hints", vol->read ? "/sd" : "/");
#endif
    }
}

/**
 * @brief Reserve and zero a free cluster as a standalone chain.
 * @param[in,out] vol Volume whose FAT and allocation hints are updated.
 * @param preferred_after Try its successor first, or pass zero to use the next-free hint.
 * @param[out] out_cluster New cluster on success. The caller links it to any existing chain.
 * @return Zero on success, FAT32_NO_SPACE after a full scan, or -1 on other failures.
 */
int fat32_alloc_cluster(Fat32Volume *vol, uint32_t preferred_after, uint32_t *out_cluster)
{
    uint32_t start;

    if (vol == 0 || out_cluster == 0)
    {
        return -1;
    }

    if (is_data_cluster(vol, preferred_after) && is_data_cluster(vol, preferred_after + 1u))
    {
        start = preferred_after + 1u;
    }
    else if (is_data_cluster(vol, vol->next_free_cluster))
    {
        start = vol->next_free_cluster;
    }
    else
    {
        start = 2;
    }

    for (uint32_t scanned = 0; scanned < vol->cluster_count; scanned++)
    {
        const uint32_t cluster = 2u + ((start - 2u + scanned) % vol->cluster_count);
        uint32_t value;

        if (fat32_read_fat_entry(vol, cluster, &value) != 0)
        {
            return -1;
        }

        if (value != 0)
        {
            continue;
        }

        if (fat32_write_fat_entry(vol, cluster, FAT32_EOC_VALUE) != 0)
        {
            return -1;
        }

        if (zero_cluster(vol, cluster) != 0)
        {
            (void)fat32_write_fat_entry(vol, cluster, 0);
            return -1;
        }

        mark_cluster_allocated(vol, cluster);
        flush_allocation_hints(vol);

        *out_cluster = cluster;
        return 0;
    }

    // Only a full scan proves exhaustion. FSInfo may be missing or stale.
    return FAT32_NO_SPACE;
}

/**
 * @brief Clear links as the chain is traversed and update the free-space hints.
 * @param[in,out] vol Volume owning the chain.
 * @param first_cluster Head of the chain, or zero for an empty file.
 * @return Zero on success, or -1 on a broken chain or I/O error. Clusters
 *         cleared before the failure remain free.
 */
int fat32_free_chain(Fat32Volume *vol, uint32_t first_cluster)
{
    uint32_t cluster = first_cluster;

    if (vol == 0)
    {
        return -1;
    }

    if (first_cluster == 0)
    {
        return 0;
    }

    if (!is_data_cluster(vol, first_cluster))
    {
        return -1;
    }

    for (uint32_t links = 0; links < vol->cluster_count; links++)
    {
        uint32_t next;

        if (fat32_read_fat_entry(vol, cluster, &next) != 0)
        {
            return -1;
        }

        if (fat32_write_fat_entry(vol, cluster, 0) != 0)
        {
            return -1;
        }

        mark_cluster_freed(vol, cluster);

        if (fat32_is_end_of_chain(next))
        {
            flush_allocation_hints(vol);
            return 0;
        }

        if (next == 0 || fat32_is_bad_cluster(next) || !is_data_cluster(vol, next))
        {
            return -1;
        }

        cluster = next & FAT32_ENTRY_MASK;
    }

    return -1;
}
