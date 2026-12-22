/***************************************************************************
 * Rate feedback for asynchronous USB audio playback.
 *
 * Copyright (C) 2026 by the Rockbox developers
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 ****************************************************************************/

#ifndef USB_AUDIO_FEEDBACK_H
#define USB_AUDIO_FEEDBACK_H

#include <stdbool.h>
#include <stdint.h>

/* The ring holds one group per millisecond of host time. The mixer empties it
 * in bursts of up to 47 groups, so aim the average at the middle of the 127
 * usable groups and leave about 40 on either side. */
#define USB_AUDIO_FEEDBACK_TARGET 63

/* The level is averaged over about 1 s, and an error is worked off in about
 * 8 s. That keeps the bursts out of the loop and the loop well damped. */
#define USB_AUDIO_FEEDBACK_FILTER_SHIFT 10
#define USB_AUDIO_FEEDBACK_GAIN_SHIFT   13

/* Limit of the correction, 1/128 of the rate. It also has to fit the packet
 * size: 96 kHz needs 12.1 samples per microframe and there is room for 13. */
#define USB_AUDIO_FEEDBACK_MAX_ERROR    (64 << 16)

struct usb_audio_feedback_state
{
    int32_t average; /* groups queued, 16.16 */
    bool valid;
};

static inline void usb_audio_feedback_reset(
    struct usb_audio_feedback_state *state)
{
    state->average = 0;
    state->valid = false;
}

/* Call once per received group while the stream is being played. */
static inline void usb_audio_feedback_update(
    struct usb_audio_feedback_state *state, unsigned int groups_queued)
{
    int32_t level = (int32_t)(groups_queued << 16);

    if (!state->valid)
    {
        state->average = level;
        state->valid = true;
        return;
    }

    state->average += (level - state->average) /
                      (1 << USB_AUDIO_FEEDBACK_FILTER_SHIFT);
}

/* Samples per microframe at high speed, per frame at full speed. 16.16 in four
 * bytes in both cases: USB 2.0 asks for 10.14 in three at full speed, but USB
 * Audio 2.0 hosts expect this (USB Audio Player PRO drops three bytes, Windows
 * is reported to need four) and Linux takes either. */
static inline uint32_t usb_audio_feedback_value(
    const struct usb_audio_feedback_state *state, uint32_t frequency,
    bool high_speed)
{
    uint32_t nominal = high_speed ? frequency * 8192u / 1000u :
                                    frequency * 8192u / 125u;

    if (!state->valid)
        return nominal;

    int32_t error = (USB_AUDIO_FEEDBACK_TARGET << 16) - state->average;
    if (error > USB_AUDIO_FEEDBACK_MAX_ERROR)
        error = USB_AUDIO_FEEDBACK_MAX_ERROR;
    else if (error < -USB_AUDIO_FEEDBACK_MAX_ERROR)
        error = -USB_AUDIO_FEEDBACK_MAX_ERROR;

    return nominal + (int32_t)(((int64_t)nominal * error) >>
                               (16 + USB_AUDIO_FEEDBACK_GAIN_SHIFT));
}

#endif /* USB_AUDIO_FEEDBACK_H */
