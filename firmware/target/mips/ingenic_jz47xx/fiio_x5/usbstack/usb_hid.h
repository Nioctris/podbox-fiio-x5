/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2009 by Tomer Shalev
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/
#ifndef USB_HID_H
#define USB_HID_H

#include "usb_core.h"
#include "usbstack/usb_class_driver.h"
#include "usbstack/usb_hid_usage_tables.h"

void usb_hid_send(usage_page_t usage_page, int id);

#ifdef FIIO_X5_USB_HID_LINK
#define X5_LINK_TITLE_SIZE      96
#define X5_LINK_ARTIST_SIZE     64
#define X5_LINK_ALBUM_SIZE      64
#define X5_LINK_FILENAME_SIZE  128
#define X5_LINK_SOURCE_SIZE     48

#define X5_LINK_STATE_PLAYING  0x01
#define X5_LINK_STATE_PAUSED   0x02
#define X5_LINK_STATE_STOPPED  0x04

struct x5_link_metadata
{
    uint32_t generation;
    uint32_t duration_ms;
    uint32_t position_ms;
    uint16_t track_number;
    uint16_t disc_number;
    uint8_t state;
    char title[X5_LINK_TITLE_SIZE];
    char artist[X5_LINK_ARTIST_SIZE];
    char album[X5_LINK_ALBUM_SIZE];
    char filename[X5_LINK_FILENAME_SIZE];
    char source[X5_LINK_SOURCE_SIZE];
};

bool usb_hid_x5_link_get_metadata(struct x5_link_metadata *metadata);
#endif

extern struct usb_class_driver usb_cdrv_hid;

#endif
