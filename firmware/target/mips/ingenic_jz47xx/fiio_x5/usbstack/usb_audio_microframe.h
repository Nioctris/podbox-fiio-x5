/***************************************************************************
 * Pure USB Audio high-speed microframe grouping state.
 *
 * Kept independent from the USB and mixer implementations so the exact state
 * machine used by firmware can also be executed by the offline host test.
 ****************************************************************************/
#ifndef USB_AUDIO_MICROFRAME_H
#define USB_AUDIO_MICROFRAME_H

#include <stdbool.h>
#include <stdint.h>

#define USB_AUDIO_MICROFRAMES_PER_FRAME 8u

enum usb_audio_microframe_event
{
    USB_AUDIO_MICROFRAME_NONE = 0,
    USB_AUDIO_MICROFRAME_COMMIT,
    USB_AUDIO_MICROFRAME_DROP_INVALID,
};

struct usb_audio_microframe_state
{
    unsigned int bytes;
    unsigned int packets;
    bool invalid;
};

static inline void usb_audio_microframe_reset(
    struct usb_audio_microframe_state *state)
{
    state->bytes = 0;
    state->packets = 0;
    state->invalid = false;
}

static inline bool usb_audio_microframe_note_packet(
    struct usb_audio_microframe_state *state, unsigned int length,
    unsigned int capacity, bool valid)
{
    state->packets++;
    if (!valid || length > capacity - state->bytes)
    {
        state->invalid = true;
        return false;
    }

    state->bytes += length;
    return true;
}

/* Endpoint completions are ordered at one completion per 125-us transaction.
 * Reading the 1-ms frame counter in the completion handler is racy at the
 * boundary and classified live 88.2/96-kHz traffic as alternating 7/9-packet
 * groups. Any eight consecutive completions span exactly the required 1-ms
 * ring timebase, independent of their phase within a USB frame. */
static inline enum usb_audio_microframe_event
usb_audio_microframe_finish_packet(struct usb_audio_microframe_state *state,
                                   unsigned int *completed_bytes)
{
    *completed_bytes = 0;
    if (state->packets < USB_AUDIO_MICROFRAMES_PER_FRAME)
        return USB_AUDIO_MICROFRAME_NONE;

    *completed_bytes = state->bytes;
    enum usb_audio_microframe_event event = state->invalid ?
        USB_AUDIO_MICROFRAME_DROP_INVALID : USB_AUDIO_MICROFRAME_COMMIT;
    state->bytes = 0;
    state->packets = 0;
    state->invalid = false;
    return event;
}

#endif /* USB_AUDIO_MICROFRAME_H */
