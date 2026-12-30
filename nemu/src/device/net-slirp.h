#pragma once

#include <stddef.h>
#include <stdint.h>

namespace net_slirp
{
// libslirp lends the frame to the callback only for the duration of the call.
// A receiver that queues a frame must copy it before returning.
using Receive = void (*)(const uint8_t *data, size_t length);

// Inbound forwards are independent of guest access to host loopback services.
bool init(Receive receive, bool allow_host_loopback, const char *hostfwd);

// After successful initialisation, both calls run on the emulator thread.
// A reply can arrive synchronously inside input() or later during update().
void input(const uint8_t *frame, int length);
void update();
} // namespace net_slirp
