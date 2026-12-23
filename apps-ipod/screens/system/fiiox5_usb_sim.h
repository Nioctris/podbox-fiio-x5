/***************************************************************************
 * A pretended USB host for the DAC screen of the FiiO X5 simulator.
 *
 * Start the simulator with X5_USB_DEMO set to one of the scenes below.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 ****************************************************************************/
#ifndef FIIOX5_USB_SIM_H
#define FIIOX5_USB_SIM_H

#include <stdlib.h>

#define FIIO_X5_USB_RECORDING
#define FIIO_X5_USB_HID_LINK

#define HID_USAGE_PAGE_CONSUMER 0
#define usb_hid_send(page, id) do { } while (0)

struct x5_link_metadata
{
    uint32_t generation;
    char title[96];
    char artist[64];
    char album[64];
    char filename[128];
    char source[48];
};

struct usb_audio_debug_snapshot
{
    uint32_t active, playing, alternate, frequency, packets_received;
    uint32_t frames_dropped, underflow_events, feedback_packets;
    uint32_t buffer_average;
    int32_t volume;
};

/* wait: no host, retry: resets without requests, idle: connected, play, link:
 * play with metadata, lost, rec, armed, error */
static bool sim_scene(const char *name)
{
    const char *scene = getenv("X5_USB_DEMO");
    return scene != NULL && strcmp(scene, name) == 0;
}

static inline bool sim_streaming(void)
{
    return !sim_scene("wait") && !sim_scene("retry") && !sim_scene("idle") &&
           !sim_scene("armed");
}

static inline void usb_audio_get_debug_snapshot(
    struct usb_audio_debug_snapshot *s)
{
    bool lost = sim_scene("lost");

    memset(s, 0, sizeof(*s));
    s->active = s->playing = s->alternate = sim_streaming();
    s->frequency = sim_scene("link") ? 96000 : 44100;
    s->volume = global_status.volume;
    if (s->playing)
    {
        s->packets_received = s->feedback_packets =
            current_tick * 10 + (lost ? 36000000 : 0);
        s->buffer_average = 63;
        s->frames_dropped = lost ? 128 : 0;
        s->underflow_events = lost ? 24 : 3;
    }
}

static inline void usb_audio_take_peak_levels(uint16_t *left, uint16_t *right)
{
    /* two beats a second over something quieter */
    int beat = 28000 >> (current_tick % 50 / 7);
    if (sim_scene("narrow"))
    {
        *left = 9000 + (current_tick * 7919) % 2500 + beat / 8;
        *right = 8000 + (current_tick * 6101) % 2500 + beat / 8;
        return;
    }
    if (sim_scene("wide"))
    {
        *left = *right = 30000 >> (current_tick % 200 / 14);
        return;
    }
    *left = MAX(beat, 2500 + (current_tick * 7919) % 3000);
    *right = MAX(beat * 3 / 4, 2000 + (current_tick * 6101) % 4000);
}

static inline bool usb_audio_get_active(void) { return true; }
static inline bool usb_audio_get_muted(void) { return false; }
static inline int usb_audio_get_buffer_capacity(void) { return 127; }
static inline int usb_drv_port_speed(void) { return 0; }
static inline int sim_usb_mode(void) { return USB_MODE_DAC; }
#define usb_get_mode sim_usb_mode
static inline void usb_reconnect(void) { }

static inline void fiiox5_usb_link_state(uint32_t *resets, uint32_t *setups)
{
    *resets = sim_scene("wait") ? 0 : sim_scene("retry") ? 20 : 2;
    *setups = sim_scene("wait") || sim_scene("retry") ? 0 : 31;
}

static inline bool usb_hid_x5_link_get_metadata(struct x5_link_metadata *m)
{
    memset(m, 0, sizeof(*m));
    if (!sim_scene("link"))
        return false;
    strcpy(m->title, "Подмосковные вечера, a title too long for this line");
    strcpy(m->artist, "Владимир Трошин");
    return true;
}

#endif
