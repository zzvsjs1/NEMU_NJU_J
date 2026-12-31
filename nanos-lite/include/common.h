#pragma once

/* Every user programme enters an AM context in its own address space. */
#define HAS_CTE
#define HAS_VME

// #define STRACE

#include <am.h>
#include <klib.h>
#include <klib-macros.h>
#include <debug.h>
#include <inttypes.h>

/*
 * The original Nanos-to-Navy syscall ABI uses two native longs for timeval
 * and timespec. Keep that layout for existing binaries. New ILP32 pthread
 * callers request 64-bit seconds explicitly with the NANOS_TIME64 tag.
 */
typedef long time_t;
typedef long suseconds_t;
typedef long clockid_t;

struct timeval
{
    time_t tv_sec;       /* seconds */
    suseconds_t tv_usec; /* and microseconds */
};

struct timezone
{
    int tz_minuteswest; /* minutes west of Greenwich */
    int tz_dsttime;     /* type of dst correction */
};

struct timespec
{
    time_t tv_sec; /* seconds */
    long tv_nsec;  /* nanoseconds */
};

/* These IDs cross the trap boundary verbatim from Navy's Newlib headers. */
#define CLOCK_REALTIME ((clockid_t)1)
#define CLOCK_MONOTONIC ((clockid_t)4)
