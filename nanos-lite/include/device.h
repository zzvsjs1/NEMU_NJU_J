#pragma once

#include <stdbool.h>

/* Polling is bounded, including during an input storm. The kernel calls
 * this from its timer and idle paths even when no application reads input. */
void device_poll(void);
bool device_input_pending(int display, bool mouse);
bool device_audio_writable(int group);
/* Non-consuming POLLIN/POLLHUP/POLLERR snapshot of the shared UART receiver. */
int device_serial_events(void);

/* These bracket a change of foreground group, not a CPU context switch. */
void device_capture_foreground_before_switch(void);
void device_note_foreground_switch(void);
void device_release_group(int group);

/* One acquire/release pair per open description. dup and fork share it. */
int audio_acquire(int flags);
void audio_release(void);
