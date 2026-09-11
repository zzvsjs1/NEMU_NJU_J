#ifndef NAVY_SYS_MMAN_H
#define NAVY_SYS_MMAN_H

/* Native applications retain their host libc's declarations and flag values. */
#ifdef __ISA_NATIVE__
#include_next <sys/mman.h>
#else
#include <stddef.h>
#include <sys/types.h>

#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4

#define MAP_SHARED 0x01
#define MAP_PRIVATE 0x02
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON MAP_ANONYMOUS
#define MAP_FAILED ((void *)-1)

#define MFD_CLOEXEC 0x01

#ifdef __cplusplus
extern "C" {
#endif

/* Nanos-lite maps memory-backed files; unsupported flags return an error. */
void *mmap(void *address, size_t length, int protection, int flags, int fd, off_t offset);
int munmap(void *address, size_t length);
int memfd_create(const char *name, unsigned int flags);

#ifdef __cplusplus
}
#endif
#endif

#endif
