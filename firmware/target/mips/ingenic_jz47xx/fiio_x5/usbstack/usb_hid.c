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
#include "string.h"
#include "system.h"
#include "usb_core.h"
#include "usb_drv.h"
#include "kernel.h"
#include "powermgmt.h"
#include "usb_hid.h"
#include "usbstack/usb_hid_def.h"
#ifdef FIIO_X5_USB_AUDIO_LIVE_DIAGNOSTICS
#include "usb_audio.h"
#endif
#include "usbstack/usb_class_driver.h"
/*#define LOGF_ENABLE*/
#include "logf.h"

#define HID_BUF_SIZE_MSG        16
#define HID_BUF_SIZE_CMD        16
#define HID_BUF_SIZE_REPORT     160
#define HID_NUM_BUFFERS         5
#define SET_REPORT_BUF_LEN      2
#define GET_REPORT_BUF_LEN      2

#ifdef FIIO_X5_USB_HID_LINK
#define X5_LINK_REPORT_ID       (REPORT_ID_BACKGROUND + 1)
#define X5_LINK_REPORT_SIZE     64
#define X5_LINK_PAYLOAD_OFFSET  10
#define X5_LINK_PAYLOAD_SIZE    (X5_LINK_REPORT_SIZE - X5_LINK_PAYLOAD_OFFSET)
#define X5_LINK_MAGIC           0x58
#define X5_LINK_VERSION         1
#ifdef FIIO_X5_USB_AUDIO_LIVE_DIAGNOSTICS
#define X5_AUDIO_DIAG_REPORT_ID (X5_LINK_REPORT_ID + 1)
#define X5_AUDIO_DIAG_REPORT_SIZE 64
#define X5_AUDIO_DIAG_MAGIC     0x41
#define X5_AUDIO_DIAG_VERSION   1
#ifdef FIIO_X5_USB_AUDIO_DMA_DIAGNOSTICS
#define X5_DMA_DIAG_REPORT_ID   (X5_AUDIO_DIAG_REPORT_ID + 1)
#define X5_DMA_DIAG_REPORT_SIZE 64
#define X5_DMA_DIAG_MAGIC       0x44
#define X5_DMA_DIAG_VERSION     1
#endif
#endif

enum x5_link_opcode
{
    X5_LINK_OP_RESET = 1,
    X5_LINK_OP_TEXT = 2,
    X5_LINK_OP_STATE = 3,
    X5_LINK_OP_COMMIT = 4,
};

enum x5_link_field
{
    X5_LINK_FIELD_TITLE = 1,
    X5_LINK_FIELD_ARTIST = 2,
    X5_LINK_FIELD_ALBUM = 3,
    X5_LINK_FIELD_FILENAME = 4,
    X5_LINK_FIELD_SOURCE = 5,
};

enum x5_link_status
{
    X5_LINK_STATUS_OK = 0,
    X5_LINK_STATUS_BAD_REPORT = 1,
    X5_LINK_STATUS_BAD_VERSION = 2,
    X5_LINK_STATUS_BAD_OPCODE = 3,
    X5_LINK_STATUS_BAD_SEQUENCE = 4,
    X5_LINK_STATUS_BAD_FIELD = 5,
    X5_LINK_STATUS_BAD_OFFSET = 6,
    X5_LINK_STATUS_TOO_LONG = 7,
    X5_LINK_STATUS_BAD_TEXT = 8,
};
#endif

#ifdef LOGF_ENABLE
#define BUF_DUMP_BUF_LEN       HID_BUF_SIZE_REPORT
#define BUF_DUMP_PREFIX_SIZE   5
#define BUF_DUMP_ITEMS_IN_LINE 8
#define BUF_DUMP_LINE_SIZE     (BUF_DUMP_ITEMS_IN_LINE * 3)
#define BUF_DUMP_NUM_LINES     (BUF_DUMP_BUF_LEN / BUF_DUMP_ITEMS_IN_LINE)
#endif

#define HID_BUF_INC(i) do { (i) = ((i) + 1) % HID_NUM_BUFFERS; } while (0)
#define PACK_VAL(dest, val) *(dest)++ = (val) & 0xff

#define REPORT_ID_BACKGROUND REPORT_ID_COUNT

typedef enum
{
    REPORT_ID_KEYBOARD = 1,
    REPORT_ID_CONSUMER,
#ifdef HAVE_USB_HID_MOUSE
    REPORT_ID_MOUSE,
#endif
    REPORT_ID_COUNT,
} report_id_t;

/* hid interface */
static struct usb_interface_descriptor __attribute__((aligned(2)))
                                interface_descriptor =
{
    .bLength            = sizeof(struct usb_interface_descriptor),
    .bDescriptorType    = USB_DT_INTERFACE,
    .bInterfaceNumber   = 0,
    .bAlternateSetting  = 0,
    .bNumEndpoints      = 1,
    .bInterfaceClass    = USB_CLASS_HID,
#ifdef FIIO_X5_USB_HID_LINK
    /* Media/vendor reports are not a boot keyboard. */
    .bInterfaceSubClass = 0,
    .bInterfaceProtocol = 0,
#else
    .bInterfaceSubClass = USB_HID_SUBCLASS_BOOT_INTERFACE,
    .bInterfaceProtocol = USB_HID_PROTOCOL_CODE_KEYBOARD,
#endif
    .iInterface         = 0
};

static struct usb_hid_descriptor __attribute__((aligned(2))) hid_descriptor =
{
    .bLength            = sizeof(struct usb_hid_descriptor),
    .bDescriptorType    = USB_DT_HID,
    .wBcdHID            = USB_HID_VER,
    .bCountryCode       = 0,
    .bNumDescriptors    = 1,
    .bDescriptorType0   = USB_DT_REPORT,
    .wDescriptorLength0 = 0
};

static struct usb_endpoint_descriptor __attribute__((aligned(2)))
    endpoint_descriptor =
{
    .bLength          = sizeof(struct usb_endpoint_descriptor),
    .bDescriptorType  = USB_DT_ENDPOINT,
    .bEndpointAddress = 0,
    .bmAttributes     = USB_ENDPOINT_XFER_INT,
    .wMaxPacketSize   = 0,
    .bInterval        = 0
};

typedef struct
{
    uint8_t usage_page;
    /* Write the id into the buffer in the appropriate location, and returns the
     * buffer length */
    uint8_t (*buf_set)(unsigned char *buf, int id);
    bool is_key_released;
} usb_hid_report_t;

static usb_hid_report_t usb_hid_reports[REPORT_ID_COUNT];

static unsigned char report_descriptor[HID_BUF_SIZE_REPORT]
    USB_DEVBSS_ATTR __attribute__((aligned(32)));

static unsigned char send_buffer[HID_NUM_BUFFERS][HID_BUF_SIZE_MSG]
    USB_DEVBSS_ATTR __attribute__((aligned(32)));
static size_t send_buffer_len[HID_NUM_BUFFERS];
static int cur_buf_prepare;
static int cur_buf_send;

static bool active = false;
static bool currently_sending = false;
static int usb_interface;

#ifdef FIIO_X5_USB_HID_LINK
static struct mutex x5_link_mutex;
static struct x5_link_metadata x5_link_staging;
static struct x5_link_metadata x5_link_published;
static uint32_t x5_link_generation;
static uint8_t x5_link_transaction_sequence;
static uint8_t x5_link_published_sequence;
static uint8_t x5_link_last_status;
static bool x5_link_transaction_open;
static bool x5_link_transaction_poisoned;

static uint16_t x5_link_get_le16(const uint8_t *data)
{
    return data[0] | ((uint16_t)data[1] << 8);
}

static uint32_t x5_link_get_le32(const uint8_t *data)
{
    return data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static void x5_link_put_le32(uint8_t *data, uint32_t value)
{
    data[0] = value;
    data[1] = value >> 8;
    data[2] = value >> 16;
    data[3] = value >> 24;
}

static void x5_link_clear_locked(void)
{
    memset(&x5_link_staging, 0, sizeof(x5_link_staging));
    memset(&x5_link_published, 0, sizeof(x5_link_published));
    x5_link_transaction_sequence = 0;
    x5_link_published_sequence = 0;
    x5_link_last_status = X5_LINK_STATUS_OK;
    x5_link_transaction_open = false;
    x5_link_transaction_poisoned = false;
}

static bool x5_link_field_buffer(uint8_t field, char **buffer, size_t *size)
{
    switch (field)
    {
    case X5_LINK_FIELD_TITLE:
        *buffer = x5_link_staging.title;
        *size = sizeof(x5_link_staging.title);
        return true;
    case X5_LINK_FIELD_ARTIST:
        *buffer = x5_link_staging.artist;
        *size = sizeof(x5_link_staging.artist);
        return true;
    case X5_LINK_FIELD_ALBUM:
        *buffer = x5_link_staging.album;
        *size = sizeof(x5_link_staging.album);
        return true;
    case X5_LINK_FIELD_FILENAME:
        *buffer = x5_link_staging.filename;
        *size = sizeof(x5_link_staging.filename);
        return true;
    case X5_LINK_FIELD_SOURCE:
        *buffer = x5_link_staging.source;
        *size = sizeof(x5_link_staging.source);
        return true;
    default:
        return false;
    }
}

static bool x5_link_valid_utf8(const char *text)
{
    const uint8_t *p = (const uint8_t *)text;

    while (*p)
    {
        uint32_t cp;
        unsigned int continuation;

        if (*p < 0x80)
        {
            ++p;
            continue;
        }
        if (*p >= 0xc2 && *p <= 0xdf)
        {
            cp = *p & 0x1f;
            continuation = 1;
        }
        else if (*p >= 0xe0 && *p <= 0xef)
        {
            cp = *p & 0x0f;
            continuation = 2;
        }
        else if (*p >= 0xf0 && *p <= 0xf4)
        {
            cp = *p & 0x07;
            continuation = 3;
        }
        else
            return false;
        ++p;
        for (unsigned int i = 0; i < continuation; ++i, ++p)
        {
            if ((*p & 0xc0) != 0x80)
                return false;
            cp = (cp << 6) | (*p & 0x3f);
        }
        if ((continuation == 1 && cp < 0x80) ||
            (continuation == 2 && cp < 0x800) ||
            (continuation == 3 && cp < 0x10000) || cp > 0x10ffff ||
            (cp >= 0xd800 && cp <= 0xdfff) ||
            (cp >= 0xfdd0 && cp <= 0xfdef) ||
            (cp & 0xfffe) == 0xfffe)
            return false;
    }
    return true;
}

static bool x5_link_staging_valid_utf8(void)
{
    return x5_link_valid_utf8(x5_link_staging.title) &&
           x5_link_valid_utf8(x5_link_staging.artist) &&
           x5_link_valid_utf8(x5_link_staging.album) &&
           x5_link_valid_utf8(x5_link_staging.filename) &&
           x5_link_valid_utf8(x5_link_staging.source);
}

static uint8_t x5_link_apply_report_inner(const uint8_t *report)
{
    uint8_t opcode = report[3];
    uint8_t sequence = report[4];
    uint8_t length = report[8];
    const uint8_t *payload = &report[X5_LINK_PAYLOAD_OFFSET];

    if (report[0] != X5_LINK_REPORT_ID || report[1] != X5_LINK_MAGIC)
        return X5_LINK_STATUS_BAD_REPORT;
    if (report[2] != X5_LINK_VERSION)
        return X5_LINK_STATUS_BAD_VERSION;
    if (length > X5_LINK_PAYLOAD_SIZE)
        return X5_LINK_STATUS_TOO_LONG;

    if (opcode == X5_LINK_OP_RESET)
    {
        if (length != 0)
            return X5_LINK_STATUS_BAD_REPORT;
        memset(&x5_link_staging, 0, sizeof(x5_link_staging));
        x5_link_transaction_sequence = sequence;
        x5_link_transaction_open = true;
        x5_link_transaction_poisoned = false;
        return X5_LINK_STATUS_OK;
    }

    if (!x5_link_transaction_open ||
        sequence != x5_link_transaction_sequence ||
        x5_link_transaction_poisoned)
        return X5_LINK_STATUS_BAD_SEQUENCE;

    if (opcode == X5_LINK_OP_TEXT)
    {
        char *buffer;
        size_t capacity;
        uint16_t offset = x5_link_get_le16(&report[6]);

        if (!x5_link_field_buffer(report[5], &buffer, &capacity))
            return X5_LINK_STATUS_BAD_FIELD;
        if (offset != strlen(buffer))
            return X5_LINK_STATUS_BAD_OFFSET;
        if ((size_t)offset + length >= capacity)
            return X5_LINK_STATUS_TOO_LONG;
        for (uint8_t i = 0; i < length; ++i)
            if (payload[i] == 0 || payload[i] < 0x20)
                return X5_LINK_STATUS_BAD_TEXT;
        memcpy(buffer + offset, payload, length);
        buffer[offset + length] = '\0';
        return X5_LINK_STATUS_OK;
    }

    if (opcode == X5_LINK_OP_STATE)
    {
        if (length != 12)
            return X5_LINK_STATUS_BAD_REPORT;
        x5_link_staging.duration_ms = x5_link_get_le32(&payload[0]);
        x5_link_staging.position_ms = x5_link_get_le32(&payload[4]);
        x5_link_staging.track_number = x5_link_get_le16(&payload[8]);
        x5_link_staging.disc_number = x5_link_get_le16(&payload[10]);
        x5_link_staging.state = report[9];
        if (x5_link_staging.state != X5_LINK_STATE_PLAYING &&
            x5_link_staging.state != X5_LINK_STATE_PAUSED &&
            x5_link_staging.state != X5_LINK_STATE_STOPPED)
            return X5_LINK_STATUS_BAD_REPORT;
        if (x5_link_staging.duration_ms != 0 &&
            x5_link_staging.position_ms > x5_link_staging.duration_ms)
            x5_link_staging.position_ms = x5_link_staging.duration_ms;
        return X5_LINK_STATUS_OK;
    }

    if (opcode == X5_LINK_OP_COMMIT)
    {
        if (length != 0)
            return X5_LINK_STATUS_BAD_REPORT;
        if (!x5_link_staging_valid_utf8())
            return X5_LINK_STATUS_BAD_TEXT;
        if (++x5_link_generation == 0)
            ++x5_link_generation;
        x5_link_staging.generation = x5_link_generation;
        x5_link_published = x5_link_staging;
        x5_link_published_sequence = sequence;
        x5_link_transaction_open = false;
        return X5_LINK_STATUS_OK;
    }

    return X5_LINK_STATUS_BAD_OPCODE;
}

static uint8_t x5_link_apply_report(const uint8_t *report)
{
    uint8_t status = x5_link_apply_report_inner(report);

    if (status != X5_LINK_STATUS_OK && x5_link_transaction_open)
        x5_link_transaction_poisoned = true;
    return status;
}

bool usb_hid_x5_link_get_metadata(struct x5_link_metadata *metadata)
{
    bool valid;

    if (metadata == NULL)
        return false;
    mutex_lock(&x5_link_mutex);
    *metadata = x5_link_published;
    valid = metadata->generation != 0;
    mutex_unlock(&x5_link_mutex);
    return valid;
}
#endif

static struct usb_class_driver_ep_allocation ep_allocs[1] = {
    {.type = USB_ENDPOINT_XFER_INT, .dir = DIR_IN, .optional = false, .mps = -1},
};

#define EP_IN (ep_allocs[0].ep)

static void usb_hid_try_send_drv(void);

static void pack_parameter(unsigned char **dest, bool is_signed, bool mark_size,
        uint8_t parameter, uint32_t value)
{
    uint8_t size_value = 1; /* # of bytes */
    uint32_t v = value;

    while (v >>= 8)
        size_value++;

    if (is_signed)
    {
        bool is_negative = 0;

        switch (size_value)
        {
            case 1:
                is_negative = (int8_t)value < 0;
                break;
            case 2:
                is_negative = (int16_t)value < 0;
                break;
            case 3:
            case 4:
                is_negative = (int32_t)value < 0;
                break;
            default:
                break;
        }

        if (is_negative)
            size_value++;
    }

    **dest = parameter | (mark_size ? size_value : 0);
    (*dest)++;

    while (size_value--)
    {
        **dest = value & 0xff;
        (*dest)++;
        value >>= 8;
    }
}

static int usb_hid_set_first_interface(int interface)
{
    usb_interface = interface;

    return interface + 1;
}

#ifdef LOGF_ENABLE
static unsigned char buf_dump_ar[BUF_DUMP_NUM_LINES][BUF_DUMP_LINE_SIZE + 1]
    USB_DEVBSS_ATTR __attribute__((aligned(32)));

void buf_dump(unsigned char *buf, size_t size, char *msg)
{
    static const char v[] = { '0', '1', '2', '3', '4', '5', '6', '7', '8', '9',
        'A', 'B', 'C', 'D', 'E', 'F' };

    size_t i = 0;
    for (int line = 0; i < size; line++)
    {
        int i0 = i;
        char *b = buf_dump_ar[line];

        for (int j = 0; j < BUF_DUMP_ITEMS_IN_LINE && i < size; j++, i++)
        {
            *b++ = v[buf[i] >> 4];
            *b++ = v[buf[i] & 0xF];
            *b++ = ' ';
        }
        *b = 0;

        /* Prefix must be of len BUF_DUMP_PREFIX_SIZE */
        logf("%03d: %s %s", i0, buf_dump_ar[line], msg);
    }
}
#else
#undef buf_dump
#define buf_dump(...)
#endif

#ifndef FIIO_X5_USB_HID_LINK
#define BUF_LEN_KEYBOARD 7
static uint8_t buf_set_keyboard(unsigned char *buf, int id)
{
    memset(buf, 0, BUF_LEN_KEYBOARD);
    int key, i = 1;

    /* Each key is a word in id (up to 4 keys supported) */
    while ((key = id & 0xff))
    {
        /* Each modifier key is a bit in the first byte */
        if (HID_KEYBOARD_LEFT_CONTROL <= key && key <= HID_KEYBOARD_RIGHT_GUI)
            buf[0] |= (1 << (key - HID_KEYBOARD_LEFT_CONTROL));
        else /* Any other key should be set in a separate byte */
            buf[i++] = (uint8_t)key;

        id >>= 8;
    }

    return BUF_LEN_KEYBOARD;
}
#endif

#ifdef FIIO_X5_USB_HID_LINK
#define BUF_LEN_CONSUMER 1
static uint8_t buf_set_consumer(unsigned char *buf, int id)
{
    switch (id)
    {
    case HID_CONSUMER_USAGE_PLAY_PAUSE:          buf[0] = 0x01; break;
    case HID_CONSUMER_USAGE_SCAN_NEXT_TRACK:     buf[0] = 0x02; break;
    case HID_CONSUMER_USAGE_SCAN_PREVIOUS_TRACK: buf[0] = 0x04; break;
    case HID_CONSUMER_USAGE_STOP:                buf[0] = 0x08; break;
    case HID_CONSUMER_USAGE_FAST_FORWARD:        buf[0] = 0x10; break;
    case HID_CONSUMER_USAGE_REWIND:              buf[0] = 0x20; break;
    default: return 0;
    }
    return BUF_LEN_CONSUMER;
}
#else
#define BUF_LEN_CONSUMER 4
static uint8_t buf_set_consumer(unsigned char *buf, int id)
{
    memset(buf, 0, BUF_LEN_CONSUMER);
    buf[0] = (uint8_t)id;

    return BUF_LEN_CONSUMER;
}
#endif

#ifdef HAVE_USB_HID_MOUSE
#define MOUSE_WHEEL_STEP       1
#define MOUSE_STEP             8
#define MOUSE_BUTTON_LEFT    0x1
#define MOUSE_BUTTON_RIGHT   0x2
//#define MOUSE_BUTTON_MIDDLE  0x4
#define MOUSE_BUTTON           0
#define MOUSE_X                1
#define MOUSE_Y                2
#define MOUSE_WHEEL            3
#define BUF_LEN_MOUSE          4
#define MOUSE_ACCEL_FACTOR(count) ((count) / 2)
#define MOUSE_DO(item, step) (buf[(item)] = ((uint8_t)(step)))

static uint8_t buf_set_mouse(unsigned char *buf, int id)
{
    static int count = 0;
    int step = MOUSE_STEP;

    memset(buf, 0, BUF_LEN_MOUSE);

    /* Set proper button */
    switch (id)
    {
        case HID_MOUSE_BUTTON_LEFT:
        case HID_MOUSE_LDRAG_UP:
        case HID_MOUSE_LDRAG_UP_REP:
        case HID_MOUSE_LDRAG_DOWN:
        case HID_MOUSE_LDRAG_DOWN_REP:
        case HID_MOUSE_LDRAG_LEFT:
        case HID_MOUSE_LDRAG_LEFT_REP:
        case HID_MOUSE_LDRAG_RIGHT:
        case HID_MOUSE_LDRAG_RIGHT_REP:
            MOUSE_DO(MOUSE_BUTTON, MOUSE_BUTTON_LEFT);
            break;
        case HID_MOUSE_BUTTON_RIGHT:
        case HID_MOUSE_RDRAG_UP:
        case HID_MOUSE_RDRAG_UP_REP:
        case HID_MOUSE_RDRAG_DOWN:
        case HID_MOUSE_RDRAG_DOWN_REP:
        case HID_MOUSE_RDRAG_LEFT:
        case HID_MOUSE_RDRAG_LEFT_REP:
        case HID_MOUSE_RDRAG_RIGHT:
        case HID_MOUSE_RDRAG_RIGHT_REP:
            MOUSE_DO(MOUSE_BUTTON, MOUSE_BUTTON_RIGHT);
            break;
        case HID_MOUSE_BUTTON_LEFT_REL:
        case HID_MOUSE_BUTTON_RIGHT_REL:
            /* Keep buf empty, to mark mouse button release */
            break;
        default:
            break;
    }

    /* Handle mouse accelarated movement */
    switch (id)
    {
        case HID_MOUSE_UP:
        case HID_MOUSE_DOWN:
        case HID_MOUSE_LEFT:
        case HID_MOUSE_RIGHT:
        case HID_MOUSE_LDRAG_UP:
        case HID_MOUSE_LDRAG_DOWN:
        case HID_MOUSE_LDRAG_LEFT:
        case HID_MOUSE_LDRAG_RIGHT:
        case HID_MOUSE_RDRAG_UP:
        case HID_MOUSE_RDRAG_DOWN:
        case HID_MOUSE_RDRAG_LEFT:
        case HID_MOUSE_RDRAG_RIGHT:
            count = 0;
            break;
        case HID_MOUSE_UP_REP:
        case HID_MOUSE_DOWN_REP:
        case HID_MOUSE_LEFT_REP:
        case HID_MOUSE_RIGHT_REP:
        case HID_MOUSE_LDRAG_UP_REP:
        case HID_MOUSE_LDRAG_DOWN_REP:
        case HID_MOUSE_LDRAG_LEFT_REP:
        case HID_MOUSE_LDRAG_RIGHT_REP:
        case HID_MOUSE_RDRAG_UP_REP:
        case HID_MOUSE_RDRAG_DOWN_REP:
        case HID_MOUSE_RDRAG_LEFT_REP:
        case HID_MOUSE_RDRAG_RIGHT_REP:
            count++;
            /* TODO: Find a better mouse accellaration algorithm */
            step *= 1 + MOUSE_ACCEL_FACTOR(count);
            if (step > 255)
                step = 255;
            break;
        default:
            break;
    }

    /* Move/scroll mouse */
    switch (id)
    {
        case HID_MOUSE_UP:
        case HID_MOUSE_UP_REP:
        case HID_MOUSE_LDRAG_UP:
        case HID_MOUSE_LDRAG_UP_REP:
        case HID_MOUSE_RDRAG_UP:
        case HID_MOUSE_RDRAG_UP_REP:
            MOUSE_DO(MOUSE_Y, -step);
            break;
        case HID_MOUSE_DOWN:
        case HID_MOUSE_DOWN_REP:
        case HID_MOUSE_LDRAG_DOWN:
        case HID_MOUSE_LDRAG_DOWN_REP:
        case HID_MOUSE_RDRAG_DOWN:
        case HID_MOUSE_RDRAG_DOWN_REP:
            MOUSE_DO(MOUSE_Y, step);
            break;
        case HID_MOUSE_LEFT:
        case HID_MOUSE_LEFT_REP:
        case HID_MOUSE_LDRAG_LEFT:
        case HID_MOUSE_LDRAG_LEFT_REP:
        case HID_MOUSE_RDRAG_LEFT:
        case HID_MOUSE_RDRAG_LEFT_REP:
            MOUSE_DO(MOUSE_X, -step);
            break;
        case HID_MOUSE_RIGHT:
        case HID_MOUSE_RIGHT_REP:
        case HID_MOUSE_LDRAG_RIGHT:
        case HID_MOUSE_LDRAG_RIGHT_REP:
        case HID_MOUSE_RDRAG_RIGHT:
        case HID_MOUSE_RDRAG_RIGHT_REP:
            MOUSE_DO(MOUSE_X, step);
            break;
        case HID_MOUSE_SCROLL_UP:
            MOUSE_DO(MOUSE_WHEEL, MOUSE_WHEEL_STEP);
            break;
        case HID_MOUSE_SCROLL_DOWN:
            MOUSE_DO(MOUSE_WHEEL, -MOUSE_WHEEL_STEP);
            break;
        default:
            break;
    }

    return BUF_LEN_MOUSE;
}
#endif /* HAVE_USB_HID_MOUSE */

static size_t descriptor_report_get(unsigned char *dest)
{
    unsigned char *report = dest;
    usb_hid_report_t *usb_hid_report;

#ifndef FIIO_X5_USB_HID_LINK
    /* Keyboard control */
    usb_hid_report = &usb_hid_reports[REPORT_ID_KEYBOARD];
    usb_hid_report->usage_page = HID_USAGE_PAGE_KEYBOARD_KEYPAD;
    usb_hid_report->buf_set = buf_set_keyboard;
    usb_hid_report->is_key_released = 1;

    pack_parameter(&report, 0, 1, USB_HID_USAGE_PAGE,
            HID_USAGE_PAGE_GENERIC_DESKTOP_CONTROLS);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, HID_GENERIC_DESKTOP_KEYBOARD);
    pack_parameter(&report, 0, 1, USB_HID_COLLECTION, USB_HID_COLLECTION_APPLICATION);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_ID, REPORT_ID_KEYBOARD);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_PAGE, HID_GENERIC_DESKTOP_KEYPAD);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_MINIMUM, HID_KEYBOARD_LEFT_CONTROL);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_MAXIMUM, HID_KEYBOARD_RIGHT_GUI);
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MINIMUM, 0);
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MAXIMUM, 1);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 1);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT, 8);
    pack_parameter(&report, 0, 1, USB_HID_INPUT, USB_HID_MAIN_ITEM_VARIABLE);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 1);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT, 5);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_PAGE, HID_USAGE_PAGE_LEDS);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_MINIMUM, HID_LED_NUM_LOCK);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_MAXIMUM, HID_LED_KANA);
    pack_parameter(&report, 0, 1, USB_HID_OUTPUT, USB_HID_MAIN_ITEM_VARIABLE);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 3);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT, 1);
    pack_parameter(&report, 0, 1, USB_HID_OUTPUT, USB_HID_MAIN_ITEM_CONSTANT);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 8);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT, 6);
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MINIMUM, 0);
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MAXIMUM, HID_KEYBOARD_EX_SEL);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_PAGE, HID_USAGE_PAGE_KEYBOARD_KEYPAD);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_MINIMUM, 0);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_MAXIMUM, HID_KEYBOARD_EX_SEL);
    pack_parameter(&report, 0, 1, USB_HID_INPUT, 0);
    PACK_VAL(report, USB_HID_END_COLLECTION);
#endif

    /* Consumer usage controls - play/pause, stop, etc. */
    usb_hid_report = &usb_hid_reports[REPORT_ID_CONSUMER];
    usb_hid_report->usage_page = HID_USAGE_PAGE_CONSUMER;
    usb_hid_report->buf_set = buf_set_consumer;
    usb_hid_report->is_key_released = 1;

    pack_parameter(&report, 0, 1, USB_HID_USAGE_PAGE, HID_USAGE_PAGE_CONSUMER);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE,
            HID_CONSUMER_USAGE_CONSUMER_CONTROL);
    pack_parameter(&report, 0, 1, USB_HID_COLLECTION, USB_HID_COLLECTION_APPLICATION);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_ID, REPORT_ID_CONSUMER);
#ifdef FIIO_X5_USB_HID_LINK
    /* Six explicit one-shot controls. Deliberately omit every host volume and
     * mute usage so X5 gain remains local. */
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MINIMUM, 0);
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MAXIMUM, 1);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE,
            HID_CONSUMER_USAGE_PLAY_PAUSE);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE,
            HID_CONSUMER_USAGE_SCAN_NEXT_TRACK);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE,
            HID_CONSUMER_USAGE_SCAN_PREVIOUS_TRACK);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE,
            HID_CONSUMER_USAGE_STOP);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE,
            HID_CONSUMER_USAGE_FAST_FORWARD);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE,
            HID_CONSUMER_USAGE_REWIND);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 1);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT, 6);
    pack_parameter(&report, 0, 1, USB_HID_INPUT, USB_HID_MAIN_ITEM_VARIABLE);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 1);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT, 2);
    pack_parameter(&report, 0, 1, USB_HID_INPUT, USB_HID_MAIN_ITEM_CONSTANT);
#else
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 16);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT, 2);
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MINIMUM, 1);
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MAXIMUM, 652);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_MINIMUM,
            HID_CONSUMER_USAGE_CONSUMER_CONTROL);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_MAXIMUM, HID_CONSUMER_USAGE_AC_SEND);
    pack_parameter(&report, 0, 1, USB_HID_INPUT, USB_HID_MAIN_ITEM_NO_PREFERRED |
            USB_HID_MAIN_ITEM_NULL_STATE);
#endif
    PACK_VAL(report, USB_HID_END_COLLECTION);

#ifdef HAVE_USB_HID_MOUSE
    /* Mouse control */
    usb_hid_report = &usb_hid_reports[REPORT_ID_MOUSE];
    usb_hid_report->usage_page = HID_USAGE_PAGE_GENERIC_DESKTOP_CONTROLS;
    usb_hid_report->buf_set = buf_set_mouse;
    usb_hid_report->is_key_released = 0;

    pack_parameter(&report, 0, 1, USB_HID_USAGE_PAGE,
            HID_USAGE_PAGE_GENERIC_DESKTOP_CONTROLS);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, HID_GENERIC_DESKTOP_MOUSE);
    pack_parameter(&report, 0, 1, USB_HID_COLLECTION, USB_HID_COLLECTION_APPLICATION);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_ID, REPORT_ID_MOUSE);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, HID_GENERIC_DESKTOP_POINTER);
    pack_parameter(&report, 0, 1, USB_HID_COLLECTION, USB_HID_COLLECTION_PHYSICAL);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_PAGE, HID_USAGE_PAGE_BUTTON);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_MINIMUM, 1);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_MAXIMUM, 8);
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MINIMUM, 0);
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MAXIMUM, 1);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 1);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT, 8);
    pack_parameter(&report, 0, 1, USB_HID_INPUT, USB_HID_MAIN_ITEM_VARIABLE);
    pack_parameter(&report, 0, 1, USB_HID_USAGE_PAGE,
            HID_USAGE_PAGE_GENERIC_DESKTOP_CONTROLS);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, HID_GENERIC_DESKTOP_X);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, HID_GENERIC_DESKTOP_Y);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, HID_GENERIC_DESKTOP_WHEEL);
    pack_parameter(&report, 0, 1, USB_HID_LOGICAL_MINIMUM, -127 & 0xFF);
    pack_parameter(&report, 0, 1, USB_HID_LOGICAL_MAXIMUM, 127);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 8);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT, 3);
    pack_parameter(&report, 0, 1, USB_HID_INPUT, USB_HID_MAIN_ITEM_VARIABLE | USB_HID_MAIN_ITEM_RELATIVE);
    PACK_VAL(report, USB_HID_END_COLLECTION);
    PACK_VAL(report, USB_HID_END_COLLECTION);
#endif /* HAVE_USB_HID_MOUSE */

#ifndef FIIO_X5_USB_HID_LINK
    /* Background reports */
    pack_parameter(&report, 0, 1, USB_HID_USAGE_PAGE, HID_USAGE_PAGE_GENERIC_DEVICE_CONTROLS);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, HID_GENERIC_DEVICE_BACKGROUND_CONTROLS);
    pack_parameter(&report, 0, 1, USB_HID_COLLECTION, USB_HID_COLLECTION_APPLICATION);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_ID, REPORT_ID_BACKGROUND);
    /* Padding */
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, HID_GENERIC_DEVICE_UNDEFINED);
    pack_parameter(&report, 0, 1, USB_HID_LOGICAL_MINIMUM, 0);
    pack_parameter(&report, 0, 1, USB_HID_LOGICAL_MAXIMUM, 255);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 8);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT, 1);
    pack_parameter(&report, 0, 1, USB_HID_FEATURE, USB_HID_MAIN_ITEM_CONSTANT);
    /* Battery percentage */
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, HID_GENERIC_DEVICE_BATTERY_STRENGTH);
    pack_parameter(&report, 0, 1, USB_HID_LOGICAL_MINIMUM, 0);
    pack_parameter(&report, 0, 1, USB_HID_LOGICAL_MAXIMUM, 100);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 8);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT, 1);
    pack_parameter(&report, 0, 1, USB_HID_FEATURE, USB_HID_MAIN_ITEM_VARIABLE);
    PACK_VAL(report, USB_HID_END_COLLECTION);
#else
    /* Driverless host-to-DAP metadata transport. The 63-byte feature payload
     * plus report ID is one exact 64-byte EP0 SET_REPORT transaction. */
    pack_parameter(&report, 0, 1, USB_HID_USAGE_PAGE, 0xff31);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, 1);
    pack_parameter(&report, 0, 1, USB_HID_COLLECTION,
            USB_HID_COLLECTION_APPLICATION);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_ID, X5_LINK_REPORT_ID);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, 2);
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MINIMUM, 0);
    pack_parameter(&report, 1, 1, USB_HID_LOGICAL_MAXIMUM, 255);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_SIZE, 8);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT,
            X5_LINK_REPORT_SIZE - 1);
    pack_parameter(&report, 0, 1, USB_HID_FEATURE,
            USB_HID_MAIN_ITEM_VARIABLE);
#ifdef FIIO_X5_USB_AUDIO_LIVE_DIAGNOSTICS
    /* Read-only live audio/clock diagnostics on a separate Feature report.
     * SET_REPORT for this ID is intentionally unsupported. */
    pack_parameter(&report, 0, 1, USB_HID_REPORT_ID,
            X5_AUDIO_DIAG_REPORT_ID);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, 3);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT,
            X5_AUDIO_DIAG_REPORT_SIZE - 1);
    pack_parameter(&report, 0, 1, USB_HID_FEATURE,
            USB_HID_MAIN_ITEM_VARIABLE);
#ifdef FIIO_X5_USB_AUDIO_DMA_DIAGNOSTICS
    /* Read-only AIC/DMA contract snapshot; SET_REPORT remains unsupported. */
    pack_parameter(&report, 0, 1, USB_HID_REPORT_ID,
            X5_DMA_DIAG_REPORT_ID);
    pack_parameter(&report, 0, 0, USB_HID_CONSUMER_USAGE, 4);
    pack_parameter(&report, 0, 1, USB_HID_REPORT_COUNT,
            X5_DMA_DIAG_REPORT_SIZE - 1);
    pack_parameter(&report, 0, 1, USB_HID_FEATURE,
            USB_HID_MAIN_ITEM_VARIABLE);
#endif
#endif
    PACK_VAL(report, USB_HID_END_COLLECTION);
#endif

    return (size_t)(report - dest);
}

static void descriptor_hid_get(unsigned char **dest)
{
    hid_descriptor.wDescriptorLength0= descriptor_report_get(report_descriptor);

    logf("hid: desc len %u", hid_descriptor.wDescriptorLength0);
    buf_dump(report_descriptor, hid_descriptor.wDescriptorLength0, "desc");

    PACK_DATA(dest, hid_descriptor);
}

static int usb_hid_get_config_descriptor(unsigned char *dest, int max_packet_size)
{
    (void)max_packet_size;

    unsigned char *orig_dest = dest;

    logf("hid: config desc.");

    /* Interface descriptor */
    interface_descriptor.bInterfaceNumber = usb_interface;
    PACK_DATA(&dest, interface_descriptor);

    /* HID descriptor */
    descriptor_hid_get(&dest);

    /* Endpoint descriptor */
    endpoint_descriptor.wMaxPacketSize = 8;
    endpoint_descriptor.bInterval = 8;
    endpoint_descriptor.bEndpointAddress = EP_IN;
    PACK_DATA(&dest, endpoint_descriptor);

    return (int)(dest - orig_dest);
}

static int usb_hid_init_connection(void)
{
    logf("hid: init connection");
    active = true;
    currently_sending = false;
#ifdef FIIO_X5_USB_HID_LINK
    mutex_lock(&x5_link_mutex);
    x5_link_clear_locked();
    mutex_unlock(&x5_link_mutex);
#endif
    return 0;
}

/* called by usb_core_init() */
static void usb_hid_init(void)
{
    logf("hid: init");

    for (int i = 0; i < HID_NUM_BUFFERS; i++)
        send_buffer_len[i] = 0;

    cur_buf_prepare = 0;
    cur_buf_send = 0;
#ifdef FIIO_X5_USB_HID_LINK
    mutex_init(&x5_link_mutex);
    mutex_lock(&x5_link_mutex);
    x5_link_clear_locked();
    mutex_unlock(&x5_link_mutex);
#endif

    active = false;
    currently_sending = false;
}

static void usb_hid_disconnect(void)
{
    int flags;

    logf("hid: disconnect");
    flags = disable_irq_save();
    active = false;
    currently_sending = false;
    for (int i = 0; i < HID_NUM_BUFFERS; ++i)
        send_buffer_len[i] = 0;
    cur_buf_prepare = 0;
    cur_buf_send = 0;
    restore_irq(flags);
#ifdef FIIO_X5_USB_HID_LINK
    mutex_lock(&x5_link_mutex);
    x5_link_clear_locked();
    mutex_unlock(&x5_link_mutex);
#endif
}

/* called by usb_core_transfer_complete() */
static void usb_hid_transfer_complete(int ep, int dir, int status, int length)
{
    (void)ep;
    (void)status;
    (void)length;

    logf("HID: transfer complete: %d %d %d %d",ep,dir,status,length);
    if (dir == USB_DIR_IN)
    {
        /* Retire failed reports too; otherwise one endpoint error permanently
         * wedges media control. A press/release pair is queued atomically. */
        send_buffer_len[cur_buf_send] = 0;
        HID_BUF_INC(cur_buf_send);
        currently_sending = false;
        usb_hid_try_send_drv();
    }
}

/* The DAP is registered as a keyboard with several LEDs, therefore the OS sends
 * LED report to notify the DAP whether Num Lock / Caps Lock etc. are enabled.
 * In order to allow sending info to the DAP, the Set Report mechanism can be
 * used by defining vendor specific output reports and send them from the host
 * to the DAP using the host's custom driver */
static int usb_hid_set_report(struct usb_ctrlrequest *req, uint8_t* reqdata, size_t reqdata_size)
{
#ifdef FIIO_X5_USB_HID_LINK
    if ((req->wValue >> 8) == USB_HID_REPORT_TYPE_FEATURE &&
        (req->wValue & 0xff) == X5_LINK_REPORT_ID)
    {
        if (req->wIndex != (uint16_t)usb_interface ||
            req->wLength != X5_LINK_REPORT_SIZE ||
            reqdata_size < X5_LINK_REPORT_SIZE)
            return 1;

        mutex_lock(&x5_link_mutex);
        x5_link_last_status = x5_link_apply_report(reqdata);
        mutex_unlock(&x5_link_mutex);
        /* Semantic errors are reported by GET_REPORT. The USB transaction is
         * syntactically valid and is always acknowledged deterministically. */
        usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
        return 0;
    }
#endif

    int length;

    if ((req->wValue >> 8) != USB_HID_REPORT_TYPE_OUTPUT)
    {
        logf("Unsupported report type");
        return 1;
    }
    if ((req->wValue & 0xff) != REPORT_ID_KEYBOARD)
    {
        logf("Wrong report id");
        return 2;
    }
    if (req->wIndex != (uint16_t)usb_interface)
    {
        logf("Wrong interface");
        return 3;
    }
    length = req->wLength;
    if (length != SET_REPORT_BUF_LEN || reqdata_size < SET_REPORT_BUF_LEN)
    {
        logf("Wrong length");
        return 4;
    }

#ifdef LOGF_ENABLE
    if (reqdata[1] & 0x01)
        logf("Num Lock enabled");
    if (reqdata[1] & 0x02)
        logf("Caps Lock enabled");
    if (reqdata[1] & 0x04)
        logf("Scroll Lock enabled");
    if (reqdata[1] & 0x08)
        logf("Compose enabled");
    if (reqdata[1] & 0x10)
        logf("Kana enabled");
#endif

    usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
    return 0;
}

static int usb_hid_get_report(struct usb_ctrlrequest *req, unsigned char* dest)
{
    if ((req->wValue >> 8) != USB_HID_REPORT_TYPE_FEATURE)
    {
        logf("Unsupported report type");
        return 1;
    }

#ifdef FIIO_X5_USB_HID_LINK
#ifdef FIIO_X5_USB_AUDIO_LIVE_DIAGNOSTICS
#ifdef FIIO_X5_USB_AUDIO_DMA_DIAGNOSTICS
    if ((req->wValue & 0xff) == X5_DMA_DIAG_REPORT_ID)
    {
        if (req->wIndex != (uint16_t)usb_interface ||
            req->wLength < X5_DMA_DIAG_REPORT_SIZE)
            return 2;

        struct usb_audio_debug_snapshot audio;
        usb_audio_get_debug_snapshot(&audio);
        memset(dest, 0, X5_DMA_DIAG_REPORT_SIZE);
        dest[0] = X5_DMA_DIAG_REPORT_ID;
        dest[1] = X5_DMA_DIAG_MAGIC;
        dest[2] = X5_DMA_DIAG_VERSION;
        dest[3] = (audio.active ? 0x01 : 0) |
                  (audio.playing ? 0x02 : 0) |
                  (audio.underflow ? 0x04 : 0) |
                  (audio.overflow ? 0x08 : 0);
        dest[4] = audio.alternate;
        dest[5] = audio.prebuffered & 0xff;
        x5_link_put_le32(&dest[8], audio.frequency);
        x5_link_put_le32(&dest[12], audio.aic_fr);
        x5_link_put_le32(&dest[16], audio.aic_cr);
        x5_link_put_le32(&dest[20], audio.aic_sr);
        x5_link_put_le32(&dest[24], audio.aic_i2ssr);
        x5_link_put_le32(&dest[28], audio.aic_i2sdiv);
        x5_link_put_le32(&dest[32], audio.cppcr1);
        x5_link_put_le32(&dest[36], audio.i2scdr);
        x5_link_put_le32(&dest[40], audio.dma_dccsr);
        x5_link_put_le32(&dest[44], audio.dma_dsar);
        x5_link_put_le32(&dest[48], audio.dma_dtar);
        x5_link_put_le32(&dest[52], audio.dma_dtcr);
        x5_link_put_le32(&dest[56], audio.dma_drsr);
        x5_link_put_le32(&dest[60], audio.dma_dcmd);
        usb_core_control_response(USB_CONTROL_ACK, dest,
                                  X5_DMA_DIAG_REPORT_SIZE);
        return 0;
    }
#endif
    if ((req->wValue & 0xff) == X5_AUDIO_DIAG_REPORT_ID)
    {
        if (req->wIndex != (uint16_t)usb_interface ||
            req->wLength < X5_AUDIO_DIAG_REPORT_SIZE)
            return 2;

        struct usb_audio_debug_snapshot audio;
        usb_audio_get_debug_snapshot(&audio);
        memset(dest, 0, X5_AUDIO_DIAG_REPORT_SIZE);
        dest[0] = X5_AUDIO_DIAG_REPORT_ID;
        dest[1] = X5_AUDIO_DIAG_MAGIC;
        dest[2] = X5_AUDIO_DIAG_VERSION;
        dest[3] = (audio.active ? 0x01 : 0) |
                  (audio.playing ? 0x02 : 0) |
                  (audio.underflow ? 0x04 : 0) |
                  (audio.overflow ? 0x08 : 0) |
                  (audio.alloc_failed ? 0x10 : 0);
        dest[4] = audio.alternate;
        dest[5] = audio.aic_i2sdiv & 0xff;
        dest[6] = audio.prebuffered & 0xff;
        x5_link_put_le32(&dest[8], audio.frequency);
        x5_link_put_le32(&dest[12], audio.bytes_received);
        x5_link_put_le32(&dest[16], audio.packets_received);
        x5_link_put_le32(&dest[20], audio.packet_status_errors);
        x5_link_put_le32(&dest[24], audio.bad_packets);
        x5_link_put_le32(&dest[28], audio.bad_microframe_groups);
        x5_link_put_le32(&dest[32], audio.ring_drops);
        x5_link_put_le32(&dest[36], audio.underflow_events);
        x5_link_put_le32(&dest[40], audio.frames_dropped);
        x5_link_put_le32(&dest[44], audio.cppcr1);
        x5_link_put_le32(&dest[48], audio.i2scdr);
        x5_link_put_le32(&dest[52], audio.aic_sr);
        x5_link_put_le32(&dest[56], audio.aic_i2ssr);
        x5_link_put_le32(&dest[60], audio.session);
        usb_core_control_response(USB_CONTROL_ACK, dest,
                                  X5_AUDIO_DIAG_REPORT_SIZE);
        return 0;
    }
#endif
    if ((req->wValue & 0xff) == X5_LINK_REPORT_ID)
    {
        if (req->wIndex != (uint16_t)usb_interface ||
            req->wLength < X5_LINK_REPORT_SIZE)
            return 2;

        memset(dest, 0, X5_LINK_REPORT_SIZE);
        mutex_lock(&x5_link_mutex);
        dest[0] = X5_LINK_REPORT_ID;
        dest[1] = X5_LINK_MAGIC;
        dest[2] = X5_LINK_VERSION;
        dest[3] = x5_link_last_status;
        dest[4] = x5_link_published_sequence;
        dest[5] = x5_link_transaction_open &&
                  !x5_link_transaction_poisoned;
        dest[6] = x5_link_transaction_sequence;
        dest[7] = X5_LINK_PAYLOAD_SIZE;
        x5_link_put_le32(&dest[8], x5_link_generation);
        dest[12] = x5_link_published.state;
        dest[13] = X5_LINK_TITLE_SIZE - 1;
        dest[14] = X5_LINK_ARTIST_SIZE - 1;
        dest[15] = X5_LINK_ALBUM_SIZE - 1;
        dest[16] = X5_LINK_FILENAME_SIZE - 1;
        dest[17] = X5_LINK_SOURCE_SIZE - 1;
        mutex_unlock(&x5_link_mutex);
        usb_core_control_response(USB_CONTROL_ACK, dest,
                                  X5_LINK_REPORT_SIZE);
        return 0;
    }
#endif

    if ((req->wValue & 0xff) != REPORT_ID_BACKGROUND)
    {
        logf("Wrong report id");
        return 2;
    }

    if (req->wIndex != (uint16_t)usb_interface)
    {
        logf("Wrong interface");
        return 3;
    }

    if (req->wLength < GET_REPORT_BUF_LEN)
    {
        logf("Wrong length");
        return 4;
    }

    dest[0] = 0;
    dest[1] = battery_level();
    usb_core_control_response(USB_CONTROL_ACK, dest, 2);
    return 0;
}

/* called by usb_core_control_request() */
static bool usb_hid_control_request(struct usb_ctrlrequest *req, uint8_t* reqdata, size_t reqdata_size)
{
    unsigned char* dest = reqdata;
    unsigned char *orig_dest = dest;
    switch (req->bRequestType & USB_TYPE_MASK)
    {
    case USB_TYPE_STANDARD:
    {
        uint8_t type = req->wValue >> 8;
        size_t len;
        logf("hid: type %d %s", type, (type == USB_DT_HID) ? "hid" :
                        ((type == USB_DT_REPORT) ? "report" : ""));
        switch (type)
        {
        case USB_DT_HID:
            descriptor_hid_get(&dest);
            break;
        case USB_DT_REPORT:
            len = descriptor_report_get(report_descriptor);
            memcpy(dest, &report_descriptor, len);
            dest += len;
            break;
        }

        if (dest != orig_dest)
        {
            usb_core_control_response(USB_CONTROL_ACK, orig_dest, dest - orig_dest);
            return true;
        }
        break;
    }

    case USB_TYPE_CLASS:
    {
        logf("req %d %s", req->bRequest, 
            (req->bRequest == USB_HID_SET_IDLE) ? "set idle" :
            ((req->bRequest == USB_HID_SET_REPORT) ? "set report" :
            ((req->bRequest == USB_HID_GET_REPORT) ? "get report" : "")));

        int rc;
        switch (req->bRequest)
        {
        case USB_HID_SET_REPORT:
            rc = usb_hid_set_report(req, reqdata, reqdata_size);
            break;
        case USB_HID_GET_REPORT:
            rc = usb_hid_get_report(req, dest);
            break;
        case USB_HID_SET_IDLE:
            usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
            return true;
        default:
            /* all other requests are errors */
            return false;
        }

        if(rc == 0)
            return true;
    }

    case USB_TYPE_VENDOR:
        logf("hid: unsup. ven. req");
        break;
    }
    return false;
}

static void usb_hid_try_send_drv(void)
{
    int flags;
    int rc;
    int length;
    bool retry = false;

    /* Serialize lifecycle checks, busy reservation, and endpoint submission
     * with disconnect and with both USB/UI callers. */
    flags = disable_irq_save();
    length = send_buffer_len[cur_buf_send];
    if (!active || EP_IN == 0 || !length || currently_sending)
    {
        restore_irq(flags);
        return;
    }

    logf("HID: Sending %d bytes",length);
    currently_sending = true;
    rc = usb_drv_send_nonblocking(EP_IN, send_buffer[cur_buf_send], length);
    if (rc)
    {
        currently_sending = false;
        send_buffer_len[cur_buf_send] = 0;
        HID_BUF_INC(cur_buf_send);
        retry = true;
    }
    restore_irq(flags);
    if (retry)
        usb_hid_try_send_drv();
}

static bool usb_hid_queue_reports(const unsigned char *press, int length,
                                  const unsigned char *release)
{
    int flags;
    int first;
    int second;

    if (length <= 0 || length > HID_BUF_SIZE_MSG)
        return false;

    flags = disable_irq_save();
    if (!active || EP_IN == 0)
    {
        restore_irq(flags);
        return false;
    }
    first = cur_buf_prepare;
    second = (first + 1) % HID_NUM_BUFFERS;
    if (send_buffer_len[first] || (release != NULL && send_buffer_len[second]))
    {
        restore_irq(flags);
        return false;
    }

    memcpy(send_buffer[first], press, length);
    send_buffer_len[first] = length;
    HID_BUF_INC(cur_buf_prepare);
    if (release != NULL)
    {
        memcpy(send_buffer[second], release, length);
        send_buffer_len[second] = length;
        HID_BUF_INC(cur_buf_prepare);
    }
    restore_irq(flags);
    return true;
}

void usb_hid_send(usage_page_t usage_page, int id)
{
    uint8_t payload_length;
    uint8_t length;
    static unsigned char press[HID_BUF_SIZE_CMD] USB_DEVBSS_ATTR
        __attribute__((aligned(32)));
    static unsigned char release[HID_BUF_SIZE_CMD] USB_DEVBSS_ATTR
        __attribute__((aligned(32)));
    usb_hid_report_t *report = NULL;

    for (uint8_t report_id = 1; report_id < REPORT_ID_COUNT; report_id++)
        if (usb_hid_reports[report_id].usage_page == usage_page)
        {
            report = &usb_hid_reports[report_id];
            press[0] = report_id;
            break;
        }

    if (!report)
    {
        logf("Unsupported usage_page");
        return;
    }

    logf("Sending cmd 0x%x", id);
    payload_length = report->buf_set(&press[1], id);
    if (payload_length == 0)
        return;
    length = payload_length + 1;
    logf("length %u", length);

    if (report->is_key_released)
    {
        memcpy(release, press, length);
        memset(&release[1], 0, length - 1);
        buf_dump(press, length, "key press");
        buf_dump(release, length, "key release");
        if (!usb_hid_queue_reports(press, length, release))
            return;
    }
    else if (!usb_hid_queue_reports(press, length, NULL))
        return;

    usb_hid_try_send_drv();
}

struct usb_class_driver usb_cdrv_hid = {
    .needs_exclusive_storage = false,
    .needs_cpu_boost = false,
    .config = 1,
    .ep_allocs_size = ARRAYLEN(ep_allocs),
    .ep_allocs = ep_allocs,
    .set_first_interface = usb_hid_set_first_interface,
    .get_config_descriptor = usb_hid_get_config_descriptor,
    .init_connection = usb_hid_init_connection,
    .init = usb_hid_init,
    .disconnect = usb_hid_disconnect,
    .transfer_complete = usb_hid_transfer_complete,
    .control_request = usb_hid_control_request,
};
