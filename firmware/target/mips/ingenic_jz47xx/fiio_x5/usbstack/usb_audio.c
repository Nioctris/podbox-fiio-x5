/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2010 by Amaury Pouly
 *
 * All files in this archive are subject to the GNU General Public License.
 * See the file COPYING in the source tree root for full license agreement.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

/* NOTE
 *
 * This is USBAudio 1.0. USBAudio 2.0 is notably _not backwards compatible!_
 * USBAudio 1.0 over _USB_ 2.0 is perfectly valid!
 *
 * Relevant specifications are USB 2.0 and USB Audio Class 1.0.
 */

#include "string.h"
#include "system.h"
#include "usb_core.h"
#include "usb_drv.h"
#include "kernel.h"
#include "sound.h"
#include "usbstack/usb_class_driver.h"
#include "usb_audio.h"
#include "usb_audio_def.h"
#ifdef FIIO_X5_USB_AUDIO_HS_MICROFRAMES
#include "usb_audio_microframe.h"
#endif
#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
#include "usb_audio_feedback.h"
#endif
#ifdef FIIO_X5_USB_AUDIO_PREBUFFER_POLICY
#include "usb_audio_prebuffer.h"
#include "pcm-internal.h"
#endif
#include "pcm_sampr.h"
#include "audio.h"
#include "sound.h"
#include "stdlib.h"
#include "fixedpoint.h"
#include "misc.h"
#include "settings.h"
#include "core_alloc.h"
#include "pcm_mixer.h"
#include "dsp_core.h"

#define LOGF_ENABLE
#include "logf.h"

// is there a "best practices" for converting between floats and fixed point?
// NOTE: SIGNED
#define TO_16DOT16_FIXEDPT(val) ((int32_t)(val) * (1<<16))
#define TO_DOUBLE(val) ((double)(val) / (1<<16))

#ifndef USB_AUDIO_MAX_PACKET_SIZE
#define USB_AUDIO_MAX_PACKET_SIZE 1023
#endif

#ifndef USB_AUDIO_EP_ALLOC_MAX_PACKET_SIZE
#define USB_AUDIO_EP_ALLOC_MAX_PACKET_SIZE -1
#endif
#ifndef USB_AUDIO_HS_MAX_PACKET_SIZE
#define USB_AUDIO_HS_MAX_PACKET_SIZE USB_AUDIO_MAX_PACKET_SIZE
#endif
#ifndef USB_AUDIO_FS_MAX_PACKET_SIZE
#define USB_AUDIO_FS_MAX_PACKET_SIZE USB_AUDIO_MAX_PACKET_SIZE
#endif

#ifndef USB_AUDIO_FEEDBACK_EP_ALLOC_MAX_PACKET_SIZE
#define USB_AUDIO_FEEDBACK_EP_ALLOC_MAX_PACKET_SIZE -1
#endif

#ifdef FIIO_X5_USB_AUDIO_UAC2
/* Target-gated USB Audio Class 2.0 topology. Keep this independent from the
 * generic UAC1 implementation: the descriptor and control models are not
 * backwards compatible. */
static struct usb_interface_assoc_descriptor ac2_iad =
{
    .bLength            = sizeof(struct usb_interface_assoc_descriptor),
    .bDescriptorType    = USB_DT_INTERFACE_ASSOCIATION,
    .bFirstInterface    = 0,
    .bInterfaceCount    = 2,
    .bFunctionClass     = USB_CLASS_AUDIO,
    .bFunctionSubClass  = 0,
    .bFunctionProtocol  = USB_AUDIO_PROTOCOL_V2,
    .iFunction          = 0,
};

static struct usb_interface_descriptor ac_interface =
{
    .bLength            = sizeof(struct usb_interface_descriptor),
    .bDescriptorType    = USB_DT_INTERFACE,
    .bInterfaceNumber   = 0,
    .bAlternateSetting  = 0,
    .bNumEndpoints      = 0,
    .bInterfaceClass    = USB_CLASS_AUDIO,
    .bInterfaceSubClass = USB_SUBCLASS_AUDIO_CONTROL,
    .bInterfaceProtocol = USB_AUDIO_PROTOCOL_V2,
    .iInterface         = 0,
};

static struct usb_ac2_header ac_header =
{
    .bLength            = sizeof(struct usb_ac2_header),
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AC_HEADER,
    .bcdADC             = 0x0200,
    .bCategory          = USB_AC2_FUNCTION_CONVERTER,
    .wTotalLength       = 0,
    .bmControls         = 0,
};

enum
{
    AC_PLAYBACK_INPUT_TERMINAL_ID = 1,
    AC_PLAYBACK_FEATURE_ID,
    AC_PLAYBACK_OUTPUT_TERMINAL_ID,
    AC_PLAYBACK_CLOCK_SOURCE_ID,
};

static struct usb_ac2_clock_source ac_playback_clock =
{
    .bLength            = sizeof(struct usb_ac2_clock_source),
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AC_CLOCK_SOURCE,
    .bClockId           = AC_PLAYBACK_CLOCK_SOURCE_ID,
    .bmAttributes       = USB_AC2_CLOCK_INTERNAL_PROGRAMMABLE,
    .bmControls         = USB_AC2_CLOCK_FREQ_CONTROL_RW,
    .bAssocTerminal     = 0,
    .iClockSource       = 0,
};

static struct usb_ac2_input_terminal ac_playback_input =
{
    .bLength            = sizeof(struct usb_ac2_input_terminal),
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AC_INPUT_TERMINAL,
    .bTerminalId        = AC_PLAYBACK_INPUT_TERMINAL_ID,
    .wTerminalType      = USB_AC_TERMINAL_STREAMING,
    .bAssocTerminal     = 0,
    .bCSourceId         = AC_PLAYBACK_CLOCK_SOURCE_ID,
    .bNrChannels        = 2,
    .bmChannelConfig    = USB_AC_CHANNELS_LEFT_RIGHT_FRONT,
    .iChannelNames      = 0,
    .bmControls         = 0,
    .iTerminal          = 0,
};

static struct usb_ac2_output_terminal ac_playback_output =
{
    .bLength            = sizeof(struct usb_ac2_output_terminal),
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AC_OUTPUT_TERMINAL,
    .bTerminalId        = AC_PLAYBACK_OUTPUT_TERMINAL_ID,
    .wTerminalType      = USB_AC_OUTPUT_TERMINAL_HEADPHONES,
    .bAssocTerminal     = 0,
    .bSourceId          = AC_PLAYBACK_INPUT_TERMINAL_ID,
    .bCSourceId         = AC_PLAYBACK_CLOCK_SOURCE_ID,
    .bmControls         = 0,
    .iTerminal          = 0,
};

static struct usb_interface_descriptor as_interface_alt_idle_playback =
{
    .bLength            = sizeof(struct usb_interface_descriptor),
    .bDescriptorType    = USB_DT_INTERFACE,
    .bInterfaceNumber   = 0,
    .bAlternateSetting  = 0,
    .bNumEndpoints      = 0,
    .bInterfaceClass    = USB_CLASS_AUDIO,
    .bInterfaceSubClass = USB_SUBCLASS_AUDIO_STREAMING,
    .bInterfaceProtocol = USB_AUDIO_PROTOCOL_V2,
    .iInterface         = 0,
};

static struct usb_interface_descriptor as_interface_alt_playback =
{
    .bLength            = sizeof(struct usb_interface_descriptor),
    .bDescriptorType    = USB_DT_INTERFACE,
    .bInterfaceNumber   = 0,
    .bAlternateSetting  = 1,
#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
    .bNumEndpoints      = 2, /* audio and feedback */
#else
    .bNumEndpoints      = 1,
#endif
    .bInterfaceClass    = USB_CLASS_AUDIO,
    .bInterfaceSubClass = USB_SUBCLASS_AUDIO_STREAMING,
    .bInterfaceProtocol = USB_AUDIO_PROTOCOL_V2,
    .iInterface         = 0,
};

static struct usb_as2_interface as_playback_cs_interface =
{
    .bLength            = sizeof(struct usb_as2_interface),
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AS_GENERAL,
    .bTerminalLink      = AC_PLAYBACK_INPUT_TERMINAL_ID,
    .bmControls         = 0,
    .bFormatType        = USB_AS_FORMAT_TYPE_I,
    .bmFormats          = USB_AC2_FORMAT_PCM,
    .bNrChannels        = 2,
    .bmChannelConfig    = USB_AC_CHANNELS_LEFT_RIGHT_FRONT,
    .iChannelNames      = 0,
};

static struct usb_as2_format_type_i as_playback_format_type_i =
{
    .bLength            = sizeof(struct usb_as2_format_type_i),
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AS_FORMAT_TYPE,
    .bFormatType        = USB_AS_FORMAT_TYPE_I,
    .bSubslotSize       = 2,
    .bBitResolution     = 16,
};

static struct usb_endpoint_descriptor as_iso_audio_out_ep =
{
    .bLength          = sizeof(struct usb_endpoint_descriptor),
    .bDescriptorType  = USB_DT_ENDPOINT,
    .bEndpointAddress = USB_DIR_OUT,
#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
    .bmAttributes     = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_ASYNC |
                        USB_ENDPOINT_USAGE_DATA,
#else
    .bmAttributes     = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_ADAPTIVE |
                        USB_ENDPOINT_USAGE_DATA,
#endif
    .wMaxPacketSize   = 0,
    .bInterval        = 0,
};

static struct usb_as2_iso_ctrldata_endpoint as_iso_ctrldata_samfreq =
{
    .bLength            = sizeof(struct usb_as2_iso_ctrldata_endpoint),
    .bDescriptorType    = USB_DT_CS_ENDPOINT,
    .bDescriptorSubType = USB_AS_EP_GENERAL,
    .bmAttributes       = 0,
    .bmControls         = 0,
    .bLockDelayUnits    = 0,
    .wLockDelay         = 0,
};

#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
static struct usb_endpoint_descriptor as_iso_feedback_in_ep =
{
    .bLength          = sizeof(struct usb_endpoint_descriptor),
    .bDescriptorType  = USB_DT_ENDPOINT,
    .bEndpointAddress = USB_DIR_IN,
    .bmAttributes     = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_NONE |
                        USB_ENDPOINT_USAGE_FEEDBACK,
    .wMaxPacketSize   = 4,
    .bInterval        = 0,
};
#endif

static const struct usb_descriptor_header* const ac_cs_descriptors_list[] =
{
    (struct usb_descriptor_header *)&ac_header,
    (struct usb_descriptor_header *)&ac_playback_clock,
    (struct usb_descriptor_header *)&ac_playback_input,
    (struct usb_descriptor_header *)&ac_playback_output,
};

#define AC_CS_DESCRIPTORS_LIST_SIZE ARRAYLEN(ac_cs_descriptors_list)

static const struct usb_descriptor_header* const usb_descriptors_list[] =
{
    (struct usb_descriptor_header *)&ac2_iad,
    (struct usb_descriptor_header *)&ac_interface,
    (struct usb_descriptor_header *)&ac_header,
    (struct usb_descriptor_header *)&ac_playback_clock,
    (struct usb_descriptor_header *)&ac_playback_input,
    (struct usb_descriptor_header *)&ac_playback_output,
    (struct usb_descriptor_header *)&as_interface_alt_idle_playback,
    (struct usb_descriptor_header *)&as_interface_alt_playback,
    (struct usb_descriptor_header *)&as_playback_cs_interface,
    (struct usb_descriptor_header *)&as_playback_format_type_i,
    (struct usb_descriptor_header *)&as_iso_audio_out_ep,
    (struct usb_descriptor_header *)&as_iso_ctrldata_samfreq,
#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
    (struct usb_descriptor_header *)&as_iso_feedback_in_ep,
#endif
};

#define USB_DESCRIPTORS_LIST_SIZE ARRAYLEN(usb_descriptors_list)
#else
/* Audio Control Interface */
static struct usb_interface_descriptor
    ac_interface =
{
    .bLength            = sizeof(struct usb_interface_descriptor),
    .bDescriptorType    = USB_DT_INTERFACE,
    .bInterfaceNumber   = 0,
    .bAlternateSetting  = 0,
    .bNumEndpoints      = 0,
    .bInterfaceClass    = USB_CLASS_AUDIO,
    .bInterfaceSubClass = USB_SUBCLASS_AUDIO_CONTROL,
    .bInterfaceProtocol = 0,
    .iInterface         = 0
};

/* Audio Control Terminals/Units*/
static struct usb_ac_header ac_header =
{
    .bLength            = USB_AC_SIZEOF_HEADER(1), /* one interface */
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AC_HEADER,
    .bcdADC             = 0x0100, /* Identifies this as usb audio class 1.0 */
    .wTotalLength       = 0, /* fill later */
    .bInCollection      = 1, /* one interface */
    .baInterfaceNr      = {0}, /* fill later */
};

enum
{
    AC_PLAYBACK_INPUT_TERMINAL_ID = 1,
    AC_PLAYBACK_FEATURE_ID,
    AC_PLAYBACK_OUTPUT_TERMINAL_ID,
};

static struct usb_ac_input_terminal ac_playback_input =
{
    .bLength            = sizeof(struct usb_ac_input_terminal),
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AC_INPUT_TERMINAL,
    .bTerminalId        = AC_PLAYBACK_INPUT_TERMINAL_ID,
    .wTerminalType      = USB_AC_TERMINAL_STREAMING,
    .bAssocTerminal     = 0,
    .bNrChannels        = 2,
    .wChannelConfig     = USB_AC_CHANNELS_LEFT_RIGHT_FRONT,
    .iChannelNames      = 0,
    .iTerminal          = 0,
};

static struct usb_ac_output_terminal ac_playback_output =
{
    .bLength            = sizeof(struct usb_ac_output_terminal),
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AC_OUTPUT_TERMINAL,
    .bTerminalId        = AC_PLAYBACK_OUTPUT_TERMINAL_ID,
    .wTerminalType      = USB_AC_OUTPUT_TERMINAL_HEADPHONES,
    .bAssocTerminal     = 0,
#ifdef FIIO_X5_USB_FIXED_DAP_VOLUME
    .bSourceId          = AC_PLAYBACK_INPUT_TERMINAL_ID,
#else
    .bSourceId          = AC_PLAYBACK_FEATURE_ID,
#endif
    .iTerminal          = 0,
};

#ifndef FIIO_X5_USB_FIXED_DAP_VOLUME
/* Feature Unit with 2 logical channels and 1 byte(8 bits) per control */
DEFINE_USB_AC_FEATURE_UNIT(8, 2)

static struct usb_ac_feature_unit_8_2 ac_playback_feature =
{
    .bLength            = sizeof(struct usb_ac_feature_unit_8_2),
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AC_FEATURE_UNIT,
    .bUnitId            = AC_PLAYBACK_FEATURE_ID,
    .bSourceId          = AC_PLAYBACK_INPUT_TERMINAL_ID,
    .bControlSize       = 1, /* by definition */
    .bmaControls        = {
        [0] = USB_AC_FU_MUTE | USB_AC_FU_VOLUME,
        [1] = 0,
        [2] = 0
    },
    .iFeature = 0
};
#endif

/* Audio Streaming Interface */
/* Alternative: no streaming */
static struct usb_interface_descriptor
    as_interface_alt_idle_playback =
{
    .bLength            = sizeof(struct usb_interface_descriptor),
    .bDescriptorType    = USB_DT_INTERFACE,
    .bInterfaceNumber   = 0,
    .bAlternateSetting  = 0,
    .bNumEndpoints      = 0,
    .bInterfaceClass    = USB_CLASS_AUDIO,
    .bInterfaceSubClass = USB_SUBCLASS_AUDIO_STREAMING,
    .bInterfaceProtocol = 0,
    .iInterface         = 0
};

/* Alternative: output streaming */
static struct usb_interface_descriptor
    as_interface_alt_playback =
{
    .bLength            = sizeof(struct usb_interface_descriptor),
    .bDescriptorType    = USB_DT_INTERFACE,
    .bInterfaceNumber   = 0,
    .bAlternateSetting  = 1,
#ifdef USB_AUDIO_ADAPTIVE_MODE
    .bNumEndpoints      = 1,
#else
    .bNumEndpoints      = 2, // iso audio, iso feedback
#endif
    .bInterfaceClass    = USB_CLASS_AUDIO,
    .bInterfaceSubClass = USB_SUBCLASS_AUDIO_STREAMING,
    .bInterfaceProtocol = 0,
    .iInterface         = 0
};

/* Class Specific Audio Streaming Interface */
static struct usb_as_interface
    as_playback_cs_interface =
{
    .bLength            = sizeof(struct usb_as_interface),
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AS_GENERAL,
    .bTerminalLink      = AC_PLAYBACK_INPUT_TERMINAL_ID,
    .bDelay             = 1,
    .wFormatTag         = USB_AS_FORMAT_TYPE_I_PCM
};

static struct usb_as_format_type_i_discrete
    as_playback_format_type_i =
{
    .bLength            = USB_AS_SIZEOF_FORMAT_TYPE_I_DISCRETE((HW_FREQ_44+1)),
    .bDescriptorType    = USB_DT_CS_INTERFACE,
    .bDescriptorSubType = USB_AS_FORMAT_TYPE,
    .bFormatType        = USB_AS_FORMAT_TYPE_I,
    .bNrChannels        = 2, /* Stereo */
    .bSubframeSize      = 2, /* 2 bytes per sample */
    .bBitResolution     = 16, /* all 16-bits are used */
    .bSamFreqType       = (HW_FREQ_44+1),
    .tSamFreq           = {
        // only values 44.1k and higher (array is in descending order)
        [0 ... HW_FREQ_44 ] = {0}, /* filled later */
    }
};

static struct usb_as_iso_audio_endpoint
    as_iso_audio_out_ep =
{
    .bLength          = sizeof(struct usb_as_iso_audio_endpoint),
    .bDescriptorType  = USB_DT_ENDPOINT,
    .bEndpointAddress = USB_DIR_OUT, /* filled later */
#ifdef USB_AUDIO_ADAPTIVE_MODE
    .bmAttributes     = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_ADAPTIVE | USB_ENDPOINT_USAGE_DATA,
#else
    .bmAttributes     = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_ASYNC | USB_ENDPOINT_USAGE_DATA,
#endif
    .wMaxPacketSize   = 0, /* filled later */
    .bInterval        = 0, /* filled later - 1 for full speed, 4 for high-speed */
    .bRefresh         = 0,
    .bSynchAddress    = 0 /* filled later for asynchronous mode */
};

#ifndef USB_AUDIO_ADAPTIVE_MODE
/*
 * Updaing the desired sample frequency:
 *
 * The iso OUT ep is inextricably linked to the feedback iso IN ep
 * when using Asynchronous mode. It periodically describes to the host
 * how fast to send the data.
 *
 * Some notes from the usbaudio 1.0 documentation:
 * - bSyncAddress of the iso OUT ep must be set to the address of the iso IN feedback ep
 * - bSyncAddress of the iso IN feedback ep must be zero
 * - F_f (desired sampling frequency) describes directly the number of samples the endpoint
 *     wants to receive per frame to match the actual sampling frequency F_s
 * - There is a value, (2^(10-P)), which is how often (in 1mS frames) the F_f value will be sent
 * - P appears to be somewhat arbitrary, though the spec wants it to relate the real sample rate
 *     F_s to the master clock rate F_m by the relationship (F_m = F_s * (2^(P-1)))
 * - The above description of P is somewhat moot because of how much buffering we have. I suspect it
 *     was written for devices with essentially zero buffering.
 * - bRefresh of the feedback endpoint descriptor should be set to (10-P). This can range from 1 to 9.
 *     A value of 1 would mean refreshing every 2^1 mS = 2 mS, a value of 9 would mean refreshing every
 *     2^9 mS = 512 mS.
 * - The F_f value should be encoded in "10.10" format, but justified to the leftmost 24 bits,
 *     so it ends up looking like "10.14" format. This format is 3 bytes long. On USB 2.0, it seems that
 *     the USB spec overrides the UAC 1.0 spec here, so high-speed bus operation needs "16.16" format,
 *     in a 4 byte packet.
 */
#define FEEDBACK_UPDATE_RATE_P 5
#define FEEDBACK_UPDATE_RATE_REFRESH (10-FEEDBACK_UPDATE_RATE_P)
#define FEEDBACK_UPDATE_RATE_FRAMES (0x1<<FEEDBACK_UPDATE_RATE_REFRESH)
static struct usb_as_iso_synch_endpoint
    as_iso_synch_in_ep =
{
    .bLength          = sizeof(struct usb_as_iso_synch_endpoint),
    .bDescriptorType  = USB_DT_ENDPOINT,
    .bEndpointAddress = USB_DIR_IN, /* filled later */
    .bmAttributes     = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_NONE | USB_ENDPOINT_USAGE_FEEDBACK,
    .wMaxPacketSize   = 4,
    .bInterval        = 0, /* filled later - 1 or 4 depending on bus speed */
    .bRefresh         = FEEDBACK_UPDATE_RATE_REFRESH, /* This describes how often this ep will update F_f (see above) */
    .bSynchAddress    = 0  /* MUST be zero! */
};
#endif

static struct usb_as_iso_ctrldata_endpoint
    as_iso_ctrldata_samfreq =
{
    .bLength            = sizeof(struct usb_as_iso_ctrldata_endpoint),
    .bDescriptorType    = USB_DT_CS_ENDPOINT,
    .bDescriptorSubType = USB_AS_EP_GENERAL,
    .bmAttributes       = USB_AS_EP_CS_SAMPLING_FREQ_CTL,
    .bLockDelayUnits    = 0, /* undefined */
    .wLockDelay         = 0 /* undefined */
};

static const struct usb_descriptor_header* const ac_cs_descriptors_list[] =
{
    (struct usb_descriptor_header *) &ac_header,
    (struct usb_descriptor_header *) &ac_playback_input,
#ifndef FIIO_X5_USB_FIXED_DAP_VOLUME
    (struct usb_descriptor_header *) &ac_playback_feature,
#endif
    (struct usb_descriptor_header *) &ac_playback_output,
};

#define AC_CS_DESCRIPTORS_LIST_SIZE (sizeof(ac_cs_descriptors_list)/sizeof(ac_cs_descriptors_list[0]))

// TODO: AudioControl Interrupt endpoint to inform the host that changes were made on-device!
// The most immediately useful of this capability is volume and mute changes.
static const struct usb_descriptor_header* const usb_descriptors_list[] =
{
    /* Audio Control */
    (struct usb_descriptor_header *) &ac_interface,
    (struct usb_descriptor_header *) &ac_header,
    (struct usb_descriptor_header *) &ac_playback_input,
#ifndef FIIO_X5_USB_FIXED_DAP_VOLUME
    (struct usb_descriptor_header *) &ac_playback_feature,
#endif
    (struct usb_descriptor_header *) &ac_playback_output,
    /* Audio Streaming */
    /*   Idle Playback */
    (struct usb_descriptor_header *) &as_interface_alt_idle_playback,
    /*   Playback */
    (struct usb_descriptor_header *) &as_interface_alt_playback,
    (struct usb_descriptor_header *) &as_playback_cs_interface,
    (struct usb_descriptor_header *) &as_playback_format_type_i,
#ifdef USB_AUDIO_ADAPTIVE_MODE
    (struct usb_descriptor_header *) &as_iso_audio_out_ep,
    (struct usb_descriptor_header *) &as_iso_ctrldata_samfreq,
#else
    /* NOTE: the order of these three is important for maximum compatibility.
     * Synch ep should follow iso out ep, with ctrldata descriptor coming first. */
    (struct usb_descriptor_header *) &as_iso_ctrldata_samfreq,
    (struct usb_descriptor_header *) &as_iso_audio_out_ep,
    (struct usb_descriptor_header *) &as_iso_synch_in_ep,
#endif
};

#define USB_DESCRIPTORS_LIST_SIZE (sizeof(usb_descriptors_list)/sizeof(usb_descriptors_list[0]))
#endif /* FIIO_X5_USB_AUDIO_UAC2 */

static int usb_interface; /* first interface */
static int usb_as_playback_intf_alt; /* playback streaming interface alternate setting */

static int as_playback_freq_idx; /* audio playback streaming frequency index (in hw_freq_sampr) */

static struct usb_class_driver_ep_allocation ep_allocs[] = {
    /* output isochronous endpoint */
    {.type = USB_ENDPOINT_XFER_ISOC, .dir = DIR_OUT, .optional = false, .mps = USB_AUDIO_EP_ALLOC_MAX_PACKET_SIZE},
#if !defined(USB_AUDIO_ADAPTIVE_MODE) || \
    defined(FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK)
    /* input feedback isochronous endpoint */
    {.type = USB_ENDPOINT_XFER_ISOC, .dir = DIR_IN, .optional = false, .mps = USB_AUDIO_FEEDBACK_EP_ALLOC_MAX_PACKET_SIZE},
#endif
};

#define EP_ISO_OUT (ep_allocs[0].ep)
#if !defined(USB_AUDIO_ADAPTIVE_MODE) || \
    defined(FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK)
#define EP_ISO_FEEDBACK_IN (ep_allocs[1].ep)
#endif

/* number of buffers: 2 is double-buffering (one for usb, one for playback),
 * 3 is triple-buffering (one for usb, one for playback, one for queuing), ... */

/* Samples come in (maximum) 1023 byte chunks. Samples are also 16 bits per channel per sample.
 *
 * One buffer holds (1023 / (2Bx2ch)) = 255 (rounded down) samples
 * So the _maximum_ play time per buffer is (255 / sps).
 * For 44100  Hz: 5.7 mS
 * For 48000  Hz: 5.3 mS
 * For 192000 Hz: 1.3 mS
 *
 * From testing on MacOS (likely to be the toughest customer...) on Designware driver
 * we get data every Frame (so, every millisecond).
 *
 * If we get data every millisecond, we need 1mS to transfer 1.3mS of playback
 * in order to sustain 192 kHz playback!
 * At 44.1 kHz, the requirements are much less - 1mS of data transfer for 5.7mS of playback
 * At 48 kHz, 1mS can transfer 5.3mS of playback.
 *
 * It appears that this is "maximum", but we more likely get "enough for 1mS" every millisecond.
 *
 * Working backwards:
 * 44100 Hz: 45 samples transferred every frame (*2ch * 2bytes) = 180 bytes every frame
 * 48000 Hz: 48 samples transferred every frame (*2ch * 2bytes) = 192 bytes every frame
 * 192000 Hz: *2ch *2bytes = 768 bytes every frame
 *
 * We appear to be more limited by our PCM system's need to gobble up data at startup.
 * This may actually, contrary to intuition, make us need a higher number of buffers
 * for _lower_ sample rates, as we will need more buffers' worth of data up-front due to
 * lower amounts of data in each USB frame (assuming the mixer wants the same amount of data upfront
 * regardless of sample rate).
 *
 * Making the executive decision to only export frequencies 44.1k+.
 */
#ifdef FIIO_X5_USB_AUDIO_BRINGUP
#define NR_BUFFERS      128
#else
#define NR_BUFFERS      32
#endif
#define MINIMUM_BUFFERS_QUEUED 16
/* size of each buffer: must be smaller than 1023 (max isochronous packet size) */
#define BUFFER_SIZE     1023
/* make sure each buffer size is actually a multiple of 32 bytes to avoid any
 * issue with strange alignements */
#define REAL_BUF_SIZE   ALIGN_UP(BUFFER_SIZE, 32)

bool alloc_failed = false;
bool usb_audio_playing = false;
#ifndef FIIO_X5_USB_FIXED_DAP_VOLUME
int tmp_saved_vol;
#ifdef FIIO_X5_USB_DEVICE_VOLUME
static bool preserve_device_volume;
#endif
#endif

/* buffers used for usb, queuing and playback */
static unsigned char *rx_buffer;
int rx_buffer_handle;
/* buffer size */
static int rx_buf_size[NR_BUFFERS]; // only used for debug screen counter now
/* index of the next buffer to play */
static int rx_play_idx;
/* index of the next buffer to fill */
static int rx_usb_idx;
/* playback underflowed ? */
bool playback_audio_underflow;
/* usb overflow ? */
bool usb_rx_overflow;

/* dsp processing buffers */
#define DSP_BUF_SIZE (BUFFER_SIZE*4) // arbitrarily x4
#define REAL_DSP_BUF_SIZE   ALIGN_UP(DSP_BUF_SIZE, 32)
static uint16_t *dsp_buf;
int dsp_buf_handle;
static int dsp_buf_size[NR_BUFFERS];
struct dsp_config *dsp = NULL;
/* Hand the received samples to the mixer untouched */
static volatile bool usb_audio_pure;

/* feedback variables */
#define USB_FRAME_MAX 0x7FF
#define NR_SAMPLES_HISTORY 32
int32_t samples_fb;
int32_t buffers_filled_old;
long buffers_filled_accumulator;
long buffers_filled_accumulator_old;
int buffers_filled_avgcount;
int buffers_filled_avgcount_old;
#ifndef USB_AUDIO_ADAPTIVE_MODE
static uint8_t sendFf[4] USB_DEVBSS_ATTR;
static bool sent_fb_this_frame = false;
#endif
int fb_startframe = 0;
bool send_fb = false;

/* debug screen sample count display variables */
static unsigned long samples_received;
static unsigned long samples_received_last;
static volatile uint16_t usb_peak_left;
static volatile uint16_t usb_peak_right;
#ifdef FIIO_X5_USB_RECORDING
#define USB_RECORD_RING_SIZE 1048576u
#define USB_RECORD_RING_MASK (USB_RECORD_RING_SIZE - 1)
static unsigned char usb_record_ring[USB_RECORD_RING_SIZE];
static volatile uint32_t usb_record_read_pos;
static volatile uint32_t usb_record_write_pos;
static volatile uint32_t usb_record_dropped;
static volatile bool usb_record_enabled;
static struct mutex usb_record_rate_mutex;
static bool usb_record_rate_mutex_initialized;
#endif
int32_t samples_received_report;
int buffers_filled_min;
int buffers_filled_min_last;
int buffers_filled_max;
int buffers_filled_max_last;

/* frame drop recording variables */
static int last_frame = 0;
static int frames_dropped = 0;
static uint32_t packets_received;
static uint32_t packet_status_errors;
static uint32_t bad_packets;
static uint32_t bad_microframe_groups;
static uint32_t ring_drops;
static uint32_t underflow_events;
#ifdef FIIO_X5_USB_AUDIO_HS_MICROFRAMES
#define USB_AUDIO_HS_GROUP_BUFFER_SIZE \
    (USB_AUDIO_HS_MAX_PACKET_SIZE * USB_AUDIO_MICROFRAMES_PER_FRAME)
static unsigned char hs_group_buffer[USB_AUDIO_HS_GROUP_BUFFER_SIZE]
    USB_DEVBSS_ATTR;
static struct usb_audio_microframe_state hs_group_state;
#endif

#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
static struct usb_audio_feedback_state feedback_state;
static uint32_t feedback_packet; /* little endian, as sent */
static uint32_t feedback_packets_sent;
#endif

/* for blocking normal playback */
static bool usbaudio_active = false;

static struct usb_audio_debug_snapshot last_debug_snapshot;
static uint32_t debug_session;

#ifdef FIIO_X5_USB_RECORDING
static void usb_audio_record_capture(const unsigned char *data,
                                     unsigned int length)
{
    uint32_t write_pos;
    uint32_t read_pos;
    unsigned int offset;
    unsigned int first;

    if (!usb_record_enabled || length == 0)
        return;

    write_pos = usb_record_write_pos;
    read_pos = usb_record_read_pos;
    if (length > USB_RECORD_RING_SIZE - (write_pos - read_pos))
    {
        usb_record_dropped += length;
        return;
    }

    offset = write_pos & USB_RECORD_RING_MASK;
    first = MIN(length, USB_RECORD_RING_SIZE - offset);
    memcpy(&usb_record_ring[offset], data, first);
    if (first < length)
        memcpy(usb_record_ring, data + first, length - first);

    asm volatile("sync" ::: "memory");
    usb_record_write_pos = write_pos + length;
}

bool usb_audio_record_start(unsigned long expected_frequency)
{
    int oldlevel;
    bool started = false;

    mutex_lock(&usb_record_rate_mutex);
    if (expected_frequency == usb_audio_get_playback_sampling_frequency())
    {
        oldlevel = disable_irq_save();
        usb_record_enabled = false;
        usb_record_read_pos = 0;
        usb_record_write_pos = 0;
        usb_record_dropped = 0;
        asm volatile("sync" ::: "memory");
        usb_record_enabled = true;
        restore_irq(oldlevel);
        started = true;
    }
    mutex_unlock(&usb_record_rate_mutex);
    return started;
}

void usb_audio_record_stop(void)
{
    int oldlevel = disable_irq_save();
    usb_record_enabled = false;
    asm volatile("sync" ::: "memory");
    restore_irq(oldlevel);
}

size_t usb_audio_record_read(void *buffer, size_t size)
{
    uint32_t read_pos = usb_record_read_pos;
    uint32_t write_pos = usb_record_write_pos;
    unsigned int available = write_pos - read_pos;
    unsigned int offset;
    unsigned int first;

    size = MIN(size, available);
    if (size == 0)
        return 0;

    offset = read_pos & USB_RECORD_RING_MASK;
    first = MIN(size, USB_RECORD_RING_SIZE - offset);
    memcpy(buffer, &usb_record_ring[offset], first);
    if (first < size)
        memcpy((unsigned char *)buffer + first, usb_record_ring, size - first);

    asm volatile("sync" ::: "memory");
    usb_record_read_pos = read_pos + size;
    return size;
}

uint32_t usb_audio_record_dropped_bytes(void)
{
    return usb_record_dropped;
}

bool usb_audio_record_enabled(void)
{
    return usb_record_enabled;
}
#endif

static void usb_audio_capture_debug_snapshot(void)
{
    last_debug_snapshot.session = debug_session;
    last_debug_snapshot.active = usbaudio_active;
    last_debug_snapshot.playing = usb_audio_playing;
    last_debug_snapshot.alternate = usb_as_playback_intf_alt;
    last_debug_snapshot.frequency = hw_freq_sampr[as_playback_freq_idx];
    last_debug_snapshot.bytes_received = samples_received;
    last_debug_snapshot.prebuffered =
        (rx_usb_idx - rx_play_idx + NR_BUFFERS) % NR_BUFFERS;
    last_debug_snapshot.frames_dropped = frames_dropped;
    last_debug_snapshot.packets_received = packets_received;
    last_debug_snapshot.packet_status_errors = packet_status_errors;
    last_debug_snapshot.bad_packets = bad_packets;
    last_debug_snapshot.bad_microframe_groups = bad_microframe_groups;
    last_debug_snapshot.ring_drops = ring_drops;
    last_debug_snapshot.underflow_events = underflow_events;
    last_debug_snapshot.underflow = playback_audio_underflow;
    last_debug_snapshot.overflow = usb_rx_overflow;
#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
    last_debug_snapshot.feedback_packets = feedback_packets_sent;
    last_debug_snapshot.buffer_average = feedback_state.average >> 16;
#endif
    last_debug_snapshot.volume = sound_current(SOUND_VOLUME);
    last_debug_snapshot.alloc_failed = alloc_failed;
#ifdef FIIO_X5_USB_AUDIO_LIVE_DIAGNOSTICS
    /* Read-only live clock/AIC snapshot. Never read REG_AIC_DR: it is the
     * transmit FIFO data register, not telemetry. */
    last_debug_snapshot.cppcr1 = REG_CPM_CPPCR1;
    last_debug_snapshot.i2scdr = REG_CPM_I2SCDR;
    last_debug_snapshot.aic_sr = REG_AIC_SR;
    last_debug_snapshot.aic_i2ssr = REG_AIC_I2SSR;
    last_debug_snapshot.aic_i2sdiv = REG_AIC_I2SDIV;
#endif
}

/* Schematic view of the RX situation:
 * (in case NR_BUFFERS = 4)
 *
 * +--------+      +--------+      +--------+      +--------+
 * |        |      |        |      |        |      |        |
 * | buf[0] | ---> | buf[1] | ---> | buf[2] | ---> | buf[3] | ---> (back to buf[0])
 * |        |      |        |      |        |      |        |
 * +--------+      +--------+      +--------+      +--------+
 *     ^               ^               ^               ^
 *     |               |               |               |
 * rx_play_idx      (buffer         rx_usb_idx      (empty buffer)
 * (buffer being     filled)        (buffer being
 *  played)                          filled)
 *
 * Error handling:
 * in the RX situation, there are two possible errors
 * - playback underflow: playback wants more data but we don't have any to
 *   provide, so we have to stop audio and wait for some prebuffering before
 *   starting again
 * - usb overflow: usb wants to send more data but don't have any more free buffers,
 *   so we have to pause usb reception and wait for some playback buffer to become
 *   free again
 */

#ifdef FIIO_X5_USB_AUDIO_UAC2
static void encode4(uint8_t arr[4], uint32_t value)
{
    arr[0] = value & 0xff;
    arr[1] = (value >> 8) & 0xff;
    arr[2] = (value >> 16) & 0xff;
    arr[3] = (value >> 24) & 0xff;
}

static uint32_t decode4(const uint8_t arr[4])
{
    return arr[0] | ((uint32_t)arr[1] << 8) |
           ((uint32_t)arr[2] << 16) | ((uint32_t)arr[3] << 24);
}
#else
/* USB Audio 1.0 encodes frequencies with 3 bytes. */
static void encode3(uint8_t arr[3], unsigned long freq)
{
    arr[0] = freq & 0xff;
    arr[1] = (freq >> 8) & 0xff;
    arr[2] = (freq >> 16) & 0xff;
}

static unsigned long decode3(uint8_t arr[3])
{
    return arr[0] | (arr[1] << 8) | (arr[2] << 16);
}
#endif

// size is samples per frame!
#ifndef USB_AUDIO_ADAPTIVE_MODE
static void encodeFBfixedpt(uint8_t arr[4], int32_t value, bool portspeed)
{
    uint32_t fixedpt;
    // high-speed
    if (portspeed)
    {
        // Q16.16
        fixedpt = value;

        arr[0] = (fixedpt & 0xFF);
        arr[1] = (fixedpt>>8) & 0xFF;
        arr[2] = (fixedpt>>16) & 0xFF;
        arr[3] = (fixedpt>>24) & 0xFF;
    }
    else // full-speed
    {
        // Q16.16 --> Q10.10 --> Q10.14
        fixedpt = value / (1<<2); // convert from Q16.16 to Q10.14

        // then aligned so it's more like Q10.14
        // NOTE: this line left for posterity
        // fixedpt = fixedpt << (4);

        arr[0] = (fixedpt & 0xFF);
        arr[1] = (fixedpt>>8) & 0xFF;
        arr[2] = (fixedpt>>16) & 0xFF;
    }

}
#endif

static void set_playback_sampling_frequency(unsigned long f)
{
    // only values 44.1k and higher (array is in descending order)
    for(int i = 0; i <= HW_FREQ_44; i++)
    {
        /* compare errors */
        int err = abs((long)hw_freq_sampr[i] - (long)f);
        int best_err = abs((long)hw_freq_sampr[as_playback_freq_idx] - (long)f);
        if(err < best_err)
            as_playback_freq_idx = i;
    }

    logf("usbaudio: set playback sampling frequency to %lu Hz for a requested %lu Hz",
        hw_freq_sampr[as_playback_freq_idx], f);

    mixer_set_frequency(hw_freq_sampr[as_playback_freq_idx]);
}

unsigned long usb_audio_get_playback_sampling_frequency(void)
{
    // logf("usbaudio: get playback sampl freq %lu Hz", hw_freq_sampr[as_playback_freq_idx]);
    return hw_freq_sampr[as_playback_freq_idx];
}

/*
 * Initialize the driver. Called by usb_core_init().
 * Currently initializes the sampling frequency values available
 * to the AudioStreaming interface.
 */
static void usb_audio_init(void)
{
    unsigned int i;
#ifdef FIIO_X5_USB_RECORDING
    if (!usb_record_rate_mutex_initialized)
    {
        mutex_init(&usb_record_rate_mutex);
        usb_record_rate_mutex_initialized = true;
    }
#endif
    /* initialized tSamFreq array */
    logf("usbaudio: (init) supported frequencies");
    // only values 44.1k and higher (array is in descending order)
    for(i = 0; i <= HW_FREQ_44; i++)
    {
        logf("usbaudio: %lu Hz", hw_freq_sampr[i]);
#ifndef FIIO_X5_USB_AUDIO_UAC2
        encode3(as_playback_format_type_i.tSamFreq[i], hw_freq_sampr[i]);
#endif
    }
}

/* Claimed at boot and kept, as the disk's buffers are: see
 * usb_storage_alloc_buffers() */
int usb_audio_alloc_buffers(void)
{
    if (rx_buffer_handle > 0 && dsp_buf_handle > 0)
        return 0;

    rx_buffer_handle = core_alloc(REAL_BUF_SIZE);
    dsp_buf_handle = core_alloc(NR_BUFFERS * REAL_DSP_BUF_SIZE);
    if (rx_buffer_handle <= 0 || dsp_buf_handle <= 0)
    {
        alloc_failed = true;
        return -1;
    }
    alloc_failed = false;

    // "pin" the allocations so that the core does not move them in memory
    core_pin(rx_buffer_handle);
    rx_buffer = core_get_data(rx_buffer_handle);
    core_pin(dsp_buf_handle);
    dsp_buf = core_get_data(dsp_buf_handle);
    return 0;
}

bool usb_audio_buffers_ready(void)
{
    return rx_buffer != NULL && dsp_buf != NULL;
}

/* A codec has to set the DSP up again after each of these */
static unsigned int dsp_claims;

unsigned int usb_audio_get_dsp_claims(void)
{
    return dsp_claims;
}

unsigned int usb_audio_get_out_ep(void)
{
    return EP_ISO_OUT;
}

unsigned int usb_audio_get_in_ep(void)
{
#if defined(USB_AUDIO_ADAPTIVE_MODE) && \
    !defined(FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK)
    return 0;
#else
    return EP_ISO_FEEDBACK_IN;
#endif
}

/*
 * Required function for the class driver.
 *
 * Called by allocate_interfaces_and_endpoints() to
 * tell the class driver what its first interface number is.
 * Returns the number of the interface available for the next
 * class driver to use.
 *
 * We need 2 interfaces, AudioControl and AudioStreaming.
 * Return interface+2.
 */
static int usb_audio_set_first_interface(int interface)
{
    usb_interface = interface;
    logf("usbaudio: usb_interface=%d", usb_interface);
    return interface + 2; /* Audio Control and Audio Streaming */
}

/*
 * Required function for the class driver.
 *
 * Called by request_handler_device_get_descriptor(), which expects
 * this function to fill *dest with the configuration descriptor for this
 * class driver.
 *
 * Return the size of this descriptor in bytes.
 */
static int usb_audio_get_config_descriptor(unsigned char *dest, int max_packet_size)
{
    unsigned int i;
    unsigned char *orig_dest = dest;

    logf("get config descriptors");

    /** Configuration */

    /* header */
#ifdef FIIO_X5_USB_AUDIO_UAC2
    ac2_iad.bFirstInterface = usb_interface;
#else
    ac_header.baInterfaceNr[0] = usb_interface + 1;
#endif

    /* audio control interface */
    ac_interface.bInterfaceNumber = usb_interface;

    /* compute total size of AC headers*/
    ac_header.wTotalLength = 0;
    for(i = 0; i < AC_CS_DESCRIPTORS_LIST_SIZE; i++)
        ac_header.wTotalLength += ac_cs_descriptors_list[i]->bLength;

    /* audio streaming */
    as_interface_alt_idle_playback.bInterfaceNumber = usb_interface + 1;
    as_interface_alt_playback.bInterfaceNumber = usb_interface + 1;

    /* endpoints */
#ifdef FIIO_X5_USB_AUDIO_UAC2
    bool descriptor_high_speed = max_packet_size == 512;
#ifdef FIIO_X5_USB_AUDIO_HS_MICROFRAMES
    as_iso_audio_out_ep.wMaxPacketSize = descriptor_high_speed ?
        USB_AUDIO_HS_MAX_PACKET_SIZE : USB_AUDIO_FS_MAX_PACKET_SIZE;
#else
    as_iso_audio_out_ep.wMaxPacketSize = USB_AUDIO_MAX_PACKET_SIZE;
#endif
#else
    as_iso_audio_out_ep.wMaxPacketSize = USB_AUDIO_MAX_PACKET_SIZE;
#endif
    as_iso_audio_out_ep.bEndpointAddress = EP_ISO_OUT;
#ifdef USB_AUDIO_ADAPTIVE_MODE
#ifndef FIIO_X5_USB_AUDIO_UAC2
    as_iso_audio_out_ep.bSynchAddress = 0;
#endif
#else
    as_iso_audio_out_ep.bSynchAddress = EP_ISO_FEEDBACK_IN;
    as_iso_synch_in_ep.bEndpointAddress = EP_ISO_FEEDBACK_IN;
    as_iso_synch_in_ep.bSynchAddress = 0;
#endif

    /** Endpoint Interval calculation:
     * typically sampling frequency is 44100 Hz and top is 192000 Hz, which
     * account for typical 44100*2(stereo)*2(16-bit) ~= 180 kB/s
     * and top 770 kB/s. Since there are ~1000 frames per seconds and maximum
     * packet size is set to 1023, one transaction per frame is good enough
     * for over 1 MB/s.
     * Recall that actual is 2^(bInterval - 1) */

    /* In simpler language, This is intended to emulate full-speed's
     * one-packet-per-frame rate on high-speed, where we have multiple microframes per millisecond.
     */
#ifdef FIIO_X5_USB_AUDIO_UAC2
#ifdef FIIO_X5_USB_AUDIO_HS_MICROFRAMES
    as_iso_audio_out_ep.bInterval = 1;
#else
    as_iso_audio_out_ep.bInterval = descriptor_high_speed ? 4 : 1;
#endif
#ifndef USB_AUDIO_ADAPTIVE_MODE
    as_iso_synch_in_ep.bInterval = descriptor_high_speed ? 4 : 1; // per spec
#endif
#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
    as_iso_feedback_in_ep.bEndpointAddress = EP_ISO_FEEDBACK_IN;
    as_iso_feedback_in_ep.bInterval = descriptor_high_speed ? 4 : 1; /* 1 ms */
#endif
    logf("usbaudio: descriptor_speed=%s mps=%u interval=%u",
         descriptor_high_speed?"hs":"fs",
         as_iso_audio_out_ep.wMaxPacketSize,
         as_iso_audio_out_ep.bInterval);
#else
    (void)max_packet_size;
    as_iso_audio_out_ep.bInterval = usb_drv_port_speed() ? 4 : 1;
#ifndef USB_AUDIO_ADAPTIVE_MODE
    as_iso_synch_in_ep.bInterval = usb_drv_port_speed() ? 4 : 1; // per spec
#endif
    logf("usbaudio: port_speed=%s", usb_drv_port_speed()?"hs":"fs");
#endif

    /** Packing */
    for(i = 0; i < USB_DESCRIPTORS_LIST_SIZE; i++)
    {
        memcpy(dest, usb_descriptors_list[i], usb_descriptors_list[i]->bLength);
        dest += usb_descriptors_list[i]->bLength;
    }

    return dest - orig_dest;
}

static void playback_audio_get_more(const void **start, size_t *size)
{
    /* if there are no more filled buffers, playback has just underflowed */
    if(rx_play_idx == rx_usb_idx)
    {
        logf("usbaudio: playback underflow");
        underflow_events++;
        playback_audio_underflow = true;
        *start = NULL;
        *size = 0;
        return;
    }

    /* give buffer and advance */
    logf("usbaudio: buf adv");
    *start = dsp_buf + (rx_play_idx * REAL_DSP_BUF_SIZE/sizeof(*dsp_buf));
    *size = dsp_buf_size[rx_play_idx];
    rx_play_idx = (rx_play_idx + 1) % NR_BUFFERS;

    /* if usb RX buffers had overflowed, we can start to receive again
     * guard against IRQ to avoid race with completion usb completion (although
     * this function is probably running in IRQ context anyway) */
    int oldlevel = disable_irq_save();
    if(usb_rx_overflow)
    {
        logf("usbaudio: recover usb rx overflow");
        usb_rx_overflow = false;
        usb_drv_recv_nonblocking(EP_ISO_OUT, rx_buffer, BUFFER_SIZE);
    }
    restore_irq(oldlevel);
}

#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
/* The endpoint is kept loaded: each completion queues the next value. */
static void usb_audio_send_feedback(void)
{
    bool high_speed = usb_drv_port_speed();

    feedback_packet = usb_audio_feedback_value(&feedback_state,
        hw_freq_sampr[as_playback_freq_idx], high_speed);
    usb_drv_send_nonblocking(EP_ISO_FEEDBACK_IN, &feedback_packet,
                             sizeof(feedback_packet));
}

/* One group was queued. The level means nothing while prebuffering. */
static void usb_audio_track_level(void)
{
    if (playback_audio_underflow)
        usb_audio_feedback_reset(&feedback_state);
    else
        usb_audio_feedback_update(&feedback_state,
                                  usb_audio_get_prebuffering());
}
#endif

static void usb_audio_start_playback(void)
{
    debug_session++;
    usb_audio_playing = true;
    usb_rx_overflow = false;
    playback_audio_underflow = true;
    rx_play_idx = 0;
    rx_usb_idx = 0;

    // feedback initialization
    fb_startframe = usb_drv_get_frame_number();
    samples_fb = 0;
    samples_received_report = 0;

    // debug screen transport counters
    frames_dropped = 0;
    packets_received = 0;
    packet_status_errors = 0;
    bad_packets = 0;
    bad_microframe_groups = 0;
    ring_drops = 0;
    underflow_events = 0;
    last_frame = -1;
#ifdef FIIO_X5_USB_AUDIO_HS_MICROFRAMES
    usb_audio_microframe_reset(&hs_group_state);
#endif
    buffers_filled_min = -1;
    buffers_filled_min_last = -1;
    buffers_filled_max = -1;
    buffers_filled_max_last = -1;

    // debug screen info - sample counters
    samples_received = 0;
    samples_received_last = 0;
    usb_peak_left = 0;
    usb_peak_right = 0;

    // TODO: implement recording from the USB stream
#if (INPUT_SRC_CAPS != 0)
    audio_set_input_source(AUDIO_SRC_PLAYBACK, SRCF_PLAYBACK);
    audio_set_output_source(AUDIO_SRC_PLAYBACK);
#endif
    logf("usbaudio: start playback at %lu Hz", hw_freq_sampr[as_playback_freq_idx]);
    mixer_set_frequency(hw_freq_sampr[as_playback_freq_idx]);
    mixer_channel_set_amplitude(PCM_MIXER_CHAN_USBAUDIO, MIX_AMP_UNITY);

#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
    feedback_packets_sent = 0;
    usb_audio_feedback_reset(&feedback_state);
    usb_audio_send_feedback();
#endif
    usb_drv_recv_nonblocking(EP_ISO_OUT, rx_buffer, BUFFER_SIZE);
}

static void usb_audio_stop_playback(void)
{
    logf("usbaudio: stop playback");
    if(usb_audio_playing)
    {
        usb_audio_capture_debug_snapshot();
        mixer_channel_stop(PCM_MIXER_CHAN_USBAUDIO);
        usb_audio_playing = false;
    }
    send_fb = false;
}

/*
 * Called by control_request_handler_drivers().
 * Deal with changing the interface between control and streaming.
 *
 * Return 0 for success, -1 otherwise.
 */
static int usb_audio_set_interface(int intf, int alt)
{
    if(intf == usb_interface)
    {
        if(alt != 0)
        {
            logf("usbaudio: control interface has no alternate %d", alt);
            return -1;
        }

        return 0;
    }
    if(intf == (usb_interface + 1))
    {
        if(alt < 0 || alt > 1)
        {
            logf("usbaudio: playback interface has no alternate %d", alt);
            return -1;
        }
        usb_as_playback_intf_alt = alt;

        if(usb_as_playback_intf_alt == 1)
            usb_audio_start_playback();
        else
            usb_audio_stop_playback();
        logf("usbaudio: use playback alternate %d", alt);

        return 0;
    }
    else
    {
        logf("usbaudio: interface %d has no alternate", intf);
        return -1;
    }
}

/*
 * Called by control_request_handler_drivers().
 * Get the alternate of the given interface.
 *
 * Return the alternate of the given interface, -1 if unknown.
 */
static int usb_audio_get_interface(int intf)
{
    if(intf == usb_interface)
    {
        logf("usbaudio: control interface alternate is 0");
        return 0;
    }
    else if(intf == (usb_interface + 1))
    {
        logf("usbaudio: playback interface alternate  is %d", usb_as_playback_intf_alt);
        return usb_as_playback_intf_alt;
    }
    else
    {
        logf("usbaudio: unknown interface %d", intf);
        return -1;
    }
}

int usb_audio_get_main_intf(void)
{
    return usb_interface;
}

int usb_audio_get_alt_intf(void)
{
    return usb_as_playback_intf_alt;
}

int32_t usb_audio_get_samplesperframe(void)
{
    return samples_fb;
}

int32_t usb_audio_get_samples_rx_perframe(void)
{
    return samples_received_report;
}

#ifdef FIIO_X5_USB_AUDIO_UAC2
#define UAC2_RATE_COUNT (HW_FREQ_44 + 1)
#define UAC2_RATE_RANGE_SIZE (2 + UAC2_RATE_COUNT * 12)

static bool usb_audio_uac2_clock_request(struct usb_ctrlrequest *req,
                                         uint8_t *reqdata,
                                         size_t reqdata_size)
{
    const bool input = (req->bRequestType & USB_DIR_IN) == USB_DIR_IN;

    if (req->wValue != (USB_AC2_CLOCK_FREQ_CONTROL << 8))
    {
        logf("usbaudio2: invalid clock selector/channel");
        return false;
    }

    if (req->bRequest == USB_AC2_REQUEST_CUR)
    {
        if (input)
        {
            if (req->wLength != 4 || reqdata_size < 4)
            {
                logf("usbaudio2: invalid GET_CUR length");
                usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
                return true;
            }
            encode4(reqdata, usb_audio_get_playback_sampling_frequency());
            usb_core_control_response(USB_CONTROL_ACK, reqdata, 4);
            return true;
        }

        if (req->wLength != 4 || reqdata_size != 4)
        {
            logf("usbaudio2: invalid SET_CUR length");
            return false;
        }

        if (usb_as_playback_intf_alt != 0)
        {
            logf("usbaudio2: rate change requires inactive AS interface");
            return false;
        }

        uint32_t requested = decode4(reqdata);
        bool advertised = false;
        for (int i = 0; i < UAC2_RATE_COUNT; ++i)
            if (requested == hw_freq_sampr[i])
                advertised = true;
        if (!advertised)
        {
            logf("usbaudio2: unadvertised sampling freq %lu",
                 (unsigned long)requested);
            return false;
        }

#ifdef FIIO_X5_USB_RECORDING
        mutex_lock(&usb_record_rate_mutex);
        if (requested != usb_audio_get_playback_sampling_frequency())
            usb_audio_record_stop();
#endif
        set_playback_sampling_frequency(requested);
#ifdef FIIO_X5_USB_RECORDING
        mutex_unlock(&usb_record_rate_mutex);
#endif
        usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
        return true;
    }

    if (req->bRequest == USB_AC2_REQUEST_RANGE)
    {
        unsigned int response_size = MIN(req->wLength, UAC2_RATE_RANGE_SIZE);
        static const uint32_t rates[UAC2_RATE_COUNT] = {
            44100, 48000, 88200, 96000,
        };
        uint8_t range[UAC2_RATE_RANGE_SIZE];

        if (!input || req->wLength == 0 || reqdata_size < response_size)
        {
            logf("usbaudio2: invalid RANGE direction/length");
            if (input)
            {
                usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
                return true;
            }
            return false;
        }

        range[0] = UAC2_RATE_COUNT;
        range[1] = 0;
        for (int i = 0; i < UAC2_RATE_COUNT; ++i)
        {
            unsigned int offset = 2 + i * 12;
            encode4(range + offset, rates[i]);
            encode4(range + offset + 4, rates[i]);
            encode4(range + offset + 8, 0);
        }
        memcpy(reqdata, range, response_size);
        usb_core_control_response(USB_CONTROL_ACK, reqdata, response_size);
        return true;
    }

    logf("usbaudio2: invalid clock request 0x%x", req->bRequest);
    return false;
}

static bool usb_audio_endpoint_request(struct usb_ctrlrequest* req,
                                       uint8_t* reqdata,
                                       size_t reqdata_size)
{
    (void)req;
    (void)reqdata;
    (void)reqdata_size;
    logf("usbaudio2: endpoint controls are not supported");
    return false;
}
#else
static bool usb_audio_as_ctrldata_endpoint_request(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    /* only support sampling frequency */
    if(req->wValue != (USB_AS_EP_CS_SAMPLING_FREQ_CTL << 8))
    {
        logf("usbaudio: endpoint only handles sampling frequency control");
        return false;
    }

    switch(req->bRequest)
    {
        case USB_AC_SET_CUR:
        {
            unsigned long requested;
            bool advertised = false;

            if((req->bRequestType & USB_DIR_IN) != USB_DIR_OUT ||
               req->wLength != 3 || reqdata_size != 3)
            {
                logf("usbaudio: bad SET_CUR direction/length");
                return false;
            }
            requested = decode3(reqdata);
            for(int i = 0; i <= HW_FREQ_44; ++i)
                if(requested == hw_freq_sampr[i])
                    advertised = true;
            if(!advertised)
            {
                logf("usbaudio: unadvertised sampling freq %lu", requested);
                return false;
            }
            logf("usbaudio: SET_CUR sampling freq");
#ifdef FIIO_X5_USB_RECORDING
            /* Capture must stop before the rate index/clock changes; otherwise
             * new-rate PCM can be appended to the old-rate WAV. The UI worker
             * finalizes the drained ring and starts a new file if requested. */
            mutex_lock(&usb_record_rate_mutex);
            if(requested != usb_audio_get_playback_sampling_frequency())
                usb_audio_record_stop();
#endif
            set_playback_sampling_frequency(requested);
#ifdef FIIO_X5_USB_RECORDING
            mutex_unlock(&usb_record_rate_mutex);
#endif
            usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
            return true;
        }

        case USB_AC_GET_CUR:
            if((req->bRequestType & USB_DIR_IN) != USB_DIR_IN ||
               req->wLength != 3)
            {
                logf("usbaudio: bad length for GET_CUR");
                usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
                return true;
            }
            logf("usbaudio: GET_CUR sampling freq");
            encode3(reqdata, usb_audio_get_playback_sampling_frequency());
            usb_core_control_response(USB_CONTROL_ACK, reqdata, 3);

            return true;

        default:
            logf("usbaudio: unhandled ep req 0x%x", req->bRequest);
    }

    return false;
}

static bool usb_audio_endpoint_request(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    int ep = req->wIndex & 0xff;

    if(ep == EP_ISO_OUT)
        return usb_audio_as_ctrldata_endpoint_request(req, reqdata, reqdata_size);
    else
    {
        logf("usbaudio: unhandled ep req (ep=%d)", ep);
        return false;
    }
}
#endif /* FIIO_X5_USB_AUDIO_UAC2 */

#ifndef FIIO_X5_USB_FIXED_DAP_VOLUME
static bool feature_unit_set_mute(int value, uint8_t cmd)
{
    if(cmd != USB_AC_CUR_REQ)
    {
        logf("usbaudio: feature unit MUTE control only has a CUR setting");
        return false;
    }

    if(value == 1)
    {
        logf("usbaudio: mute !");
        tmp_saved_vol = sound_current(SOUND_VOLUME);

        // setvol does range checking for us!
        global_status.volume = sound_min(SOUND_VOLUME);
        setvol();
        return true;
    }
    else if(value == 0)
    {
        logf("usbaudio: not muted !");

        // setvol does range checking for us!
        global_status.volume = tmp_saved_vol;
        setvol();
        return true;
    }
    else
    {
        logf("usbaudio: invalid value for CUR setting of feature unit (%d)", value);
        return false;
    }
}

static bool feature_unit_get_mute(int *value, uint8_t cmd)
{
    if(cmd != USB_AC_CUR_REQ)
    {
        logf("usbaudio: feature unit MUTE control only has a CUR setting");
        return false;
    }

    *value = (sound_current(SOUND_VOLUME) == sound_min(SOUND_VOLUME));
    return true;
}

/*
* USB volume is a signed 16-bit value, -127.9961 dB (0x8001) to +127.9961 dB (0x7FFF)
* in steps of 1/256 dB (0.00390625 dB)
*
* We need to account for different devices having different numbers of decimals
*/
// TODO: do we need to explicitly round these? Will we have a "walking" round conversion issue?
//       Step values of 1 dB (and multiples), and 0.5 dB should be able to be met exactly,
//       presuming that it starts on an even number.
static int usb_audio_volume_to_db(int vol, int numdecimals)
{
    int tmp = (signed long)((signed short)vol * ipow(10, numdecimals)) / 256;
    // logf("vol=0x%04X, numdecimals=%d, tmp=%d", vol, numdecimals, tmp);
    return tmp;
}
static int db_to_usb_audio_volume(int db, int numdecimals)
{
    int tmp = (signed long)(db * 256) / ipow(10, numdecimals);
    // logf("db=%d, numdecimals=%d, tmpTodB=%d", db, numdecimals, usb_audio_volume_to_db(tmp, numdecimals));
    return tmp;
}

#if defined(DEBUG) || (defined(LOGF_ENABLE) && defined(ROCKBOX_HAS_LOGF))
static const char *usb_audio_ac_ctl_req_str(uint8_t cmd)
{
    switch(cmd)
    {
        case USB_AC_CUR_REQ: return "CUR";
        case USB_AC_MIN_REQ: return "MIN";
        case USB_AC_MAX_REQ: return "MAX";
        case USB_AC_RES_REQ: return "RES";
        case USB_AC_MEM_REQ: return "MEM";
        default: return "<unknown>";
    }
}
#endif

static bool feature_unit_set_volume(int value, uint8_t cmd)
{
    if(cmd != USB_AC_CUR_REQ)
    {
        logf("usbaudio: feature unit VOLUME doesn't support %s setting", usb_audio_ac_ctl_req_str(cmd));
        return false;
    }

    logf("usbaudio: set volume=%d dB", usb_audio_volume_to_db(value, sound_numdecimals(SOUND_VOLUME)));

#ifdef FIIO_X5_USB_DEVICE_VOLUME
    /* Windows restores its cached endpoint volume while opening a new USB
     * Audio connection.  Keep the volume loaded from the player settings for
     * that first request; later host volume changes remain fully functional. */
    if (preserve_device_volume)
    {
        preserve_device_volume = false;
        logf("usbaudio: preserving device volume=%d dB",
             sound_current(SOUND_VOLUME));
        return true;
    }
#endif

    // setvol does range checking for us!
    // we cannot guarantee the host will send us a volume within our range
    global_status.volume = usb_audio_volume_to_db(value, sound_numdecimals(SOUND_VOLUME));
    setvol();
    return true;
}

static bool feature_unit_get_volume(int *value, uint8_t cmd)
{
    switch(cmd)
    {
        case USB_AC_CUR_REQ: *value = db_to_usb_audio_volume(sound_current(SOUND_VOLUME), sound_numdecimals(SOUND_VOLUME)); break;
        case USB_AC_MIN_REQ: *value = db_to_usb_audio_volume(sound_min(SOUND_VOLUME), sound_numdecimals(SOUND_VOLUME)); break;
        case USB_AC_MAX_REQ: *value = db_to_usb_audio_volume(sound_max(SOUND_VOLUME), sound_numdecimals(SOUND_VOLUME)); break;
        case USB_AC_RES_REQ: *value = db_to_usb_audio_volume(sound_steps(SOUND_VOLUME), sound_numdecimals(SOUND_VOLUME)); break;
        default:
            logf("usbaudio: feature unit VOLUME doesn't support %s setting", usb_audio_ac_ctl_req_str(cmd));
            return false;
    }

    // logf("usbaudio: get %s volume=%d dB", usb_audio_ac_ctl_req_str(cmd), usb_audio_volume_to_db(*value, sound_numdecimals(SOUND_VOLUME)));
    return true;
}
#endif /* !FIIO_X5_USB_FIXED_DAP_VOLUME */

int usb_audio_get_cur_volume(void)
{
#ifdef FIIO_X5_USB_FIXED_DAP_VOLUME
    return sound_current(SOUND_VOLUME);
#else
    int vol;
    feature_unit_get_volume(&vol, USB_AC_CUR_REQ);
    return usb_audio_volume_to_db(vol, sound_numdecimals(SOUND_VOLUME));
#endif
}

bool usb_audio_get_muted(void)
{
    return sound_current(SOUND_VOLUME) == sound_min(SOUND_VOLUME);
}

int usb_audio_get_buffer_capacity(void)
{
    return NR_BUFFERS;
}

void usb_audio_take_peak_levels(uint16_t *left, uint16_t *right)
{
    int oldlevel = disable_irq_save();
    uint16_t l = usb_peak_left;
    uint16_t r = usb_peak_right;
    usb_peak_left = 0;
    usb_peak_right = 0;
    restore_irq(oldlevel);

    if (left != NULL)
        *left = l;
    if (right != NULL)
        *right = r;
}

#ifndef FIIO_X5_USB_FIXED_DAP_VOLUME
static bool usb_audio_set_get_feature_unit(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    (void)reqdata_size; /* should check this? */

    int channel = req->wValue & 0xff;
    int selector = req->wValue >> 8;
    uint8_t cmd = (req->bRequest & ~USB_AC_GET_REQ);
    int value = 0;
    int i;
    bool handled;

    /* master channel only */
    if(channel != 0)
    {
        logf("usbaudio: set/get on feature unit only apply to master channel (%d)", channel);
        return false;
    }
    /* selectors */
    /* all send/received values are integers already - read data if necessary and store in it in an integer */
    if(req->bRequest & USB_AC_GET_REQ)
    {
        /* get */
        switch(selector)
        {
            case USB_AC_FU_MUTE:
                handled = (req->wLength == 1) && feature_unit_get_mute(&value, cmd);
                break;
            case USB_AC_VOLUME_CONTROL:
                handled = (req->wLength == 2) && feature_unit_get_volume(&value, cmd);
                break;
            default:
                handled = false;
                logf("usbaudio: unhandled control selector of feature unit (0x%x)", selector);
                break;
        }

        if(!handled)
        {
            logf("usbaudio: unhandled get control 0x%x selector 0x%x of feature unit", cmd, selector);
            usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
            return true;
        }

        if(req->wLength == 0 || req->wLength > 4)
        {
            logf("usbaudio: get data payload size is invalid (%d)", req->wLength);
            return false;
        }

        for(i = 0; i < req->wLength; i++)
            reqdata[i] = (value >> (8 * i)) & 0xff;

        usb_core_control_response(USB_CONTROL_ACK, reqdata, req->wLength);
        return true;
    }
    else
    {
        /* set */
        if(req->wLength == 0 || req->wLength > 4)
        {
            logf("usbaudio: set data payload size is invalid (%d)", req->wLength);
            return false;
        }

        for(i = 0; i < req->wLength; i++)
            value = value | (reqdata[i] << (i * 8));

        switch(selector)
        {
            case USB_AC_FU_MUTE:
                handled = (req->wLength == 1) && feature_unit_set_mute(value, cmd);
                break;
            case USB_AC_VOLUME_CONTROL:
                handled = (req->wLength == 2) && feature_unit_set_volume(value, cmd);
                break;
            default:
                handled = false;
                logf("usbaudio: unhandled control selector of feature unit (0x%x)", selector);
                break;
        }

        if(!handled) {
            logf("usbaudio: unhandled set control 0x%x selector 0x%x of feature unit", cmd, selector);
            usb_core_control_response(USB_CONTROL_STALL, NULL, 0);
        } else {
            usb_core_control_response(USB_CONTROL_ACK, NULL, 0);
        }

        return true;
    }
}
#endif /* !FIIO_X5_USB_FIXED_DAP_VOLUME */

static bool usb_audio_ac_set_get_request(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
#ifdef FIIO_X5_USB_AUDIO_UAC2
    if ((req->wIndex >> 8) == AC_PLAYBACK_CLOCK_SOURCE_ID)
        return usb_audio_uac2_clock_request(req, reqdata, reqdata_size);

    /* The UAC2 fixed-gain topology has no Feature Unit or other controllable
     * entity. Reject stale host requests rather than exposing DAP gain. */
    logf("usbaudio2: rejects entity %d", req->wIndex >> 8);
    return false;
#elif defined(FIIO_X5_USB_FIXED_DAP_VOLUME)
    /* This topology has no Feature Unit. Reject every stale/cached entity
     * request so no USB control transfer can reach global_status or setvol. */
    (void)req;
    (void)reqdata;
    (void)reqdata_size;
    logf("usbaudio: fixed DAP gain rejects entity %d", req->wIndex >> 8);
    return false;
#else
    switch(req->wIndex >> 8)
    {
        case AC_PLAYBACK_FEATURE_ID:
            return usb_audio_set_get_feature_unit(req, reqdata, reqdata_size);
        default:
            logf("usbaudio: unhandled set/get on entity %d", req->wIndex >> 8);
            return false;
    }
#endif
}

static bool usb_audio_interface_request(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    int intf = req->wIndex & 0xff;

    if(intf == usb_interface)
    {
        switch(req->bRequest)
        {
#ifdef FIIO_X5_USB_AUDIO_UAC2
            case USB_AC2_REQUEST_CUR:
            case USB_AC2_REQUEST_RANGE:
#else
            case USB_AC_SET_CUR: case USB_AC_SET_MIN: case USB_AC_SET_MAX: case USB_AC_SET_RES:
            case USB_AC_SET_MEM: case USB_AC_GET_CUR: case USB_AC_GET_MIN: case USB_AC_GET_MAX:
            case USB_AC_GET_RES: case USB_AC_GET_MEM:
#endif
                return usb_audio_ac_set_get_request(req, reqdata, reqdata_size);
            default:
                logf("usbaudio: unhandled ac intf req 0x%x", req->bRequest);
                return false;
        }
    }
    else
    {
        logf("usbaudio: unhandled intf req (intf=%d)", intf);
        return false;
    }
}

/*
 * Called by control_request_handler_drivers().
 * Pass control requests down to the appropriate functions.
 *
 * Return true if this driver handles the request, false otherwise.
 */
static bool usb_audio_control_request(struct usb_ctrlrequest* req, uint8_t* reqdata, size_t reqdata_size)
{
    if ((req->bRequestType & USB_TYPE_MASK) != USB_TYPE_CLASS)
        return false;

    switch(req->bRequestType & USB_RECIP_MASK)
    {
        case USB_RECIP_ENDPOINT:
            return usb_audio_endpoint_request(req, reqdata, reqdata_size);
        case USB_RECIP_INTERFACE:
            return usb_audio_interface_request(req, reqdata, reqdata_size);
        default:
            logf("usbaudio: unhandled req type 0x%x", req->bRequestType);
            return false;
    }
}

/*
 * Called by usb_core_do_set_config() when the
 * connection is ready to be used. Currently just sets
 * the audio sample rate to default.
 */
static int usb_audio_init_connection(void)
{
    logf("usbaudio: init connection");

    if (!usb_audio_buffers_ready())
        return -1;

    /* The player's own music stays off until the computer is gone */
    audio_stop();
    dsp_claims++;

    usbaudio_active = true;
    dsp = dsp_get_config(CODEC_IDX_AUDIO);
    dsp_configure(dsp, DSP_RESET, 0);
    dsp_configure(dsp, DSP_SET_STEREO_MODE, STEREO_INTERLEAVED);
    dsp_configure(dsp, DSP_SET_SAMPLE_DEPTH, 16);
#ifdef HAVE_PITCHCONTROL
    sound_set_pitch(PITCH_SPEED_100);
    dsp_set_timestretch(PITCH_SPEED_100);
#endif

    usb_as_playback_intf_alt = 0;
#ifdef USB_AUDIO_ADAPTIVE_MODE
    /* Keep the initial hardware rate aligned with the first advertised
     * discrete format. Windows does not always issue SET_CUR for that rate. */
    set_playback_sampling_frequency(hw_freq_sampr[0]);
#else
    set_playback_sampling_frequency(HW_SAMPR_DEFAULT);
#endif
#ifndef FIIO_X5_USB_FIXED_DAP_VOLUME
    tmp_saved_vol = sound_current(SOUND_VOLUME);
#ifdef FIIO_X5_USB_DEVICE_VOLUME
    preserve_device_volume = true;
#endif
#endif
    usb_audio_playing = false;
    return 0;
}

/*
 * Called by usb_core_exit() AND usb_core_do_set_config().
 *
 * Indicates to the Class driver that the connection is no
 * longer active. Currently just calls usb_audio_stop_playback().
 */
static void usb_audio_disconnect(void)
{
    logf("usbaudio: disconnect");

    if(!usbaudio_active)
        return;

    usb_audio_capture_debug_snapshot();
    usb_audio_stop_playback();
    usbaudio_active = false;
}

void usb_audio_set_pure(bool enable)
{
    usb_audio_pure = enable;
}

bool usb_audio_get_active(void)
{
    return usbaudio_active;
}

void usb_audio_get_debug_snapshot(struct usb_audio_debug_snapshot *snapshot)
{
    if (usbaudio_active)
        usb_audio_capture_debug_snapshot();
    *snapshot = last_debug_snapshot;
}

bool usb_audio_get_alloc_failed(void)
{
    return alloc_failed;
}

bool usb_audio_get_playing(void)
{
    return usb_audio_playing;
}

/* determine if enough prebuffering has been done to restart audio */
bool prebuffering_done(void)
{
    int diff = (rx_usb_idx - rx_play_idx + NR_BUFFERS) % NR_BUFFERS;
#ifdef FIIO_X5_USB_AUDIO_PREBUFFER_POLICY
    /* JZ4760's 2,048-sample mixer consumes one frame per ordinary callback,
     * but synchronously prepares two frames when the PCM engine is stopped.
     * Do not start a channel with less data than that atomic demand. */
    return usb_audio_prebuffer_ready(diff, pcm_is_playing());
#else
    /* restart audio if at least MINIMUM_BUFFERS_QUEUED buffers are filled */
    return diff >= MINIMUM_BUFFERS_QUEUED;
#endif
}

int usb_audio_get_prebuffering(void)
{
    return (rx_usb_idx - rx_play_idx + NR_BUFFERS) % NR_BUFFERS;
}

int32_t usb_audio_get_prebuffering_avg(void)
{
    if (buffers_filled_avgcount == 0)
    {
        return TO_16DOT16_FIXEDPT(usb_audio_get_prebuffering());
    } else {
        return (TO_16DOT16_FIXEDPT(buffers_filled_accumulator)/buffers_filled_avgcount) + TO_16DOT16_FIXEDPT(MINIMUM_BUFFERS_QUEUED);
    }
}

int usb_audio_get_prebuffering_maxmin(bool max)
{
    if (max)
    {
        return buffers_filled_max == -1 ? buffers_filled_max_last : buffers_filled_max;
    }
    else
    {
        return buffers_filled_min == -1 ? buffers_filled_min_last : buffers_filled_min;
    }
}

bool usb_audio_get_underflow(void)
{
    return playback_audio_underflow;
}

bool usb_audio_get_overflow(void)
{
    return usb_rx_overflow;
}

int usb_audio_get_frames_dropped(void)
{
    return frames_dropped;
}

/*
 * Dummy function.
 *
 * The fast_transfer_complete() function needs to be used instead.
 */
static void usb_audio_transfer_complete(int ep, int dir, int status, int length)
{
    /* normal handler is too slow to handle the completion rate, because
     * of the low thread schedule rate */
    (void) ep;
    (void) dir;
    (void) status;
    (void) length;
}

/* Fill the current slot of the playback ring from 16-bit stereo input. The
 * input never exceeds BUFFER_SIZE, a quarter of a slot. */
static void usb_audio_process(const void *pcm, unsigned int size)
{
    uint16_t *out = dsp_buf +
        (rx_usb_idx * REAL_DSP_BUF_SIZE / sizeof(*dsp_buf));

    if (usb_audio_pure)
    {
        memcpy(out, pcm, size);
        dsp_buf_size[rx_usb_idx] = size;
        return;
    }

    struct dsp_buffer src;
    src.remcount = size / 4; /* in samples */
    src.pin[0] = pcm;
    src.proc_mask = 0;

    struct dsp_buffer dst;
    dst.remcount = 0;
    dst.bufcount = DSP_BUF_SIZE / 4; /* in samples */
    dst.p16out = (int16_t *)out;

    dsp_process(dsp, &src, &dst, false);
    dsp_buf_size[rx_usb_idx] = dst.remcount * 2 * sizeof(*dsp_buf);
}

#ifdef FIIO_X5_USB_AUDIO_HS_MICROFRAMES
static void usb_audio_commit_hs_group(unsigned int group_size)
{
    if (group_size == 0)
        return;

    usb_audio_process(hs_group_buffer, group_size);
    rx_buf_size[rx_usb_idx] = group_size;
    rx_usb_idx = (rx_usb_idx + 1) % NR_BUFFERS;

    int oldlevel = disable_irq_save();
    if (rx_usb_idx == rx_play_idx)
    {
        /* Preserve the real-time sink if the mixer misses a complete 1-ms
         * group. This retains v121's packet-ring timebase. */
        rx_play_idx = (rx_play_idx + 1) % NR_BUFFERS;
        frames_dropped++;
        ring_drops++;
    }
    if (playback_audio_underflow && prebuffering_done())
    {
        logf("usbaudio: microframe prebuffering done");
        playback_audio_underflow = false;
        usb_rx_overflow = false;
        static const struct mixer_play_cbs cbs = {
            .get_more = playback_audio_get_more,
        };
        mixer_channel_play_data(PCM_MIXER_CHAN_USBAUDIO, &cbs, NULL, 0);
    }
#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
    usb_audio_track_level();
#endif
    restore_irq(oldlevel);
}

static bool usb_audio_hs_microframe_complete(int status, int length)
{
    if (status != 0)
    {
        /* A nonzero status includes deliberate endpoint cancellation. Do not
         * defeat teardown by rearming a cancelled transfer. */
        packet_status_errors++;
        return true;
    }

    packets_received++;
    bool valid = length >= 0 && length <= USB_AUDIO_HS_MAX_PACKET_SIZE &&
                 (length & 3) == 0;
    unsigned int offset = hs_group_state.bytes;
    bool accepted = usb_audio_microframe_note_packet(
        &hs_group_state, valid ? (unsigned int)length : 0,
        sizeof(hs_group_buffer), valid);

    if (accepted)
    {
        samples_received += length;

        const int16_t *pcm = (const int16_t *)rx_buffer;
        int sample_count = length / sizeof(*pcm);
        uint16_t peak_l = usb_peak_left;
        uint16_t peak_r = usb_peak_right;
        for (int i = 0; i + 1 < sample_count; i += 2)
        {
            int l = pcm[i];
            int r = pcm[i + 1];
            uint16_t abs_l = l < 0 ? (uint16_t)(-(l + 1) + 1) : (uint16_t)l;
            uint16_t abs_r = r < 0 ? (uint16_t)(-(r + 1) + 1) : (uint16_t)r;
            if (abs_l > peak_l)
                peak_l = abs_l;
            if (abs_r > peak_r)
                peak_r = abs_r;
        }
        usb_peak_left = peak_l;
        usb_peak_right = peak_r;

#ifdef FIIO_X5_USB_RECORDING
        usb_audio_record_capture(rx_buffer, length);
#endif

        memcpy(hs_group_buffer + offset, rx_buffer, length);
    }
    else
        bad_packets++;

    unsigned int completed_bytes;
    enum usb_audio_microframe_event event =
        usb_audio_microframe_finish_packet(&hs_group_state, &completed_bytes);
    if (event == USB_AUDIO_MICROFRAME_COMMIT)
        usb_audio_commit_hs_group(completed_bytes);
    else if (event == USB_AUDIO_MICROFRAME_DROP_INVALID)
    {
        bad_microframe_groups++;
        frames_dropped++;
    }

    usb_drv_recv_nonblocking(EP_ISO_OUT, rx_buffer, BUFFER_SIZE);
    return true;
}
#endif

/*
 * Called by usb_core_transfer_complete().
 * The normal transfer complete handler system is too slow to deal with
 * ISO data at the rate required, so this is required.
 *
 * Return true if the transfer is handled, false otherwise.
 */
static bool usb_audio_fast_transfer_complete(int ep, int dir, int status, int length)
{
    bool retval = false;

#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
    if (ep == EP_NUM(EP_ISO_FEEDBACK_IN) && dir == USB_DIR_IN)
    {
        /* A nonzero status is a cancellation: do not rearm. */
        if (status == 0 && usb_as_playback_intf_alt == 1)
        {
            feedback_packets_sent++;
            usb_audio_send_feedback();
        }
        return true;
    }
#endif

    if(ep == EP_NUM(EP_ISO_OUT) && dir == USB_DIR_OUT &&
       usb_as_playback_intf_alt == 1)
    {
#ifdef FIIO_X5_USB_AUDIO_HS_MICROFRAMES
        if (usb_drv_port_speed())
            return usb_audio_hs_microframe_complete(status, length);
#endif
        if (status != 0)
        {
            packet_status_errors++;
            return true;
        }
        if (length < 0 || length > USB_AUDIO_FS_MAX_PACKET_SIZE ||
            (length & 3) != 0)
        {
            bad_packets++;
            usb_drv_recv_nonblocking(EP_ISO_OUT, rx_buffer, BUFFER_SIZE);
            return true;
        }
        packets_received++;

        // check for dropped frames
        if (last_frame != usb_drv_get_frame_number())
        {
            if ((((last_frame + 1) % (USB_FRAME_MAX + 1)) != usb_drv_get_frame_number()) && (last_frame != -1))
            {
                /* If the buffer ran empty the gap is counted already, in
                 * underflow_events: the host paused the stream. */
                if (!playback_audio_underflow)
                    frames_dropped++;
            }
            last_frame = usb_drv_get_frame_number();
        }

        logf("usbaudio: frame: %d bytes: %d", usb_drv_get_frame_number(), length);

        /* store length, queue buffer */
        rx_buf_size[rx_usb_idx] = length;

        // debug screen counter
        samples_received = samples_received + length;

        /* The stream format is fixed at signed 16-bit stereo. Capture only
         * channel maxima here so the dashboard adds negligible IRQ work. */
        const int16_t *pcm = (const int16_t *)rx_buffer;
        int sample_count = length / sizeof(*pcm);
        uint16_t peak_l = usb_peak_left;
        uint16_t peak_r = usb_peak_right;
        for (int i = 0; i + 1 < sample_count; i += 2)
        {
            int l = pcm[i];
            int r = pcm[i + 1];
            uint16_t abs_l = l < 0 ? (uint16_t)(-(l + 1) + 1) : (uint16_t)l;
            uint16_t abs_r = r < 0 ? (uint16_t)(-(r + 1) + 1) : (uint16_t)r;
            if (abs_l > peak_l)
                peak_l = abs_l;
            if (abs_r > peak_r)
                peak_r = abs_r;
        }
        usb_peak_left = peak_l;
        usb_peak_right = peak_r;

#ifdef FIIO_X5_USB_RECORDING
        usb_audio_record_capture(rx_buffer, length);
#endif

        // process through DSP right away!
        usb_audio_process(rx_buffer, length);

        rx_usb_idx = (rx_usb_idx + 1) % NR_BUFFERS;

        /* guard against IRQ to avoid race with completion audio completion */
        int oldlevel = disable_irq_save();
        /* setup a new transaction except if we ran out of buffers */
#ifdef USB_AUDIO_ADAPTIVE_MODE
        if(rx_usb_idx == rx_play_idx)
        {
            /* Keep a real-time sink moving: discard the oldest packet rather
             * than pausing USB and rearming it recursively from the PCM IRQ. */
            rx_play_idx = (rx_play_idx + 1) % NR_BUFFERS;
            frames_dropped++;
            ring_drops++;
        }
        usb_drv_recv_nonblocking(EP_ISO_OUT, rx_buffer, BUFFER_SIZE);
#else
        if(rx_usb_idx != rx_play_idx)
        {
            logf("usbaudio: new transaction");
            usb_drv_recv_nonblocking(EP_ISO_OUT, rx_buffer, BUFFER_SIZE);
        }
        else
        {
            logf("usbaudio: rx overflow");
            usb_rx_overflow = true;
        }
#endif
        /* if audio underflowed and prebuffering is done, restart audio */
        if(playback_audio_underflow && prebuffering_done())
        {
            logf("usbaudio: prebuffering done");
            playback_audio_underflow = false;
            usb_rx_overflow = false;
            static const struct mixer_play_cbs cbs = {
                .get_more = playback_audio_get_more,
            };
            mixer_channel_play_data(PCM_MIXER_CHAN_USBAUDIO, &cbs, NULL, 0);
        }
#ifdef FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
        usb_audio_track_level();
#endif
        restore_irq(oldlevel);
        retval =  true;
    }
#ifndef USB_AUDIO_ADAPTIVE_MODE
    else if(ep == EP_NUM(EP_ISO_FEEDBACK_IN) && dir == USB_DIR_IN)
    {
        /* The feedback endpoint can share a number with the audio OUT EP. */
        retval = true;
    }
    else
    {
        retval = false;
    }

    // send feedback value every N frames!
    // NOTE: important that we need to queue this up _the frame before_ it's needed - on MacOS especially!
    if ((usb_drv_get_frame_number()+1) % FEEDBACK_UPDATE_RATE_FRAMES == 0 && send_fb)
    {
        if (!sent_fb_this_frame)
        {
            /* NOTE: the division of frequency must be staged to avoid overflow of 16-bit signed int
             * as well as truncating the result to ones place!
             * Must avoid values > 32,768 (2^15)
             * Largest value: 192,000 --> /10: 19,200 --> /100: 192
             * Smallest value: 44,100 --> /10: 4,410 --> /100: 44.1
             */
            int32_t samples_base = TO_16DOT16_FIXEDPT(hw_freq_sampr[as_playback_freq_idx]/10)/100;
            int32_t buffers_filled = 0;

            if (buffers_filled_avgcount != 0)
            {
                buffers_filled = TO_16DOT16_FIXEDPT((int32_t)buffers_filled_accumulator) / buffers_filled_avgcount;
            }
            buffers_filled_accumulator = buffers_filled_accumulator - buffers_filled_accumulator_old;
            buffers_filled_avgcount = buffers_filled_avgcount - buffers_filled_avgcount_old;
            buffers_filled_accumulator_old = buffers_filled_accumulator;
            buffers_filled_avgcount_old = buffers_filled_avgcount;

            // someone who has implemented actual PID before might be able to do this correctly,
            // but this seems to work good enough?
            // Coefficients were 1, 0.25, 0.025 in float math --> 1, /4, /40 in fixed-point math
            samples_fb = samples_base - (buffers_filled/4) + ((buffers_filled_old - buffers_filled)/40);
            buffers_filled_old = buffers_filled;

            // must limit to +/- 1 sample from nominal
            samples_fb = samples_fb > (samples_base + TO_16DOT16_FIXEDPT(1)) ? samples_base + TO_16DOT16_FIXEDPT(1) : samples_fb;
            samples_fb = samples_fb < (samples_base - TO_16DOT16_FIXEDPT(1)) ? samples_base - TO_16DOT16_FIXEDPT(1) : samples_fb;

            encodeFBfixedpt(sendFf, samples_fb, usb_drv_port_speed());
            logf("usbaudio: frame %d fbval 0x%02X%02X%02X%02X", usb_drv_get_frame_number(), sendFf[3], sendFf[2], sendFf[1], sendFf[0]);
            usb_drv_send_nonblocking(EP_ISO_FEEDBACK_IN, sendFf, usb_drv_port_speed()?4:3);

            // debug screen counters
            //
            // samples_received NOTE: need some "division staging" to not overflow signed 16-bit value
            // samples / (feedback frames * 2) --> samples/2
            // samples_report / (2ch * 2bytes per sample) --> samples/4
            // total: samples/8
            samples_received_report = TO_16DOT16_FIXEDPT(samples_received/8) / FEEDBACK_UPDATE_RATE_FRAMES;
            samples_received = samples_received - samples_received_last;
            samples_received_last = samples_received;
            buffers_filled_max_last = buffers_filled_max;
            buffers_filled_max = -1;
            buffers_filled_min_last = buffers_filled_min;
            buffers_filled_min = -1;
        }
        sent_fb_this_frame = true;
    }
    else
    {
        sent_fb_this_frame = false;
        if (!send_fb)
        {
            // arbitrary wait during startup
            if (usb_drv_get_frame_number() == (fb_startframe + (FEEDBACK_UPDATE_RATE_FRAMES*2))%(USB_FRAME_MAX+1))
            {
                send_fb = true;
            }
        }
        buffers_filled_accumulator = buffers_filled_accumulator + (usb_audio_get_prebuffering() - MINIMUM_BUFFERS_QUEUED);
        buffers_filled_avgcount++;
        if (usb_audio_get_prebuffering() < buffers_filled_min || buffers_filled_min == -1)
        {
            buffers_filled_min = usb_audio_get_prebuffering();
        } else if (usb_audio_get_prebuffering() > buffers_filled_max)
        {
            buffers_filled_max = usb_audio_get_prebuffering();
        }
    }
#endif

    return retval;
}

struct usb_class_driver usb_cdrv_audio = {
    .needs_exclusive_storage = false,
    .needs_cpu_boost = false,
    .config = 1,
    .ep_allocs_size = ARRAYLEN(ep_allocs),
    .ep_allocs = ep_allocs,
    .set_first_interface = usb_audio_set_first_interface,
    .get_config_descriptor = usb_audio_get_config_descriptor,
    .init_connection = usb_audio_init_connection,
    .init = usb_audio_init,
    .disconnect = usb_audio_disconnect,
    .transfer_complete = usb_audio_transfer_complete,
    .fast_transfer_complete = usb_audio_fast_transfer_complete,
    .control_request = usb_audio_control_request,
    .set_interface = usb_audio_set_interface,
    .get_interface = usb_audio_get_interface,
};
