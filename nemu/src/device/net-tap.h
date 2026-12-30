#pragma once

#include <stddef.h>
#include <stdint.h>

namespace net_tap
{
// Attach to a persistent Linux TAP. Interface and bridge configuration
// belong to the host administrator, outside the emulator.
bool init(const char *name);

// The CPU thread may submit one complete frame whenever writable() is true.
// update() retries a deferred write and lends each incoming frame to receive.
bool writable();
void input(const uint8_t *frame, size_t length);
void update(void (*receive)(const uint8_t *, size_t));
} // namespace net_tap
