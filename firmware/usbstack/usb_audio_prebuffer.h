/***************************************************************************
 * Bounded USB-audio prebuffer policy for coarse-frame PCM mixers.
 *
 * Copyright (C) 2026 by the Rockbox developers
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 ****************************************************************************/

#ifndef USB_AUDIO_PREBUFFER_H
#define USB_AUDIO_PREBUFFER_H

#include <stdbool.h>

/* JZ4760 mixes 2,048 samples atomically. If PCM is already running, the USB
 * channel must cover one worst-case 44.1-kHz mixer frame (47 one-ms groups).
 * Starting stopped PCM synchronously prepares two frames (94 groups). Keep
 * one group of margin while remaining below the 127-entry usable ring. */
#define USB_AUDIO_PREBUFFER_PCM_RUNNING 48u
#define USB_AUDIO_PREBUFFER_PCM_STOPPED 96u

static inline unsigned int usb_audio_prebuffer_threshold(bool pcm_running)
{
    return pcm_running ? USB_AUDIO_PREBUFFER_PCM_RUNNING :
                         USB_AUDIO_PREBUFFER_PCM_STOPPED;
}

static inline bool usb_audio_prebuffer_ready(unsigned int groups_queued,
                                             bool pcm_running)
{
    return groups_queued >= usb_audio_prebuffer_threshold(pcm_running);
}

#endif /* USB_AUDIO_PREBUFFER_H */
