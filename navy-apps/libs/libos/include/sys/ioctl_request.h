#ifndef NAVY_SYS_IOCTL_REQUEST_H
#define NAVY_SYS_IOCTL_REQUEST_H

/* Navy uses the same 32-bit request layout on every guest ISA and native.
 * Bits 31..30 encode direction from the application's perspective, 29..16
 * the payload size in bytes, 15..8 the group 'N', and 7..0 the request ID.
 * Use the fixed-width payload type here, never the size of its pointer. */
#define NAVY_IOCTL_FIELDS(id, type) (((unsigned long)sizeof(type) << 16) | ('N' << 8) | (id))
#define NAVY_IOCTL_WRITE(id, type) ((1UL << 30) | NAVY_IOCTL_FIELDS(id, type))
#define NAVY_IOCTL_READ(id, type) ((2UL << 30) | NAVY_IOCTL_FIELDS(id, type))

#endif
