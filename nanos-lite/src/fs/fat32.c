#include "fat32.h"

#include <stdint.h>
#include <string.h>

#define FAT32_SECTOR_SIZE 512u
#define FAT32_ENTRY_MASK 0x0fffffffu
#define FAT32_RESERVED_CLUSTER_MIN 0x0ffffff0u
#define FAT32_RESERVED_CLUSTER_MAX 0x0ffffff6u
// Match disk.c's 128 KiB bounce buffer when batching contiguous clusters.
#define FAT32_READ_RUN_MAX (128u * 1024u)

static Fat32Volume mounted_volume;
static Fat32Volume sd_volume;
static int mounted;

/** @brief Return the smaller of two byte counts without relying on a libc helper. */
static size_t min_size(size_t a, size_t b)
{
    return a < b ? a : b;
}

/** @brief Convert the mounted FAT32 cluster geometry into a byte count. */
static int cluster_size_bytes(const Fat32Volume *vol, size_t *out)
{
    const uint64_t size = (uint64_t)vol->sectors_per_cluster * FAT32_SECTOR_SIZE;

    if (size == 0 || size > SIZE_MAX)
    {
        return -1;
    }

    *out = (size_t)size;
    return 0;
}

/** @brief Test whether a cluster number names an addressable FAT32 data cluster. */
static int is_data_cluster(const Fat32Volume *vol, uint32_t cluster)
{
    return cluster >= 2 && (uint64_t)cluster <= (uint64_t)vol->cluster_count + 1u;
}

/** @brief Test whether a non-empty regular file may start at this cluster number. */
static int is_valid_file_data_cluster(const Fat32Volume *vol, uint32_t cluster)
{
    // Non-empty files must start at a real data cluster.  FAT values in the
    // reserved, bad, or end-of-chain ranges are not usable cluster numbers even
    // if a malformed BPB claims a very large cluster count.
    if (!is_data_cluster(vol, cluster))
    {
        return 0;
    }

    if (cluster >= FAT32_RESERVED_CLUSTER_MIN || fat32_is_bad_cluster(cluster) || fat32_is_end_of_chain(cluster))
    {
        return 0;
    }

    return 1;
}

/** @brief Reject FAT chain values that cannot be followed to another data cluster. */
static int is_unusable_chain_value(const Fat32Volume *vol, uint32_t cluster)
{
    const uint32_t value = cluster & FAT32_ENTRY_MASK;

    if (value == 0 || fat32_is_bad_cluster(value) || fat32_is_end_of_chain(value))
    {
        return 1;
    }

    if (value >= FAT32_RESERVED_CLUSTER_MIN && value <= FAT32_RESERVED_CLUSTER_MAX)
    {
        return 1;
    }

    return !is_data_cluster(vol, value);
}

/** @brief Round a file byte length up to the number of clusters that must remain linked. */
static uint32_t clusters_for_file_size(size_t file_size, size_t cluster_size)
{
    if (file_size == 0 || cluster_size == 0)
    {
        return 0;
    }

    const size_t clusters = 1u + (file_size - 1u) / cluster_size;
    return clusters > UINT32_MAX ? UINT32_MAX : (uint32_t)clusters;
}

/**
 * @brief Extend the file's verified prefix if the latest run continues it.
 * @param[in,out] file File whose prefix starts at first_cluster.
 * @param cluster_index Zero-based file index reached after following the links.
 * @param cluster Physical cluster at that index.
 * @param links Number of FAT links just followed.
 */
static void remember_contiguous_run(Fat32File *file, uint32_t cluster_index, uint32_t cluster, uint32_t links)
{
    if (file == 0 || file->first_cluster == 0)
    {
        return;
    }

    // The run must start at the previous tail and finish at the expected
    // physical cluster. A single FAT link can jump to a fragment.
    if (file->contiguous_cluster_count + links == cluster_index + 1u && (uint64_t)cluster == (uint64_t)file->first_cluster + cluster_index)
    {
        file->contiguous_cluster_count = cluster_index + 1u;
    }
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

/**
 * @brief Resolve an existing file cluster without allocating or extending the chain.
 * @param[in,out] file Open file with a verified prefix and a cached seek position.
 * @param cluster_index Zero-based cluster index within the file.
 * @param[out] out_cluster Physical data cluster reached on success.
 * @return Zero on success, or -1 if the requested index cannot be reached.
 */
static int seek_cluster(Fat32File *file, uint32_t cluster_index, uint32_t *out_cluster)
{
    uint32_t cluster = file->first_cluster;
    uint32_t index = 0;

    if (!is_data_cluster(file->volume, cluster))
    {
        return -1;
    }

    if (file->contiguous_cluster_count > cluster_index)
    {
        const uint64_t direct_cluster = (uint64_t)file->first_cluster + cluster_index;

        if (direct_cluster > UINT32_MAX || !is_data_cluster(file->volume, (uint32_t)direct_cluster))
        {
            return -1;
        }

        file->cached_cluster_index = cluster_index;
        file->cached_cluster = (uint32_t)direct_cluster;
        *out_cluster = (uint32_t)direct_cluster;
        return 0;
    }

    if (file->contiguous_cluster_count > 0)
    {
        const uint32_t prefix_last_index = file->contiguous_cluster_count - 1u;
        const uint64_t prefix_last_cluster = (uint64_t)file->first_cluster + prefix_last_index;

        if (prefix_last_cluster <= UINT32_MAX && is_data_cluster(file->volume, (uint32_t)prefix_last_cluster))
        {
            cluster = (uint32_t)prefix_last_cluster;
            index = prefix_last_index;
        }
    }

    // Reads commonly advance forwards.  Reusing the cached point keeps repeated
    // small reads from restarting at the first cluster every time.
    if (file->cached_cluster != 0 && file->cached_cluster_index <= cluster_index && file->cached_cluster_index > index &&
        is_data_cluster(file->volume, file->cached_cluster))
    {
        cluster = file->cached_cluster;
        index = file->cached_cluster_index;
    }

    while (index < cluster_index)
    {
        uint32_t next_cluster;

        const int links = fat32_read_fat_run(file->volume, cluster, cluster_index - index, &next_cluster);

        if (links < 1 || is_unusable_chain_value(file->volume, next_cluster))
        {
            return -1;
        }

        cluster = next_cluster;
        index += (uint32_t)links;
        remember_contiguous_run(file, index, cluster, (uint32_t)links);
    }

    file->cached_cluster_index = index;
    file->cached_cluster = cluster;
    *out_cluster = cluster;
    return 0;
}

static int allocate_file_cluster(Fat32File *file, uint32_t after, uint32_t *cluster)
{
    const int result = fat32_alloc_cluster(file->volume, after, cluster);
    file->no_space = result == FAT32_NO_SPACE;
    return result;
}

/** @brief Ensure a logical cluster exists, allocating and linking new clusters as needed. */
static int ensure_cluster(Fat32File *file, uint32_t cluster_index, uint32_t *out_cluster)
{
    uint32_t cluster;
    uint32_t index = 0;

    if (file->first_cluster == 0)
    {
        if (allocate_file_cluster(file, 0, &cluster) != 0)
        {
            return -1;
        }

        file->first_cluster = cluster;
        file->cached_cluster_index = 0;
        file->cached_cluster = cluster;
        file->contiguous_cluster_count = 1;
    }

    cluster = file->first_cluster;

    if (!is_data_cluster(file->volume, cluster))
    {
        return -1;
    }

    if (file->contiguous_cluster_count > cluster_index)
    {
        const uint64_t direct_cluster = (uint64_t)file->first_cluster + cluster_index;

        if (direct_cluster > UINT32_MAX || !is_data_cluster(file->volume, (uint32_t)direct_cluster))
        {
            return -1;
        }

        file->cached_cluster_index = cluster_index;
        file->cached_cluster = (uint32_t)direct_cluster;
        *out_cluster = (uint32_t)direct_cluster;
        return 0;
    }

    if (file->contiguous_cluster_count > 0)
    {
        const uint32_t prefix_last_index = file->contiguous_cluster_count - 1u;
        const uint64_t prefix_last_cluster = (uint64_t)file->first_cluster + prefix_last_index;

        if (prefix_last_cluster <= UINT32_MAX && is_data_cluster(file->volume, (uint32_t)prefix_last_cluster))
        {
            cluster = (uint32_t)prefix_last_cluster;
            index = prefix_last_index;
        }
    }

    if (file->cached_cluster != 0 && file->cached_cluster_index <= cluster_index && file->cached_cluster_index > index &&
        is_data_cluster(file->volume, file->cached_cluster))
    {
        cluster = file->cached_cluster;
        index = file->cached_cluster_index;
    }

    while (index < cluster_index)
    {
        uint32_t next_cluster;

        if (fat32_read_fat_entry(file->volume, cluster, &next_cluster) != 0)
        {
            return -1;
        }

        if (fat32_is_end_of_chain(next_cluster))
        {
            uint32_t new_cluster;

            if (allocate_file_cluster(file, cluster, &new_cluster) != 0)
            {
                return -1;
            }

            if (fat32_write_fat_entry(file->volume, cluster, new_cluster) != 0)
            {
                (void)fat32_free_chain(file->volume, new_cluster);
                return -1;
            }

            next_cluster = new_cluster;
        }
        else if (is_unusable_chain_value(file->volume, next_cluster))
        {
            return -1;
        }

        cluster = next_cluster & FAT32_ENTRY_MASK;
        index++;
        remember_contiguous_run(file, index, cluster, 1);
    }

    file->cached_cluster_index = index;
    file->cached_cluster = cluster;
    *out_cluster = cluster;
    return 0;
}

/**
 * @brief Verify at most the first read run when opening a file.
 *
 * Walking a large archive in a non-pre-emptible syscall can stall other
 * groups. A fragment or failed lookup stops discovery at the last known
 * cluster. Later seeks and reads can extend this prefix on demand.
 */
static void discover_contiguous_prefix(Fat32File *file)
{
    size_t cluster_size;
    uint32_t total_clusters;
    uint32_t cluster;

    if (file == 0 || file->first_cluster == 0 || file->size == 0)
    {
        return;
    }

    if (cluster_size_bytes(file->volume, &cluster_size) != 0)
    {
        return;
    }

    total_clusters = clusters_for_file_size(min_size(file->size, FAT32_READ_RUN_MAX), cluster_size);

    if (total_clusters == 0)
    {
        return;
    }

    file->contiguous_cluster_count = 1;
    cluster = file->first_cluster;

    while (file->contiguous_cluster_count < total_clusters)
    {
        uint32_t next_cluster;

        const uint32_t remaining = total_clusters - file->contiguous_cluster_count;
        const int links = fat32_read_fat_run(file->volume, cluster, remaining, &next_cluster);

        if (links < 1 || is_unusable_chain_value(file->volume, next_cluster) || next_cluster != cluster + (uint32_t)links)
        {
            break;
        }

        cluster = next_cluster;
        file->contiguous_cluster_count += (uint32_t)links;
    }

    file->cached_cluster_index = file->contiguous_cluster_count - 1u;
    file->cached_cluster = cluster;
}

/**
 * @brief Plan a single bounded disk read across consecutive physical clusters.
 * @param[in,out] file File whose verified prefix can grow during the scan.
 * @param cluster_index Zero-based file index of the first cluster.
 * @param cluster Physical cluster already resolved for that index.
 * @param offset_in_cluster Byte offset of the first requested byte within the cluster.
 * @param cluster_size Bytes per cluster.
 * @param remaining Request length in bytes, already limited to the file size.
 * @param[out] out_len Bytes to read, capped at FAT32_READ_RUN_MAX.
 * @param[out] out_last_index File index containing the final byte of the run.
 * @param[out] out_last_cluster Corresponding physical cluster.
 * @return Zero for a non-empty run, or -1 for an invalid starting range.
 *         A fragment or failed lookup ends the run at the last verified byte.
 */
static int build_read_run(Fat32File *file, uint32_t cluster_index, uint32_t cluster, size_t offset_in_cluster, size_t cluster_size, size_t remaining,
                          size_t *out_len, uint32_t *out_last_index, uint32_t *out_last_cluster)
{
    const size_t limit = min_size(remaining, (size_t)FAT32_READ_RUN_MAX);
    uint32_t current_index = cluster_index;
    uint32_t current_cluster = cluster;
    size_t cluster_offset = offset_in_cluster;
    size_t run_len = 0;

    if (limit == 0 || cluster_size == 0 || offset_in_cluster >= cluster_size)
    {
        return -1;
    }

    while (run_len < limit)
    {
        const size_t cluster_left = cluster_size - cluster_offset;
        const size_t chunk = min_size(cluster_left, limit - run_len);

        run_len += chunk;

        if (chunk < cluster_left || run_len == limit)
        {
            break;
        }

        if (file->contiguous_cluster_count > current_index + 1u)
        {
            current_index++;
            current_cluster++;
            cluster_offset = 0;
            continue;
        }

        uint32_t next_cluster;

        if (fat32_read_fat_entry(file->volume, current_cluster, &next_cluster) != 0)
        {
            break;
        }

        if (is_unusable_chain_value(file->volume, next_cluster))
        {
            break;
        }

        next_cluster &= FAT32_ENTRY_MASK;

        if ((uint64_t)next_cluster != (uint64_t)current_cluster + 1u)
        {
            break;
        }

        current_index++;
        current_cluster = next_cluster;
        remember_contiguous_run(file, current_index, current_cluster, 1);
        cluster_offset = 0;
    }

    *out_len = run_len;
    *out_last_index = current_index;
    *out_last_cluster = current_cluster;
    return run_len > 0 ? 0 : -1;
}

/**
 * @brief Persist a file's first cluster and size while preserving the rest of its short entry.
 * @param file Open file retaining the byte offset of the owning directory slot.
 * @return Zero on success, or -1 for a missing slot offset or incomplete I/O.
 */
static int update_dir_entry(const Fat32File *file)
{
    uint8_t entry[32];
    const uint64_t offset = file->dir_entry_offset;
    if (!offset || fat32_read_bytes(file->volume, entry, offset, sizeof(entry)) != sizeof(entry))
    {
        return -1;
    }

    // DIR_FstClusHI and DIR_FstClusLO straddle the write timestamp at
    // bytes 22..25. DIR_FileSize occupies the final four bytes.
    put_le16(&entry[20], (uint16_t)(file->first_cluster >> 16));
    put_le16(&entry[26], (uint16_t)file->first_cluster);
    put_le32(&entry[28], file->size);

    if (fat32_write_bytes(file->volume, entry, offset, sizeof(entry)) != sizeof(entry))
    {
        return -1;
    }

    return 0;
}

/**
 * @brief Write one cluster range at a time. Both backing devices preserve the
 * untouched bytes of partial sectors and return the committed byte count.
 */
static size_t write_bytes(Fat32File *file, size_t offset, const void *buf, size_t len)
{
    const uint8_t *src = (const uint8_t *)buf;
    size_t cluster_size;
    size_t copied = 0;

    if (cluster_size_bytes(file->volume, &cluster_size) != 0)
    {
        return 0;
    }

    while (copied < len)
    {
        const uint32_t cluster_index = (uint32_t)(offset / cluster_size);
        const size_t in_cluster = offset % cluster_size;
        uint32_t cluster, first_sector;

        if (ensure_cluster(file, cluster_index, &cluster) != 0 ||
            fat32_first_sector_of_cluster(file->volume, cluster, &first_sector) != 0)
        {
            break;
        }

        const uint64_t byte_offset = (uint64_t)first_sector * FAT32_SECTOR_SIZE + in_cluster;
        const size_t chunk = min_size(len - copied, cluster_size - in_cluster);
        const size_t wrote = fat32_write_bytes(file->volume, src + copied, byte_offset, chunk);
        copied += wrote;
        offset += wrote;
        if (wrote != chunk)
            break;
    }

    if (copied > 0 && offset > file->size)
        file->size = (uint32_t)offset;

    return copied;
}

/**
 * @brief Write zero bytes through the normal allocation path so sparse POSIX growth
 * exposes deterministic zero-filled data.
 */
static size_t zero_fill_gap(Fat32File *file, size_t offset, size_t len)
{
    uint8_t zero[FAT32_SECTOR_SIZE];
    size_t done = 0;

    memset(zero, 0, sizeof(zero));

    while (done < len)
    {
        const size_t chunk = min_size(sizeof(zero), len - done);
        const size_t wrote = write_bytes(file, offset + done, zero, chunk);

        done += wrote;

        if (wrote != chunk)
        {
            break;
        }
    }

    return done;
}

/** @brief Populate an opened-file state object from a resolved FAT32 directory entry. */
static int open_from_dir_entry(Fat32Volume *vol, const Fat32DirEntry *entry, Fat32File *out)
{
    memset(out, 0, sizeof(*out));
    out->volume = vol;
    out->attr = entry->attr;
    out->first_cluster = entry->first_cluster;
    out->size = entry->size;
    out->dir_entry_offset = entry->dir_entry_offset;

    if (entry->size != 0)
    {
        if (!is_valid_file_data_cluster(vol, entry->first_cluster))
        {
            return -1;
        }

        out->contiguous_cluster_count = 1;
        out->cached_cluster = entry->first_cluster;
        discover_contiguous_prefix(out);
    }

    return 0;
}

/** @brief Mount the FAT32 backend once and keep its parsed BPB/FSInfo state cached. */
int fat32_backend_init(void)
{
    if (mounted)
    {
        return 0;
    }

    if (fat32_mount_from_disk(FAT32_SECTOR_SIZE, &mounted_volume) != 0)
    {
        return -1;
    }

    mounted = 1;
    return 0;
}

/**
 * @brief Only publish a card whose entire volume fits the backing image. Bind
 * both callbacks before reading allocation hints, so even a failed mount
 * cannot use the system disk's FSInfo. Mounts last for the whole boot.
 */
int fat32_backend_mount_sd(Fat32Read read, Fat32Write write, uint32_t sectors)
{
    uint8_t boot[FAT32_SECTOR_SIZE];
    if (!mounted || sd_volume.read || !read || !sectors || read(boot, 0, sizeof(boot)) != sizeof(boot))
        return -1;

    if (fat32_parse_bpb(boot, sizeof(boot), &sd_volume) != 0 || sd_volume.total_sectors > sectors)
        return -1;

    sd_volume.read = read;
    sd_volume.write = write;
    if (write && fat32_load_fsinfo(&sd_volume) != 0)
    {
        sd_volume.read = NULL;
        sd_volume.write = NULL;
        return -1;
    }

    return 0;
}

static int sd_component(const char *name)
{
    return (name[0] == 's' || name[0] == 'S') && (name[1] == 'd' || name[1] == 'D') && (name[2] == '/' || !name[2]);
}

/**
 * @brief Match a complete FAT path component, including root aliases such as
 * //./SD. Keep /sd-save and other similarly named system files on disk.
 */
static const char *sd_path(const char *path)
{
    if (!sd_volume.read || !path || *path != '/')
        return 0;

    while (*path == '/')
    {
        path++;
        if (path[0] == '.' && path[1] == '/')
            path++;
        else if (path[0] == '.' && path[1] == '.' && path[2] == '/')
            path += 2;
    }

    if (!sd_component(path))
        return 0;

    return path[2] ? path + 2 : "/";
}

const Fat32Volume *fat32_backend_sd_volume(const char *path)
{
    return sd_path(path) ? &sd_volume : NULL;
}

static Fat32Volume *resolve_volume(const char **path)
{
    const char *relative = sd_path(*path);
    if (!relative)
        return &mounted_volume;

    *path = relative;
    return &sd_volume;
}

/**
 * @brief Resolve before mutation, including paths that do not yet exist. The
 * mount point itself has no backing directory entry to change.
 */
static Fat32Volume *writable_volume(const char **path)
{
    if (!*path || fat32_backend_init() != 0)
        return NULL;

    Fat32Volume *vol = resolve_volume(path);
    if (fat32_read_only(vol) || strcmp(*path, "/") == 0)
        return NULL;

    return vol;
}

/** @brief Open an existing FAT32 regular file by path. */
int fat32_backend_open(const char *path, Fat32File *out)
{
    Fat32DirEntry entry;

    if (path == 0 || out == 0)
    {
        return -1;
    }

    if (fat32_backend_init() != 0)
    {
        return -1;
    }

    Fat32Volume *vol = resolve_volume(&path);
    if (fat32_lookup_path(vol, path, &entry) != 0)
    {
        return -1;
    }

    if ((entry.attr & FAT32_ATTR_DIRECTORY) != 0)
    {
        return -1;
    }

    return open_from_dir_entry(vol, &entry, out);
}

/** @brief Resolve metadata for a FAT32 path without requiring it to be a regular file. */
int fat32_backend_lookup(const char *path, Fat32DirEntry *out)
{
    if (path == 0 || out == 0)
    {
        return -1;
    }

    if (fat32_backend_init() != 0)
    {
        return -1;
    }

    const Fat32Volume *vol = resolve_volume(&path);
    return fat32_lookup_path(vol, path, out);
}

/** @brief Create a new empty regular file and return it as an opened FAT32 file. */
int fat32_backend_create(const char *path, Fat32File *out)
{
    Fat32DirEntry entry;

    Fat32Volume *vol = writable_volume(&path);
    if (!vol || !out)
        return -1;

    int result = fat32_create_path(vol, path, FAT32_ATTR_ARCHIVE, &entry);
    if (result != 0)
        return result;

    return open_from_dir_entry(vol, &entry, out);
}

/** @brief Open a FAT32 directory for visible-entry iteration. */
int fat32_backend_opendir(const char *path, Fat32Dir *out)
{
    if (path == 0 || out == 0)
    {
        return -1;
    }

    if (fat32_backend_init() != 0)
    {
        return -1;
    }

    const Fat32Volume *vol = resolve_volume(&path);
    return fat32_opendir_path(vol, path, out);
}

/** @brief Return the next visible entry from an opened FAT32 directory. */
int fat32_backend_readdir(Fat32Dir *dir, Fat32Dirent *out)
{
    if (!dir || !out || !dir->volume)
    {
        return -1;
    }

    if (!sd_volume.read || dir->volume != &mounted_volume || dir->first_cluster != mounted_volume.root_cluster)
        return fat32_readdir(dir->volume, dir, out);

    // Slot zero is the virtual mount point. Shift real slot offsets by one
    // so rewinding to zero also rewinds the mount, without editing the disk.
    if (dir->next_entry_index == 0)
    {
        strcpy(out->name, "sd");
        out->entry = (Fat32DirEntry){.attr = FAT32_ATTR_DIRECTORY, .first_cluster = sd_volume.root_cluster};
        dir->next_entry_index++;
        return 1;
    }

    int result;
    dir->next_entry_index--;
    do
    {
        result = fat32_readdir(dir->volume, dir, out);
    } while (result == 1 && sd_component(out->name));
    dir->next_entry_index++;
    return result;
}

/** @brief Create a FAT32 directory, including its dot and dotdot entries. */
int fat32_backend_mkdir(const char *path)
{
    Fat32Volume *vol = writable_volume(&path);
    return vol ? fat32_create_path(vol, path, FAT32_ATTR_DIRECTORY, 0) : -1;
}

/** @brief Remove a regular FAT32 file and free its cluster chain. */
int fat32_backend_unlink(const char *path)
{
    Fat32Volume *vol = writable_volume(&path);
    return vol ? fat32_unlink_path(vol, path) : -1;
}

/** @brief Remove an empty FAT32 directory and free its cluster chain. */
int fat32_backend_rmdir(const char *path)
{
    Fat32Volume *vol = writable_volume(&path);
    return vol ? fat32_rmdir_path(vol, path) : -1;
}

/**
 * @brief Rename a FAT32 entry. Regular files may move between directories.
 * Directory renames stay inside one parent to preserve their dotdot entries.
 */
int fat32_backend_rename(const char *old_path, const char *new_path)
{
    Fat32Volume *vol = writable_volume(&old_path);
    if (!vol || writable_volume(&new_path) != vol)
        return -1;

    return fat32_rename_path(vol, old_path, new_path);
}

#ifdef FAT32_HOST_TEST
/** @brief Return the mounted volume for white-box host tests. */
const Fat32Volume *fat32_backend_volume(void)
{
    return mounted ? &mounted_volume : 0;
}
#endif

/**
 * @brief Resize a FAT32 file to a shorter size, freeing any tail clusters past the
 * cluster that contains the new end of file.
 */
static int shrink_file(Fat32File *file, uint32_t size)
{
    size_t cluster_size;
    const uint32_t old_first_cluster = file->first_cluster;
    uint32_t keep_clusters;

    if (cluster_size_bytes(file->volume, &cluster_size) != 0)
    {
        return -1;
    }

    keep_clusters = clusters_for_file_size(size, cluster_size);

    if (keep_clusters == 0)
    {
        if (old_first_cluster != 0 && fat32_free_chain(file->volume, old_first_cluster) != 0)
        {
            return -1;
        }

        file->first_cluster = 0;
        file->cached_cluster = 0;
        file->cached_cluster_index = 0;
        file->contiguous_cluster_count = 0;
    }
    else
    {
        uint32_t last_kept;
        uint32_t first_freed;

        if (seek_cluster(file, keep_clusters - 1u, &last_kept) != 0)
        {
            return -1;
        }

        if (fat32_read_fat_entry(file->volume, last_kept, &first_freed) != 0)
        {
            return -1;
        }

        if (fat32_write_fat_entry(file->volume, last_kept, FAT32_ENTRY_MASK) != 0)
        {
            return -1;
        }

        if (!fat32_is_end_of_chain(first_freed))
        {
            first_freed &= FAT32_ENTRY_MASK;

            if (is_data_cluster(file->volume, first_freed) && fat32_free_chain(file->volume, first_freed) != 0)
            {
                return -1;
            }
        }

        file->cached_cluster_index = keep_clusters - 1u;
        file->cached_cluster = last_kept;

        if (file->contiguous_cluster_count > keep_clusters)
        {
            file->contiguous_cluster_count = keep_clusters;
        }
    }

    file->size = size;
    return 0;
}

/**
 * @brief Read a file range in batches of physically consecutive clusters.
 * @param[in,out] file Open file whose chain position is cached between reads.
 * @param offset Starting byte offset relative to the file.
 * @param[out] buf Destination with room for len bytes.
 * @param len Maximum number of bytes requested.
 * @return Bytes copied before EOF or the first error. Zero can also indicate invalid input.
 */
size_t fat32_backend_read(Fat32File *file, size_t offset, void *buf, size_t len)
{
    uint8_t *dst = (uint8_t *)buf;
    size_t cluster_size;
    size_t remaining;
    size_t copied = 0;

    if (file == 0 || buf == 0 || len == 0)
    {
        return 0;
    }

    if (file->volume == 0 || file->size == 0 || offset >= file->size)
    {
        return 0;
    }

    if (cluster_size_bytes(file->volume, &cluster_size) != 0)
    {
        return 0;
    }

    remaining = min_size(len, (size_t)file->size - offset);

    while (remaining > 0)
    {
        const uint32_t cluster_index = (uint32_t)(offset / cluster_size);
        const size_t offset_in_cluster = offset % cluster_size;
        uint32_t cluster;
        uint32_t first_sector;
        uint32_t last_cluster_index;
        uint32_t last_cluster;
        size_t run_len;

        if (cluster_index != offset / cluster_size)
        {
            break;
        }

        if (seek_cluster(file, cluster_index, &cluster) != 0)
        {
            break;
        }

        if (fat32_first_sector_of_cluster(file->volume, cluster, &first_sector) != 0)
        {
            break;
        }

        const uint64_t byte_offset = (uint64_t)first_sector * FAT32_SECTOR_SIZE + offset_in_cluster;

        if (build_read_run(file, cluster_index, cluster, offset_in_cluster, cluster_size, remaining, &run_len, &last_cluster_index, &last_cluster) !=
            0)
        {
            break;
        }

        // A short read can stop in an earlier cluster. Update the cached
        // position to the planned end only after transferring the entire run.
        const size_t got = fat32_read_bytes(file->volume, &dst[copied], byte_offset, run_len);
        if (got != run_len)
        {
            return copied + got;
        }

        file->cached_cluster_index = last_cluster_index;
        file->cached_cluster = last_cluster;
        copied += run_len;
        offset += run_len;
        remaining -= run_len;
    }

    return copied;
}

/**
 * @brief Write a file range and persist changes to the first cluster or file size.
 * @param[in,out] file Writable regular file with a backing short entry.
 * @param offset Starting byte offset. A gap beyond EOF is filled with zeros.
 * @param buf Source data.
 * @param len Requested byte count. The resulting size must fit in 32 bits.
 * @return Caller bytes written, excluding gap filling. A failed directory update
 *         returns zero even if file data has already reached the volume.
 */
size_t fat32_backend_write(Fat32File *file, size_t offset, const void *buf, size_t len)
{
    const uint32_t old_first_cluster = file != 0 ? file->first_cluster : 0;
    const uint32_t old_size = file != 0 ? file->size : 0;
    size_t copied;

    if (file == 0 || buf == 0 || len == 0)
    {
        return 0;
    }

    file->no_space = false;
    if (!file->volume || fat32_read_only(file->volume) || (file->attr & FAT32_ATTR_READ_ONLY) != 0 || file->dir_entry_offset == 0)
    {
        return 0;
    }

    if (offset > UINT32_MAX || len > (size_t)UINT32_MAX - offset)
    {
        return 0;
    }

    const size_t gap = offset > old_size ? offset - old_size : 0;
    if (gap && zero_fill_gap(file, old_size, gap) != gap)
        copied = 0;
    else
        copied = write_bytes(file, offset, buf, len);

    if (file->first_cluster != old_first_cluster || file->size != old_size)
    {
        // Filling a gap can use the last free cluster. Do not publish that
        // growth unless at least one byte of the caller's data was saved.
        if (!copied)
        {
            (void)shrink_file(file, old_size);
            return 0;
        }

        if (update_dir_entry(file) != 0)
        {
            return 0;
        }
    }

    return copied;
}

/** @brief Return the current logical size of an opened FAT32 file snapshot. */
size_t fat32_backend_size(const Fat32File *file)
{
    if (file == 0)
    {
        return 0;
    }

    return file->size;
}

/**
 * @brief Resize a FAT32 regular file, freeing tail clusters on shrink and zero-filling
 * newly exposed bytes on growth.
 */
int fat32_backend_truncate(Fat32File *file, uint32_t size)
{
    const uint32_t old_first_cluster = file != 0 ? file->first_cluster : 0;
    const uint32_t old_size = file != 0 ? file->size : 0;

    if (file == 0 || file->dir_entry_offset == 0)
    {
        return -1;
    }

    file->no_space = false;
    if (!file->volume || fat32_read_only(file->volume) || (file->attr & FAT32_ATTR_READ_ONLY) != 0)
    {
        return -1;
    }

    if (size == file->size)
    {
        return 0;
    }

    if (size > file->size)
    {
        const size_t gap = (size_t)size - file->size;

        if (zero_fill_gap(file, file->size, gap) != gap)
        {
            // No new size has been published. Release any clusters already
            // allocated before the failed extension.
            if (file->size != old_size || file->first_cluster != old_first_cluster)
                (void)shrink_file(file, old_size);

            return -1;
        }
    }
    else if (shrink_file(file, size) != 0)
    {
        return -1;
    }

    if (file->first_cluster != old_first_cluster || file->size != old_size)
    {
        return update_dir_entry(file);
    }

    return 0;
}

/** @brief Release an opened FAT32 file snapshot. */
int fat32_backend_close(Fat32File *file)
{
    if (file == 0)
    {
        return -1;
    }

    memset(file, 0, sizeof(*file));
    return 0;
}

#ifdef FAT32_HOST_TEST
/** @brief Clear the cached mounted volume between host-side FAT32 tests. */
void fat32_test_reset_backend(void)
{
    memset(&mounted_volume, 0, sizeof(mounted_volume));
    memset(&sd_volume, 0, sizeof(sd_volume));
    mounted = 0;
}
#endif
