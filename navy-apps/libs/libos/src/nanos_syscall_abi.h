#ifndef NANOS_SYSCALL_ABI_H
#define NANOS_SYSCALL_ABI_H

#include <stdint.h>

/*
 * This header describes the binary records exchanged between Navy's libos and
 * Nanos-lite.  It is intentionally not a copy of newlib's struct stat or struct
 * dirent: libc owns its public structures, while the kernel owns this small
 * syscall ABI.  That split is similar to Linux UAPI practice and lets a future
 * libc update change its internal layout without forcing Nanos-lite's FS code to
 * know about that layout.
 */

enum
{
    /*
     * FAT32 long-file-name entries can expose 260-character path components.
     * The syscall record stores one terminated component name, not a whole path.
     */
    NANOS_NAME_MAX = 260
};

/* SYS_gettimeofday and ordinary SYS_clock_gettime take a layout tag in
 * argument three. Zero keeps the original pair of native longs. This tag
 * widens only the seconds field to int64_t, followed by one native long
 * in microseconds or nanoseconds respectively, with no trailing padding. */
enum
{
    NANOS_TIME64 = 0x4e430002
};

/*
 * POSIX file type and permission bits.  These numeric values are part of the
 * portable POSIX API surface, so it is reasonable for the Nanos syscall ABI to
 * carry them directly.  libos still performs the final copy into newlib's
 * mode_t field.
 */
enum
{
    NANOS_S_IFMT = 0170000u,
    NANOS_S_IFDIR = 0040000u,
    NANOS_S_IFCHR = 0020000u,
    NANOS_S_IFREG = 0100000u,
    NANOS_S_IFSOCK = 0140000u
};

enum
{
    NANOS_AF_INET = 2,
    NANOS_SOCK_STREAM = 1,
    NANOS_SOCK_DGRAM = 2,
    NANOS_IPPROTO_TCP = 6,
    NANOS_IPPROTO_UDP = 17,
    NANOS_DNS_NAME_MAX = 253 /* Excludes the terminating NUL. */
};

/* Only port and address use network byte order. The family is host order. */
typedef struct
{
    uint16_t family;
    uint16_t port;
    uint32_t address;
    uint8_t zero[8];
} NanosSockAddr4;

/*
 * Small directory-entry type tags.  POSIX readdir() does not require d_type, but
 * carrying it in the Nanos ABI keeps the kernel record useful without tying it
 * to any libc-specific struct dirent extension.
 */
enum
{
    NANOS_DT_UNKNOWN = 0,
    NANOS_DT_REG = 8,
    NANOS_DT_DIR = 4,
    NANOS_DT_CHR = 2
};

typedef struct
{
    int64_t sec;
    int32_t nsec;
    int32_t reserved;
} NanosTimespec;

typedef struct
{
    uint64_t dev;
    uint64_t ino;
    uint32_t mode;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    uint64_t rdev;
    int64_t size;
    NanosTimespec atim;
    NanosTimespec mtim;
    NanosTimespec ctim;
    int64_t blksize;
    int64_t blocks;
} NanosStat;

typedef struct
{
    uint64_t ino;
    int64_t off;
    uint8_t type;
    uint8_t reserved[7];
    char name[NANOS_NAME_MAX + 1];
} NanosDirent;

/*
 * mmap needs six arguments, whilst the AM syscall transport has three argument
 * registers.  A versioned, fixed-width record keeps the request identical on
 * RV32, RV64, x86 and MIPS32 and leaves room to reject incompatible extensions.
 */
enum
{
    NANOS_MMAP_VERSION = 1
};

typedef struct
{
    uint32_t version;
    uint32_t size;
    uint64_t address;
    uint64_t length;
    uint64_t offset;
    int32_t protection;
    int32_t flags;
    int32_t fd;
    int32_t reserved;
} NanosMmapRequest;

#endif
