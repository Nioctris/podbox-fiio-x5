/***************************************************************************
 * USB mode presentation for the first-generation FiiO X5.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 ****************************************************************************/

#include "config.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "string-extra.h"
#include "input/action.h"
#include "backlight.h"
#include "dir.h"
#include "disk.h"
#include "fiiox5_usb_ui.h"
#include "file.h"
#include "font.h"
#include "kernel.h"
#include "lang.h"
#include "lcd.h"
#include "lcd-slide.h"
#include "fiiox5_look.h"
#if defined(SIMULATOR) && !defined(HAVE_LIST_ANIMATION)
#define lcd_anim_clock() ((unsigned int)(current_tick * 62 / HZ))
#endif
#include "audio.h"
#include "draw/transition.h"
#include "draw/viewport.h"
#include "system/shutdown.h"
#include "system/volume.h"
#include "pathfuncs.h"
#include "powermgmt.h"
#include "rbpaths.h"
#include "scroll_engine.h"
#include "settings/settings.h"
#include "timefuncs.h"
#include "usb.h"
#ifdef SIMULATOR
#define USB_MODE_DEBUG USB_MODE_ADB
#define USB_MODE_DAC (USB_MODE_ADB + 1)
#include "fiiox5_usb_sim.h"
#else
#include "usb-fiio_x5.h"
#include "usb_drv.h"
#include "usbstack/usb_audio.h"
#ifdef FIIO_X5_USB_HID_LINK
#include "usbstack/usb_hid.h"
#endif
#endif

/* What has a meaning keeps its colour, the rest is the theme's */
#define DASH_GREEN     LCD_RGBPACK(52, 211, 153)
#define DASH_AMBER     LCD_RGBPACK(251, 191, 36)
#define DASH_RED       LCD_RGBPACK(248, 80, 73)

#define METER_X 38
#define METER_L_Y 116
#define METER_R_Y 146
#define METER_H 22
#define METER_SEGMENTS 50 /* 1 dB each */
#define METER_GAP 2
#define METER_SEGMENT_W 5 /* 50 * 5 + 49 * 2 = 348: ends at the margin */
#define METER_ONE 256     /* levels count in 1/256 segment */
/* Per scan of the panel, there are 62 in a second */
#define METER_FALL 240      /* 58 dB/s */
#define METER_PEAK_HOLD 45  /* 0.7 s */
#define METER_PEAK_FALL 100 /* 24 dB/s */
/* The part of the 50 dB that the meters show */
#define METER_FULL (METER_SEGMENTS * METER_ONE)
#define METER_VIEW_MIN (12 * METER_ONE)  /* never less than this */
#define METER_VIEW_WIDE (36 * METER_ONE) /* music with more gets all of it */
#define METER_VIEW_BACK (28 * METER_ONE) /* until it has less than this */
#define METER_VIEW_MARGIN (2 * METER_ONE)
#define METER_LOW_FALL 124 /* 30 dB/s */
#define METER_RELAX 16     /* 4 dB/s */
#define METER_VIEW_HOLD 124 /* 2 s */

#define RECORD_DOT_Y 316

#ifdef FIIO_X5_USB_RECORDING
#define USB_REC_FOLDER          "Recordings"
#define USB_REC_BUFFER_SIZE     (32 * 1024)
#define USB_REC_WAV_LIMIT       0xffff0000u
#define USB_REC_EVENT_START     1
#define USB_REC_EVENT_STOP      2

enum usb_recorder_state
{
    USB_REC_OFF = 0,
    USB_REC_STARTING,
    USB_REC_ACTIVE,
    USB_REC_STOPPING,
    USB_REC_SAVED,
    USB_REC_ERROR,
};

struct usb_recorder_snapshot
{
    enum usb_recorder_state state;
    uint32_t data_bytes;
    uint32_t dropped_bytes;
    unsigned long frequency;
    int error;
    char filename[MAX_PATH];
};

#ifdef SIMULATOR
static void usb_recorder_init(void) { }
static bool usb_recorder_start(unsigned long f) { (void)f; return false; }
static void usb_recorder_stop(void) { }
static void usb_recorder_stop_and_wait(void) { }
static void usb_recorder_get_status(struct usb_recorder_snapshot *status)
{
    memset(status, 0, sizeof(*status));
    status->frequency = 44100;
    status->data_bytes = 44100 * 4 * 754;
    status->state = sim_scene("rec") ? USB_REC_ACTIVE :
                    sim_scene("error") ? USB_REC_ERROR : USB_REC_OFF;
    status->error = 28;
}
#else
static struct event_queue usb_recorder_queue;
static struct mutex usb_recorder_mutex;
static long usb_recorder_stack[(DEFAULT_STACK_SIZE + 0x1000) / sizeof(long)];
static unsigned char usb_recorder_buffer[USB_REC_BUFFER_SIZE];
static struct usb_recorder_snapshot usb_recorder_status;
static bool usb_recorder_ready;
static bool usb_recorder_storage_locked;

static void usb_recorder_publish_locked(enum usb_recorder_state state,
                                        uint32_t bytes,
                                        unsigned long frequency,
                                        int error, const char *filename)
{
    usb_recorder_status.state = state;
    usb_recorder_status.data_bytes = bytes;
    usb_recorder_status.dropped_bytes =
        usb_audio_record_dropped_bytes();
    usb_recorder_status.frequency = frequency;
    usb_recorder_status.error = error;
    if (filename != NULL)
        strlcpy(usb_recorder_status.filename, filename,
                sizeof(usb_recorder_status.filename));
}

static void usb_recorder_publish(enum usb_recorder_state state,
                                 uint32_t bytes, unsigned long frequency,
                                 int error, const char *filename)
{
    mutex_lock(&usb_recorder_mutex);
    usb_recorder_publish_locked(state, bytes, frequency, error, filename);
    mutex_unlock(&usb_recorder_mutex);
}

static void usb_recorder_get_status(struct usb_recorder_snapshot *status)
{
    mutex_lock(&usb_recorder_mutex);
    *status = usb_recorder_status;
    mutex_unlock(&usb_recorder_mutex);
}

static void put_le16(unsigned char *dst, uint16_t value)
{
    dst[0] = value;
    dst[1] = value >> 8;
}

static void put_le32(unsigned char *dst, uint32_t value)
{
    dst[0] = value;
    dst[1] = value >> 8;
    dst[2] = value >> 16;
    dst[3] = value >> 24;
}

static void make_wav_header(unsigned char *header, uint32_t data_bytes,
                            unsigned long frequency)
{
    memset(header, 0, 44);
    memcpy(&header[0], "RIFF", 4);
    put_le32(&header[4], 36 + data_bytes);
    memcpy(&header[8], "WAVEfmt ", 8);
    put_le32(&header[16], 16);
    put_le16(&header[20], 1);
    put_le16(&header[22], 2);
    put_le32(&header[24], frequency);
    put_le32(&header[28], frequency * 4);
    put_le16(&header[32], 4);
    put_le16(&header[34], 16);
    memcpy(&header[36], "data", 4);
    put_le32(&header[40], data_bytes);
}

static bool write_all(int fd, const void *buffer, size_t size)
{
    const unsigned char *data = buffer;

    while (size > 0)
    {
        ssize_t written = write(fd, data, size);
        if (written <= 0)
            return false;
        data += written;
        size -= written;
    }
    return true;
}

static bool usb_recorder_find_directory(char *directory,
                                        size_t directory_size)
{
#ifdef HAVE_MULTIVOLUME
    char volume_root[VOL_MAX_LEN + 2];

    for (int pass = 0; pass < 2; ++pass)
    {
        for (int volume = 0; volume < NUM_VOLUMES; ++volume)
        {
            if (!volume_ismounted(volume))
                continue;
            make_volume_root(volume, volume_root);
            snprintf(directory, directory_size, "%s/%s",
                     volume_root, USB_REC_FOLDER);
            return true;
        }

        /* Files mode owns an unmounted card. If its teardown has not restored
         * the local namespace, a DAC recording request is a safe point to do
         * that synchronously from this background thread. */
        disk_mount_all();
    }
    errno = ENODEV;
    return false;
#else
    strlcpy(directory, "/" USB_REC_FOLDER, directory_size);
    return true;
#endif
}

static bool usb_recorder_make_filename(char *path, size_t path_size)
{
    struct tm now = *get_time();
    char directory[MAX_PATH];
    char stem[48];

    if (!usb_recorder_find_directory(directory, sizeof(directory)))
        return false;
    if (!dir_exists(directory) && mkdir(directory) < 0)
        return false;

#if CONFIG_RTC
    if (valid_time(&now))
    {
        snprintf(stem, sizeof(stem), "USB-%04d%02d%02d-%02d%02d%02d",
                 now.tm_year + 1900, now.tm_mon + 1, now.tm_mday,
                 now.tm_hour, now.tm_min, now.tm_sec);
    }
    else
#endif
    {
        snprintf(stem, sizeof(stem), "USB-%08lx",
                 (unsigned long)current_tick);
    }

    snprintf(path, path_size, "%s/%s.wav", directory, stem);
    for (int suffix = 1; file_exists(path) && suffix < 100; ++suffix)
        snprintf(path, path_size, "%s/%s-%02d.wav",
                 directory, stem, suffix);

    return !file_exists(path);
}

static bool usb_recorder_drain(int fd, uint32_t *data_bytes)
{
    size_t amount;

    while ((amount = usb_audio_record_read(usb_recorder_buffer,
                                            sizeof(usb_recorder_buffer))) > 0)
    {
        if (*data_bytes > USB_REC_WAV_LIMIT - amount ||
            !write_all(fd, usb_recorder_buffer, amount))
            return false;
        *data_bytes += amount;
    }
    return true;
}

static bool usb_recorder_finalize(int fd, uint32_t data_bytes,
                                  unsigned long frequency)
{
    unsigned char header[44];
    bool ok;

    make_wav_header(header, data_bytes, frequency);
    ok = lseek(fd, 0, SEEK_SET) == 0 && write_all(fd, header, sizeof(header));
    if (ok)
        ok = fsync(fd) == 0;
    if (close(fd) < 0)
        ok = false;
    return ok;
}

static bool usb_recorder_stop_and_finalize(int *fd, uint32_t *data_bytes,
                                           unsigned long frequency,
                                           int *error)
{
    bool ok;
    int saved_errno = 0;

    usb_audio_record_stop();
    ok = usb_recorder_drain(*fd, data_bytes);
    if (!ok)
        saved_errno = errno ? errno : EIO;

    if (!usb_recorder_finalize(*fd, *data_bytes, frequency))
    {
        if (saved_errno == 0)
            saved_errno = errno ? errno : EIO;
        ok = false;
    }

    *fd = -1;
    *error = saved_errno;
    return ok;
}

static void usb_recorder_thread(void)
{
    int fd = -1;
    uint32_t data_bytes = 0;
    unsigned long frequency = 0;
    char filename[MAX_PATH] = "";
    bool active = false;

    while (true)
    {
        struct queue_event event;
        queue_wait_w_tmo(&usb_recorder_queue, &event,
                         active ? MAX(1, HZ / 20) : TIMEOUT_BLOCK);

        if (event.id == SYS_USB_CONNECTED)
        {
            /* Serialize the published recorder state and its private queue
             * post against Files. If CONNECT was queued first, cancel a
             * STARTING/STOPPING command which the disconnect wait will eat. */
            mutex_lock(&usb_recorder_mutex);
            usb_recorder_storage_locked = true;
            if (!active &&
                (usb_recorder_status.state == USB_REC_STARTING ||
                 usb_recorder_status.state == USB_REC_STOPPING))
                usb_recorder_publish_locked(USB_REC_ERROR,
                                            usb_recorder_status.data_bytes,
                                            usb_recorder_status.frequency,
                                            EBUSY, NULL);
            mutex_unlock(&usb_recorder_mutex);

            if (active)
            {
                int saved_errno;
                bool ok = usb_recorder_stop_and_finalize(&fd, &data_bytes,
                                                          frequency,
                                                          &saved_errno);
                active = false;
                usb_recorder_publish(ok ? USB_REC_SAVED : USB_REC_ERROR,
                                     data_bytes, frequency,
                                     saved_errno, filename);
            }

            /* This broadcast queue is counted by exclusive-storage setup.
             * Release every disk handle before acknowledging the exact
             * request, then consume no recorder command until Files exits. */
            usb_acknowledge(SYS_USB_CONNECTED_ACK, event.data);
            usb_wait_for_disconnect(&usb_recorder_queue);

            mutex_lock(&usb_recorder_mutex);
            usb_recorder_storage_locked = false;
            mutex_unlock(&usb_recorder_mutex);
            continue;
        }

        if (event.id == USB_REC_EVENT_START && !active)
        {
            unsigned char header[44];
            int saved_errno;

            frequency = event.data;
            data_bytes = 0;
            filename[0] = '\0';
            if (!usb_recorder_make_filename(filename, sizeof(filename)))
            {
                usb_recorder_publish(USB_REC_ERROR, 0, frequency,
                                     errno ? errno : EIO, filename);
                continue;
            }

            fd = open(filename, O_CREAT | O_TRUNC | O_WRONLY, 0666);
            if (fd < 0)
            {
                usb_recorder_publish(USB_REC_ERROR, 0, frequency,
                                     errno ? errno : EIO, filename);
                continue;
            }

            make_wav_header(header, 0, frequency);
            if (!write_all(fd, header, sizeof(header)))
            {
                saved_errno = errno ? errno : EIO;
                close(fd);
                fd = -1;
                usb_recorder_publish(USB_REC_ERROR, 0, frequency,
                                     saved_errno, filename);
                continue;
            }

            if (!usb_audio_record_start(frequency))
            {
                /* SET_CUR won the serialized race while this file was being
                 * prepared. Remove the empty stale-rate file and retry using
                 * the now-current rate before capture can be enabled. */
                close(fd);
                fd = -1;
                remove(filename);
                frequency = usb_audio_get_playback_sampling_frequency();
                usb_recorder_publish(USB_REC_ERROR, 0, frequency, EAGAIN,
                                     "");
                continue;
            }
            active = true;
            usb_recorder_publish(USB_REC_ACTIVE, 0, frequency, 0, filename);
        }

        if (active && event.id != USB_REC_EVENT_STOP &&
            !usb_recorder_drain(fd, &data_bytes))
        {
            int saved_errno = errno ? errno : EIO;
            usb_audio_record_stop();
            usb_recorder_drain(fd, &data_bytes);
            usb_recorder_finalize(fd, data_bytes, frequency);
            fd = -1;
            active = false;
            usb_recorder_publish(USB_REC_ERROR, data_bytes, frequency,
                                 saved_errno, filename);
            continue;
        }

        if (active && event.id == USB_REC_EVENT_STOP)
        {
            int saved_errno;
            bool ok = usb_recorder_stop_and_finalize(&fd, &data_bytes,
                                                      frequency,
                                                      &saved_errno);
            active = false;
            usb_recorder_publish(ok ? USB_REC_SAVED : USB_REC_ERROR,
                                 data_bytes, frequency,
                                 saved_errno, filename);
        }
        else if (active)
        {
            usb_recorder_publish(USB_REC_ACTIVE, data_bytes, frequency,
                                 0, filename);
        }
    }
}

static void usb_recorder_init(void)
{
    if (usb_recorder_ready)
        return;

    mutex_init(&usb_recorder_mutex);
    queue_init(&usb_recorder_queue, true);
    memset(&usb_recorder_status, 0, sizeof(usb_recorder_status));
    if (create_thread(usb_recorder_thread, usb_recorder_stack,
                      sizeof(usb_recorder_stack), 0, "usb recorder"
                      IF_PRIO(, PRIORITY_BACKGROUND) IF_COP(, CPU)) != 0)
        usb_recorder_ready = true;
}

static bool usb_recorder_start(unsigned long frequency)
{
    bool accepted = false;

    if (!usb_recorder_ready || frequency == 0)
        return false;

    mutex_lock(&usb_recorder_mutex);
    if (!usb_recorder_storage_locked &&
        usb_recorder_status.state != USB_REC_STARTING &&
        usb_recorder_status.state != USB_REC_ACTIVE &&
        usb_recorder_status.state != USB_REC_STOPPING)
    {
        usb_recorder_publish_locked(USB_REC_STARTING, 0, frequency, 0, "");
        queue_post(&usb_recorder_queue, USB_REC_EVENT_START, frequency);
        accepted = true;
    }
    mutex_unlock(&usb_recorder_mutex);
    return accepted;
}

static void usb_recorder_stop(void)
{
    mutex_lock(&usb_recorder_mutex);
    if (!usb_recorder_storage_locked &&
        (usb_recorder_status.state == USB_REC_STARTING ||
         usb_recorder_status.state == USB_REC_ACTIVE))
    {
        usb_recorder_publish_locked(USB_REC_STOPPING,
                                    usb_recorder_status.data_bytes,
                                    usb_recorder_status.frequency, 0,
                                    usb_recorder_status.filename);
        queue_post(&usb_recorder_queue, USB_REC_EVENT_STOP, 0);
    }
    mutex_unlock(&usb_recorder_mutex);
}

static void usb_recorder_stop_and_wait(void)
{
    struct usb_recorder_snapshot status;
    usb_recorder_stop();
    for (int i = 0; i < 2 * HZ; ++i)
    {
        usb_recorder_get_status(&status);
        if (status.state != USB_REC_STARTING &&
            status.state != USB_REC_ACTIVE &&
            status.state != USB_REC_STOPPING)
            break;
        sleep(1);
    }
}
#endif /* !SIMULATOR */
#endif

#ifdef FIIO_X5_USB_RECORDING
static bool dash_dot_drawn;
static bool rec_armed; /* start as soon as there is audio */
static bool rec_restart_after_rate_change;
#endif

/* 2 dB apart, up to full scale */
#define METER_STEPS 25
static const uint16_t meter_thresholds[METER_STEPS] = {
    130, 164, 207, 260, 328, 413, 519, 654, 823, 1036,
    1304, 1642, 2068, 2604, 3277, 4125, 5193, 6538, 8231, 10362,
    13045, 16422, 20675, 26028, 32767,
};

const char *fiiox5_usb_mode_name(int mode)
{
    switch (mode)
    {
    case USB_MODE_MASS_STORAGE:
        return "Files";
    case USB_MODE_CHARGE:
        return "Charging";
    case USB_MODE_DEBUG:
        return "Dev";
    case USB_MODE_DAC:
        return "DAC";
    default:
        return "Unknown";
    }
}

struct meter
{
    int y;
    int level;     /* of the bar, METER_ONE per segment */
    int peak;      /* of the mark above it */
    int peak_time; /* scans until the mark falls */
    unsigned short drawn[METER_SEGMENTS]; /* colour and shade */
};

#define METER_SHADES 8
static struct meter meters[2];
static fb_data meter_colours[METER_SEGMENTS];

/* What has been drawn since the last frame; all of it goes out at once,
 * because each update takes a frame of its own. */
static int dirty_left, dirty_top, dirty_right, dirty_bottom;

static void dash_dirty(int x, int y, int width, int height)
{
    if (dirty_right == 0)
    {
        dirty_left = x;
        dirty_top = y;
    }
    dirty_left = MIN(dirty_left, x);
    dirty_top = MIN(dirty_top, y);
    dirty_right = MAX(dirty_right, x + width);
    dirty_bottom = MAX(dirty_bottom, y + height);
}

static void dash_flush(void)
{
    if (dirty_right == 0)
        return;
    lcd_update_rect(dirty_left, dirty_top, dirty_right - dirty_left,
                    dirty_bottom - dirty_top);
    dirty_right = dirty_bottom = 0;
}

static int mix(int from, int to, int part, int whole)
{
    return from + (to - from) * part / whole;
}

/* From blue over green and amber to red */
static void meter_make_colours(void)
{
    static const struct { unsigned char segment, r, g, b; } stops[] =
    {
        {  0, 0x2f, 0x7f, 0xd8 },
        { 24, 0x34, 0xd3, 0x99 },
        { 38, 0xfb, 0xbf, 0x24 },
        { METER_SEGMENTS - 1, 0xf8, 0x50, 0x49 },
    };
    unsigned int stop = 0;

    for (int i = 0; i < METER_SEGMENTS; ++i)
    {
        if (i > stops[stop + 1].segment)
            ++stop;
        int part = i - stops[stop].segment;
        int whole = stops[stop + 1].segment - stops[stop].segment;

        meter_colours[i] =
            LCD_RGBPACK(mix(stops[stop].r, stops[stop + 1].r, part, whole),
                        mix(stops[stop].g, stops[stop + 1].g, part, whole),
                        mix(stops[stop].b, stops[stop + 1].b, part, whole));
    }
}

static int meter_level(uint16_t peak)
{
    int step = 0;

    while (step < METER_STEPS && peak >= meter_thresholds[step])
        ++step;
    if (step == METER_STEPS)
        return METER_SEGMENTS * METER_ONE;

    int low = step == 0 ? 0 : meter_thresholds[step - 1];
    int high = meter_thresholds[step];
    int per_step = METER_SEGMENTS / METER_STEPS * METER_ONE;
    return step * per_step + (peak - low) * per_step / (high - low);
}

/* Rises at once, falls at a steady speed. */
static void meter_move(struct meter *m, uint16_t sample, int scans)
{
    int level = meter_level(sample);

    m->level = MAX(level, m->level - scans * METER_FALL);
    m->level = MAX(m->level, 0);
    if (m->level >= m->peak)
    {
        m->peak = m->level;
        m->peak_time = METER_PEAK_HOLD;
    }
    else if (m->peak_time > 0)
        m->peak_time -= scans;
    else
        m->peak = MAX(m->peak - scans * METER_PEAK_FALL, m->level);
}

/* What the meters show follows the music: "low" and "high" hold the levels of
 * the last seconds, "from" and "to" glide to the part of the scale around
 * them. Both channels share one scale. */
static struct meter_view
{
    int low, high;
    int low_time, high_time; /* scans until these give way */
    int aim_from, aim_to;
    int from, to;
} view;

static void meter_view_reset(void)
{
    view.low = view.aim_from = view.from = 0;
    view.high = view.aim_to = view.to = METER_FULL;
    view.low_time = view.high_time = 0;
}

static int meter_glide(int value, int aim, int scans)
{
    int step = (aim - value) * scans / 12;
    return step == 0 ? aim : value + step;
}

static void meter_view_move(int left, int right, bool follow, int scans)
{
    int from = 0;
    int to = METER_FULL;

    if (left == 0)
        left = right; /* a silent channel says nothing about the music */
    if (right == 0)
        right = left;
    if (left > 0)
    {
        int low = MIN(left, right);
        int high = MAX(left, right);

        if (high >= view.high)
        {
            view.high = high;
            view.high_time = METER_VIEW_HOLD;
        }
        else if (view.high_time > 0)
            view.high_time -= scans;
        else
            view.high = MAX(high, view.high - scans * METER_RELAX);

        if (low <= view.low)
        {
            view.low = MAX(low, view.low - scans * METER_LOW_FALL);
            view.low_time = METER_VIEW_HOLD;
        }
        else if (view.low_time > 0)
            view.low_time -= scans;
        else
            view.low = MIN(low, view.low + scans * METER_RELAX);
    }

    if (follow)
    {
        from = view.low - METER_VIEW_MARGIN;
        to = view.high + METER_VIEW_MARGIN;
        if (to - from < METER_VIEW_MIN)
        {
            from = (from + to - METER_VIEW_MIN) / 2;
            to = from + METER_VIEW_MIN;
        }
        if (to > METER_FULL)
        {
            from = MIN(from, METER_FULL - METER_VIEW_MIN);
            to = METER_FULL;
        }
        if (from < 0)
        {
            from = 0;
            to = MAX(to, METER_VIEW_MIN);
        }
        bool full = view.aim_from == 0 && view.aim_to == METER_FULL;
        if (to - from > (full ? METER_VIEW_BACK : METER_VIEW_WIDE))
        {
            from = 0;
            to = METER_FULL;
        }
    }

    /* Small changes leave the scale alone, or it would never rest. */
    if (abs(from - view.aim_from) > METER_VIEW_MARGIN ||
        abs(to - view.aim_to) > METER_VIEW_MARGIN ||
        view.high > view.aim_to || !follow)
    {
        view.aim_from = from;
        view.aim_to = to;
    }
    view.from = meter_glide(view.from, view.aim_from, scans);
    view.to = meter_glide(view.to, view.aim_to, scans);
}

static int meter_position(int level)
{
    int pos = (level - view.from) * METER_SEGMENTS /
              ((view.to - view.from) / METER_ONE);
    return MAX(0, MIN(pos, METER_FULL));
}

static void meter_draw(struct meter *m, bool all)
{
    int level = meter_position(m->level);
    int mark = meter_position(m->peak) / METER_ONE - 1; /* last full one */

    for (int i = 0; i < METER_SEGMENTS; ++i)
    {
        int lit = (level - i * METER_ONE) * METER_SHADES / METER_ONE;
        lit = i == mark ? METER_SHADES : MAX(0, MIN(lit, METER_SHADES));

        /* The colour tells the real level, whatever part is shown. */
        int colour = (view.from + (view.to - view.from) * i /
                                  (METER_SEGMENTS - 1)) / METER_ONE;
        colour = lit == 0 ? 0 : MIN(colour, METER_SEGMENTS - 1);
        int drawn = colour * (METER_SHADES + 1) + lit;
        if (!all && m->drawn[i] == drawn)
            continue;
        m->drawn[i] = drawn;

        /* Shades between a dark segment and a lit one, so that the end of
         * the bar can move by less than one */
        struct viewport vp;
        look_viewport(&vp, METER_X + i * (METER_SEGMENT_W + METER_GAP), m->y,
                      METER_SEGMENT_W, METER_H);
        if (lit < METER_SHADES)
        {
            look_behind(&vp);
            lcd_set_foreground(LCD_WHITE);
            lcd_blendrect(0, 0, vp.width, vp.height, LOOK_PANEL_BLEND);
        }
        lcd_set_foreground(meter_colours[colour]);
        lcd_blendrect(0, 0, vp.width, vp.height,
                      lit * LCD_BLEND_OPAQUE / METER_SHADES);
        dash_dirty(vp.x, vp.y, vp.width, vp.height);
    }
    lcd_set_viewport(NULL);
}

static bool meters_moving(void)
{
    return meters[0].peak > 0 || meters[1].peak > 0;
}

/* Everything that is text. A field is drawn only when it changes. */
enum dash_field_id
{
    FIELD_BAR,
    FIELD_FORMAT,
    FIELD_CLOCK,
    FIELD_BATTERY,
    FIELD_TITLE,
    FIELD_DETAIL,
    FIELD_VOLUME,
    FIELD_BUFFER,
    FIELD_SOUND,
    FIELD_LOST,
    FIELD_BREAKS,
    FIELD_TIME,
    FIELD_RECORD,
    FIELD_SCALE_FROM,
    FIELD_SCALE_TO,
    NUM_FIELDS,
};

enum dash_font
{
    DASH_SMALL, DASH_NORMAL, DASH_BOLD, DASH_LARGE, DASH_ICONS, NUM_DASH_FONTS
};

#define COLUMN_W 164
#define LABEL_W  70
#define COLUMN_1 24
#define COLUMN_2 (LCD_WIDTH - 24 - COLUMN_W)
#define ROW_H    26
#define ROW(n)   (204 + (n) * ROW_H)
/* Behind the rows */
static const struct look_rect dash_panel = { 12, 197, LCD_WIDTH - 24, 91 };

struct dash_field
{
    short x, y, width, height;
    unsigned char font;
    bool right;
};

static const struct dash_field dash_fields[NUM_FIELDS] =
{
    [FIELD_BAR]    = { 10, 7, 88, 26, DASH_BOLD, false },
    [FIELD_FORMAT] = { 100, 10, 146, 20, DASH_SMALL, false },
    [FIELD_CLOCK]  = { 248, 7, 114, 26, DASH_NORMAL, true },
    [FIELD_BATTERY] = { 367, 4, 26, 26, DASH_ICONS, true },
    [FIELD_TITLE]  = { 14, 42, LCD_WIDTH - 28, 36, DASH_LARGE, false },
    [FIELD_DETAIL] = { 14, 80, LCD_WIDTH - 28, 26, DASH_NORMAL, false },
    /* Values; they share the row with a label */
    [FIELD_VOLUME] = { COLUMN_1 + LABEL_W, ROW(0), COLUMN_W - LABEL_W, 24,
                       DASH_NORMAL, true },
    [FIELD_BUFFER] = { COLUMN_1 + LABEL_W, ROW(1), COLUMN_W - LABEL_W, 24,
                       DASH_NORMAL, true },
    [FIELD_SOUND]  = { COLUMN_1 + LABEL_W, ROW(2), COLUMN_W - LABEL_W, 24,
                       DASH_NORMAL, true },
    [FIELD_LOST]   = { COLUMN_2 + LABEL_W, ROW(0), COLUMN_W - LABEL_W, 24,
                       DASH_NORMAL, true },
    [FIELD_BREAKS] = { COLUMN_2 + LABEL_W, ROW(1), COLUMN_W - LABEL_W, 24,
                       DASH_NORMAL, true },
    [FIELD_TIME]   = { COLUMN_2 + LABEL_W, ROW(2), COLUMN_W - LABEL_W, 24,
                       DASH_NORMAL, true },
    [FIELD_RECORD] = { 34, 312, LCD_WIDTH - 48, 24, DASH_NORMAL, false },
    /* The ends of the meters */
    [FIELD_SCALE_FROM] = { METER_X, 171, 80, 18, DASH_SMALL, false },
    [FIELD_SCALE_TO] = { LCD_WIDTH - 94, 171, 80, 18, DASH_SMALL, true },
};

static struct viewport dash_vp[NUM_FIELDS];
static char dash_text[NUM_FIELDS][100];
static fb_data dash_colour[NUM_FIELDS];
static int dash_font[NUM_DASH_FONTS];

static void dash_load_fonts(void)
{
    /* Those of the theme, which shares them. */
    static const char * const names[NUM_DASH_FONTS] =
    {
        [DASH_SMALL]  = FONT_DIR "/13-noto-sans.fnt",
        [DASH_NORMAL] = FONT_DIR "/19-noto-sans.fnt",
        [DASH_BOLD]   = FONT_DIR "/19-noto-sans-bold.fnt",
        [DASH_ICONS]  = FONT_DIR "/26x26-icons.fnt",
        [DASH_LARGE]  = FONT_DIR "/28-noto-sans-medium.fnt",
    };

    for (int i = 0; i < NUM_DASH_FONTS; ++i)
        dash_font[i] = font_load(names[i]);
}

static void dash_unload_fonts(void)
{
    for (int i = 0; i < NUM_DASH_FONTS; ++i)
        if (dash_font[i] >= 0)
            font_unload(dash_font[i]);
}

/* A part of the screen with what is behind it, to write on */
static void dash_viewport(struct viewport *vp, int x, int y, int width,
                          int height, enum dash_font font, fb_data colour)
{
    look_viewport(vp, x, y, width, height);
    look_behind(vp);
    if (y >= dash_panel.y && y < dash_panel.y + dash_panel.height)
    {
        /* White as on the Files screen, to be seen on any album art */
        lcd_set_foreground(LCD_WHITE);
        look_panel(vp, &dash_panel, 0, dash_panel.width, LOOK_PANEL_BLEND);
    }
    vp->font = dash_font[font] >= 0 ? dash_font[font] : FONT_UI;
    vp->drawmode = DRMODE_FG;
    vp->fg_pattern = colour;
}

static void dash_set(enum dash_field_id id, fb_data colour, const char *text)
{
    const struct dash_field *field = &dash_fields[id];
    struct viewport *vp = &dash_vp[id];
    int width, height;

    if (dash_colour[id] == colour && strcmp(dash_text[id], text) == 0)
        return;
    strlcpy(dash_text[id], text, sizeof(dash_text[id]));
    dash_colour[id] = colour;

    lcd_scroll_stop_viewport(vp);
    dash_viewport(vp, field->x, field->y, field->width, field->height,
                  field->font, colour);
    lcd_getstringsize((const unsigned char *)dash_text[id], &width, &height);
    if (width > field->width && !field->right)
    {
        vp->drawmode = DRMODE_SOLID; /* it moves over what is behind */
        lcd_puts_scroll(0, 0, (const unsigned char *)dash_text[id]);
    }
    else
        lcd_putsxy(field->right ? MAX(0, field->width - width) : 0, 0,
                   (const unsigned char *)dash_text[id]);
    lcd_set_viewport(NULL);
    dash_dirty(field->x, field->y, field->width, field->height);
}

static void dash_setf(enum dash_field_id id, fb_data colour,
                      const char *format, ...) ATTRIBUTE_PRINTF(3, 4);
static void dash_setf(enum dash_field_id id, fb_data colour,
                      const char *format, ...)
{
    char text[sizeof(dash_text[0])];
    va_list ap;

    va_start(ap, format);
    vsnprintf(text, sizeof(text), format, ap);
    va_end(ap);
    dash_set(id, colour, text);
}

static void dash_label(int x, int y, const char *text)
{
    struct viewport vp;

    dash_viewport(&vp, x, y, LABEL_W, 24, DASH_NORMAL, look.soft);
    lcd_putsxy(0, 0, (const unsigned char *)text);
    lcd_set_viewport(NULL);
}

static void draw_dashboard_static(void)
{
    static const char * const names[] = { "L", "R" };

    struct viewport vp;

    transition_below(LOOK_BAR_H);
    look_open();
    look_viewport(&vp, 0, 0, LCD_WIDTH, LCD_HEIGHT);
    lcd_set_foreground(LCD_WHITE);
    look_panel(&vp, &dash_panel, 0, dash_panel.width, LOOK_PANEL_BLEND);

    meter_make_colours();
    memset(meters, 0, sizeof(meters));
    meters[0].y = METER_L_Y;
    meters[1].y = METER_R_Y;
    for (unsigned int m = 0; m < ARRAYLEN(meters); ++m)
    {
        int width, height;

        dash_viewport(&vp, 14, meters[m].y, METER_X - 14, METER_H,
                      DASH_SMALL, look.soft);
        lcd_getstringsize((const unsigned char *)names[m],
                          &width, &height);
        lcd_putsxy(0, (METER_H - height) / 2,
                   (const unsigned char *)names[m]);
        lcd_set_viewport(NULL);
        meter_draw(&meters[m], true);
    }

    dash_label(COLUMN_1, ROW(0), str(LANG_VOLUME));
    dash_label(COLUMN_1, ROW(1), str(LANG_FIIOX5_DAC_BUFFER));
    dash_label(COLUMN_1, ROW(2), str(LANG_FIIOX5_DAC_SOUND));
    dash_label(COLUMN_2, ROW(0), str(LANG_FIIOX5_DAC_LOST));
    dash_label(COLUMN_2, ROW(1), str(LANG_FIIOX5_DAC_BREAKS));
    dash_label(COLUMN_2, ROW(2), str(LANG_TIME));

    dash_viewport(&vp, 34, 336, LCD_WIDTH - 48, 20, DASH_SMALL, look.soft);
    lcd_putsxy(0, 0, (const unsigned char *)str(LANG_FIIOX5_DAC_MENU_HINT));
    lcd_set_viewport(NULL);
#ifdef FIIO_X5_USB_RECORDING
    dash_dot_drawn = false;
#endif

    memset(dash_text, 0, sizeof(dash_text));
    memset(dash_colour, 0, sizeof(dash_colour));
    dash_dirty(0, 0, LCD_WIDTH, LCD_HEIGHT);
}

static void draw_bar(const struct usb_audio_debug_snapshot *s)
{
    char clock[24];

    dash_set(FIELD_BAR, look.bar_text, "USB DAC");
    if (s->frequency != 0)
        dash_setf(FIELD_FORMAT, look.bar_text, "%lu.%lu kHz  ·  16-bit",
                  (unsigned long)s->frequency / 1000,
                  (unsigned long)(s->frequency % 1000) / 100);
    else
        dash_set(FIELD_FORMAT, look.bar_text, "");
    look_clock(clock, sizeof(clock), dash_font[DASH_ICONS] < 0);
    dash_set(FIELD_CLOCK, look.bar_text, clock);
    if (dash_font[DASH_ICONS] >= 0)
        dash_set(FIELD_BATTERY, look.bar_text, look_battery());
}

/* The track if the host tells it, otherwise the state of the connection. */
static void draw_title(bool streaming, bool async)
{
    const char *title = NULL;
    uint32_t resets, setups;

#ifdef FIIO_X5_USB_HID_LINK
    static struct x5_link_metadata metadata;
    if (usb_hid_x5_link_get_metadata(&metadata))
    {
        title = metadata.title[0] ? metadata.title :
                metadata.filename[0] ? metadata.filename : NULL;
        if (title != NULL)
        {
            dash_set(FIELD_TITLE, look.bright, title);
            dash_set(FIELD_DETAIL, look.bright,
                     metadata.artist[0] ? metadata.artist :
                     metadata.album[0] ? metadata.album : metadata.source);
            return;
        }
    }
#endif

    fiiox5_usb_link_state(&resets, &setups);
    if (streaming)
        title = str(LANG_FIIOX5_DAC_PLAYING);
    else if (setups != 0)
        title = str(LANG_FIIOX5_DAC_SILENT);
    else if (resets >= 4)
        title = str(LANG_FIIOX5_DAC_NO_ANSWER);
    else
        title = str(LANG_FIIOX5_DAC_WAITING);
    dash_set(FIELD_TITLE, streaming ? look.bright : look.soft, title);

    if (setups != 0)
        dash_setf(FIELD_DETAIL, look.soft, "%s%s",
                  usb_drv_port_speed() ? "480 Mbit/s" : "12 Mbit/s",
                  async ? "  ·  ASYNC" : "");
    else if (resets != 0)
        /* The host sees the player but cannot talk to it. */
        dash_setf(FIELD_DETAIL, look.soft, "RESETS %lu",
                  (unsigned long)resets);
    else
        dash_set(FIELD_DETAIL, look.soft, "");
}

/* Since the stream started. Lost: packets missing while the buffer still had
 * audio. Breaks: the host sent nothing until the buffer was empty; some players
 * do that when they change tracks. */
static void draw_counters(const struct usb_audio_debug_snapshot *s)
{
    /* Time by received data, so a paused or stopped stream holds it. */
    unsigned long seconds = s->packets_received /
                            (usb_drv_port_speed() ? 8000 : 1000);

    dash_setf(FIELD_LOST, s->frames_dropped ? DASH_RED : look.bright, "%lu",
              (unsigned long)s->frames_dropped);
    dash_setf(FIELD_BREAKS, look.bright, "%lu",
              (unsigned long)s->underflow_events);
    dash_setf(FIELD_TIME, look.bright, "%lu:%02lu:%02lu", seconds / 3600,
              seconds / 60 % 60, seconds % 60);
}

#ifdef FIIO_X5_USB_RECORDING
static void draw_recording(bool armed,
                           const struct usb_recorder_snapshot *status)
{
    static fb_data last_dot;
    unsigned long seconds = 0;
    unsigned long tenths = ((uint64_t)status->data_bytes * 10) / (1024 * 1024);
    fb_data colour = DASH_AMBER;

    if (status->frequency != 0)
        seconds = status->data_bytes / (status->frequency * 4);

    if (armed)
        dash_set(FIELD_RECORD, colour, str(LANG_FIIOX5_DAC_REC_ARMED));
    else switch (status->state)
    {
    case USB_REC_STARTING:
    case USB_REC_STOPPING:
        dash_set(FIELD_RECORD, colour, str(LANG_FIIOX5_DAC_REC_BUSY));
        break;
    case USB_REC_ACTIVE:
        colour = DASH_RED;
        if (status->dropped_bytes != 0)
            dash_setf(FIELD_RECORD, colour, "%lu:%02lu  ·  %lu.%lu MiB  ·  %s %lu",
                      seconds / 60, seconds % 60, tenths / 10, tenths % 10,
                      str(LANG_FIIOX5_DAC_LOST),
                      (unsigned long)status->dropped_bytes);
        else
            dash_setf(FIELD_RECORD, colour, "%s  %lu:%02lu  ·  %lu.%lu MiB",
                      str(LANG_FIIOX5_DAC_REC), seconds / 60, seconds % 60,
                      tenths / 10, tenths % 10);
        break;
    case USB_REC_SAVED:
        colour = DASH_GREEN;
        dash_setf(FIELD_RECORD, colour, "%s  %lu:%02lu  ·  /" USB_REC_FOLDER,
                  str(LANG_FIIOX5_DAC_REC_SAVED), seconds / 60, seconds % 60);
        break;
    case USB_REC_ERROR:
        colour = DASH_RED;
        dash_setf(FIELD_RECORD, colour, "%s %d",
                  str(LANG_FIIOX5_DAC_REC_ERROR), status->error);
        break;
    default:
        colour = look.soft;
        dash_set(FIELD_RECORD, colour, str(LANG_FIIOX5_DAC_REC_HINT));
        break;
    }

    if (dash_dot_drawn && last_dot == colour)
        return;
    dash_dot_drawn = true;
    last_dot = colour;
    /* In the middle of the line of text */
    lcd_set_foreground(colour);
    lcd_fillrect(14, RECORD_DOT_Y + 2, 10, 6);
    lcd_fillrect(16, RECORD_DOT_Y, 6, 10);
    lcd_fillrect(15, RECORD_DOT_Y + 1, 8, 8);
    dash_dirty(14, RECORD_DOT_Y, 10, 10);
}
#endif

#ifdef FIIO_X5_USB_RECORDING
bool fiiox5_usb_record_wanted(void)
{
    struct usb_recorder_snapshot recording;

    usb_recorder_get_status(&recording);
    return rec_armed || rec_restart_after_rate_change ||
           recording.state == USB_REC_STARTING ||
           recording.state == USB_REC_ACTIVE;
}

int fiiox5_usb_record_toggle(void)
{
    struct usb_audio_debug_snapshot audio;
    bool stop = fiiox5_usb_record_wanted();

    rec_armed = false;
    rec_restart_after_rate_change = false;
    if (stop)
    {
        usb_recorder_stop();
        return 0;
    }
    usb_audio_get_debug_snapshot(&audio);
    if (audio.active && audio.playing && audio.alternate == 1)
        usb_recorder_start(audio.frequency);
    else
        rec_armed = true;
    return 0;
}
#endif

static void dash_stop_scrolling(void)
{
    for (int i = 0; i < NUM_FIELDS; ++i)
        lcd_scroll_stop_viewport(&dash_vp[i]);
}

int fiiox5_usb_dac_screen(void)
{
    unsigned int last_scan = lcd_anim_clock();
    meter_view_reset();
    long next_text = current_tick;
    bool async = false;
    uint32_t last_feedback_packets = 0;
    long next_status = current_tick;
    bool done = false;
    bool drawn = false;
#ifdef FIIO_X5_USB_RECORDING
    rec_armed = false;
    rec_restart_after_rate_change = false;
#ifdef SIMULATOR
    rec_armed = sim_scene("armed");
#endif

    usb_recorder_init();
#endif

    backlight_on();
    transition_begin(TRANSITION_FORWARD);
    viewportmanager_theme_enable(SCREEN_MAIN, false, NULL);
    dash_load_fonts();
    draw_dashboard_static();

    while (!done && usb_get_mode() == USB_MODE_DAC)
    {
        struct usb_audio_debug_snapshot snapshot;
        uint16_t peak_l = 0;
        uint16_t peak_r = 0;
        usb_audio_get_debug_snapshot(&snapshot);
        bool streaming = snapshot.active && usb_audio_get_active() &&
                         snapshot.playing &&
                         snapshot.alternate == 1;
        /* While the meters move the panel sets the pace: an update waits
         * until the frame before it has been sent. */
        int action = ACTION_NONE;
        if (drawn) /* the slide begins here, with everything in place */
            action = get_action(CONTEXT_WPS, streaming || meters_moving() ?
                                             1 : HZ / 20);
        drawn = true;
        if (action != ACTION_NONE)
            next_text = current_tick;

        switch (action)
        {
        case ACTION_WPS_VOLUP:
            adjust_volume(1);
            break;
        case ACTION_WPS_VOLDOWN:
            adjust_volume(-1);
            break;
#ifdef FIIO_X5_USB_HID_LINK
        case ACTION_WPS_PLAY:
            usb_hid_send(HID_USAGE_PAGE_CONSUMER,
                         HID_CONSUMER_USAGE_PLAY_PAUSE);
            break;
        case ACTION_WPS_SKIPNEXT:
            usb_hid_send(HID_USAGE_PAGE_CONSUMER,
                         HID_CONSUMER_USAGE_SCAN_NEXT_TRACK);
            break;
        case ACTION_WPS_SKIPPREV:
            usb_hid_send(HID_USAGE_PAGE_CONSUMER,
                         HID_CONSUMER_USAGE_SCAN_PREVIOUS_TRACK);
            break;
        case ACTION_WPS_STOP:
            usb_hid_send(HID_USAGE_PAGE_CONSUMER,
                         HID_CONSUMER_USAGE_STOP);
            break;
        case ACTION_WPS_SEEKFWD:
            usb_hid_send(HID_USAGE_PAGE_CONSUMER,
                         HID_CONSUMER_USAGE_FAST_FORWARD);
            break;
        case ACTION_WPS_SEEKBACK:
            usb_hid_send(HID_USAGE_PAGE_CONSUMER,
                         HID_CONSUMER_USAGE_REWIND);
            break;
#endif
#ifdef FIIO_X5_USB_RECORDING
        /* Center is now source Play/Pause. Long-press Shortcuts owns the
         * optional local USB recording control. */
        case ACTION_WPS_QUICKSCREEN:
            fiiox5_usb_record_toggle();
            break;
#endif
        case ACTION_WPS_CONTEXT:
        {
            int speed = global_settings.fiiox5_usb_speed;

            dash_stop_scrolling();
            transition_begin(TRANSITION_FORWARD);
            transition_below(LOOK_BAR_H);
            look_close();
            fiiox5_usb_dac_menu();
            if (usb_get_mode() != USB_MODE_DAC)
                continue;
            /* The speed is chosen when the player connects. */
            if (speed != global_settings.fiiox5_usb_speed)
                usb_reconnect();
            draw_dashboard_static();
            next_status = next_text = current_tick;
            break;
        }
        case ACTION_WPS_BROWSE:
        case ACTION_WPS_MENU:
        case ACTION_STD_CANCEL:
            done = true;
            continue;
        case SYS_POWEROFF:
        case SYS_REBOOT:
            /* Close the file before the power goes. */
#ifdef FIIO_X5_USB_RECORDING
            rec_armed = false;
            usb_recorder_stop_and_wait();
#endif
            dash_stop_scrolling();
            look_close();
            default_event_handler(action);
            /* Back here: the database was busy */
            draw_dashboard_static();
            next_status = next_text = current_tick;
            break;
        default:
            default_event_handler(action);
            break;
        }

        unsigned int scan = lcd_anim_clock();
        if (scan != last_scan)
        {
            int scans = MIN(scan - last_scan, 6u);

            last_scan = scan;
            usb_audio_take_peak_levels(&peak_l, &peak_r);
            if (!streaming)
                peak_l = peak_r = 0;
            meter_move(&meters[0], peak_l, scans);
            meter_move(&meters[1], peak_r, scans);
            meter_view_move(meters[0].level, meters[1].level,
                            global_settings.fiiox5_meter_scale == 0, scans);
            meter_draw(&meters[0], false);
            meter_draw(&meters[1], false);
        }

        if (TIME_BEFORE(current_tick, next_text))
        {
            dash_flush();
            continue;
        }
        next_text = current_tick + HZ / 10;

        usb_audio_get_debug_snapshot(&snapshot);
        streaming = snapshot.active && usb_audio_get_active() &&
                    snapshot.playing &&
                    snapshot.alternate == 1;
        if (usb_audio_get_muted())
            dash_set(FIELD_VOLUME, DASH_AMBER, "MUTE");
        else
            dash_setf(FIELD_VOLUME, look.bright, "%d dB", (int)snapshot.volume);
        dash_set(FIELD_SOUND, look.bright,
                 global_settings.fiiox5_pure_dac ? "Pure" : "DSP");
        dash_setf(FIELD_SCALE_FROM, look.soft, "%d dB",
                  view.aim_from / METER_ONE - METER_SEGMENTS);
        dash_setf(FIELD_SCALE_TO, look.soft, "%d dB",
                  (view.aim_to + METER_ONE - 1) / METER_ONE - METER_SEGMENTS);
        draw_counters(&snapshot);
        draw_bar(&snapshot);
        draw_title(streaming, async);

        /* These jump about too much to follow them more often. */
        if (TIME_AFTER(current_tick, next_status - 1))
        {
            next_status = current_tick + HZ;
            dash_setf(FIELD_BUFFER, look.bright, "%d / %d",
                      streaming ? (int)snapshot.buffer_average : 0,
                      usb_audio_get_buffer_capacity());
            /* Shown while the host really reads the rate feedback */
            async = streaming &&
                    snapshot.feedback_packets != last_feedback_packets;
            last_feedback_packets = snapshot.feedback_packets;
        }

#ifdef FIIO_X5_USB_RECORDING
        struct usb_recorder_snapshot recording;
        usb_recorder_get_status(&recording);

        if (rec_armed && streaming &&
            recording.state != USB_REC_STARTING &&
            recording.state != USB_REC_ACTIVE &&
            recording.state != USB_REC_STOPPING)
        {
            if (usb_recorder_start(snapshot.frequency))
                rec_armed = false;
            usb_recorder_get_status(&recording);
        }

        /* WAV has one fixed sample rate. Split transparently into a new file
         * if Windows changes format while recording. */
        if (recording.state == USB_REC_ACTIVE && streaming &&
            recording.frequency != snapshot.frequency)
        {
            rec_restart_after_rate_change = true;
            usb_recorder_stop();
            usb_recorder_get_status(&recording);
        }
        else if (rec_restart_after_rate_change && streaming &&
                 recording.state != USB_REC_STARTING &&
                 recording.state != USB_REC_ACTIVE &&
                 recording.state != USB_REC_STOPPING)
        {
            rec_restart_after_rate_change =
                !usb_recorder_start(snapshot.frequency);
            usb_recorder_get_status(&recording);
        }

        draw_recording(rec_armed, &recording);
#endif
        dash_flush();
    }

#ifdef FIIO_X5_USB_RECORDING
    rec_armed = false;
    usb_recorder_stop_and_wait();
#endif

    dash_stop_scrolling();
    dash_unload_fonts();
    look_close();
    transition_begin(TRANSITION_BACK);
    transition_below(LOOK_BAR_H);
    lcd_set_background(global_settings.bg_color);
    lcd_set_foreground(global_settings.fg_color);
    lcd_setfont(FONT_UI);
    viewportmanager_theme_undo(SCREEN_MAIN, false);
    return 0;
}
