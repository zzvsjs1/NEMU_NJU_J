#ifndef NANOS_DEVICE_H
#define NANOS_DEVICE_H

#include <stdbool.h>

/* Polling is bounded, including during an input storm. The kernel calls
 * this from its timer and idle paths even when no application reads input. */
void device_poll(void);
bool device_input_pending(int display, bool mouse);
bool device_audio_writable(int group);
/* Non-consuming POLLIN/POLLHUP/POLLERR snapshot of the shared UART receiver. */
int device_serial_events(void);

/* These bracket a focus change, never an ordinary CPU context switch.
 * NWM keeps the physical display while the selected audio group changes. */
void device_capture_foreground_before_switch(void);
void device_note_foreground_switch(void);
void device_release_group(int group, int display);

/* One acquire/release pair per open description. dup and fork share it. */
int audio_acquire(int flags);
void audio_release(void);

#endif
