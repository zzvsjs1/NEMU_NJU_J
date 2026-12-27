#ifndef NAVY_SYS_IOCTL_H
#define NAVY_SYS_IOCTL_H

#ifdef __ISA_NATIVE__
#include_next <sys/ioctl.h>
#else
#ifdef __cplusplus
extern "C" {
#endif

int ioctl(int fd, unsigned long request, ...);

#ifdef __cplusplus
}
#endif
#endif

#endif
