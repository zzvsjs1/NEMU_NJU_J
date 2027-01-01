/// @file
/// @brief Foreground device ownership and non-blocking readiness probes.

#pragma once

#include <stdbool.h>

/**
 * @brief Route a bounded batch of keyboard and mouse events.
 *
 * Timer and idle paths call this even when no application reads input,
 * so foreground shortcuts still work under sustained input.
 */
void device_poll(void);

/**
 * @brief Check a group's queued input without polling hardware or removing a record.
 * @param display Foreground slot assigned to the group, which may currently be hidden.
 * @param mouse Select the mouse queue when true or the keyboard queue when false.
 * @return True if the selected queue contains at least one record.
 */
bool device_input_pending(int display, bool mouse);

/** @brief Check whether the group's configured audio stream can accept at least one byte. */
bool device_audio_writable(int group);

/**
 * @brief Sample the UART shared by standard input and /dev/serial without consuming data.
 * @return A mask of POLLIN, POLLHUP and POLLERR. An absent UART reports POLLHUP.
 */
int device_serial_events(void);

/** @brief Save the outgoing group and any screen changes before changing foreground ownership. */
void device_capture_foreground_before_switch(void);

/**
 * @brief Transfer display, input and audio focus after the scheduler changes foreground group.
 * @pre Call device_capture_foreground_before_switch() before updating the foreground group.
 */
void device_note_foreground_switch(void);

/**
 * @brief Discard the group's queued events, stream state and saved display contents.
 * @pre The group still owns its display slot and has closed all audio descriptions.
 */
void device_release_group(int group);

/**
 * @brief Acquire audio for one new open description shared across dup and fork.
 * @return Zero on success or -FS_EINVAL for an invalid group or access mode.
 */
int audio_acquire(int flags);

/** @brief Release one open description and reset the stream on the group's last close. */
void audio_release(void);
