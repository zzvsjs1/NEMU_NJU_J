#ifndef NAVY_CXX_SYS_DIRENT_H
#define NAVY_CXX_SYS_DIRENT_H

#include <sys/types.h>

/*
 * This platform header is installed into the matching Newlib sysroot before
 * libstdc++ is configured. Both the C++ library and Navy's directory adapter
 * therefore agree on the public record, without importing the legacy libc.
 */
typedef struct navy_directory DIR;

struct dirent
{
    long d_ino;
    off_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[261];
};

#define DT_UNKNOWN 0
#define DT_FIFO 1
#define DT_CHR 2
#define DT_DIR 4
#define DT_BLK 6
#define DT_REG 8
#define DT_LNK 10
#define DT_SOCK 12
#define DT_WHT 14
#define _DIRENT_HAVE_D_TYPE 1

#endif
