#ifndef NANOS_THREAD_LIMITS_H
#define NANOS_THREAD_LIMITS_H

/* The pthread profile also needs these before including Newlib's headers. */
#define NANOS_THREAD_PAGE_SIZE 4096
#define NANOS_THREAD_STACK_MIN (16 * 1024)
#define NANOS_THREAD_STACK_DEFAULT (64 * 1024)
#define NANOS_THREAD_LIMIT 64

#endif
