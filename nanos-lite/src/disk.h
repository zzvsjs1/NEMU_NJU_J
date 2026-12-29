#ifndef NANOS_LITE_DISK_H
#define NANOS_LITE_DISK_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

size_t disk_read(void *buf, size_t offset, size_t len);
size_t disk_write(const void *buf, size_t offset, size_t len);

#ifdef __PLATFORM_NEMU
uint32_t sdcard_init(bool *writable);
size_t sdcard_read(void *buf, uint64_t offset, size_t len);
size_t sdcard_write(const void *buf, uint64_t offset, size_t len);
#endif

#endif
