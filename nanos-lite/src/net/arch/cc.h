#ifndef NANOS_LWIP_CC_H
#define NANOS_LWIP_CC_H

#include <klib.h>

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define BYTE_ORDER BIG_ENDIAN
#else
#define BYTE_ORDER LITTLE_ENDIAN
#endif

#define LWIP_NO_UNISTD_H 1
#define LWIP_NO_CTYPE_H 1

#define LWIP_PLATFORM_DIAG(args) printf args
#define LWIP_PLATFORM_ASSERT(message) panic_on(1, message)

uint32_t net_random(void);

#define LWIP_RAND() net_random()

#endif
