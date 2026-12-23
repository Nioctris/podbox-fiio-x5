/***************************************************************************
 * Bounded USB serial monitor for first-generation FiiO X5 bring-up.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 ****************************************************************************/

#include "config.h"
#include "idle-fiio_x5.h"
#include "lag-fiio_x5.h"

#include "audiohw.h"
#include "cpu.h"
#include "lcd.h"
#include "pcm_mixer.h"
#include "system.h"

extern void fiiox5_lcd_emergency_update(void);
extern bool fiiox5_headphone_probe_active(void);

static volatile bool fiiox5_hwstub_return_deferred;
static volatile bool fiiox5_sine_probe_active;

static void fiiox5_show_hwstub_screen(void)
{
    lcd_set_viewport(NULL);
    lcd_set_drawmode(DRMODE_SOLID);
    lcd_set_background(LCD_RGBPACK(7, 12, 18));
    lcd_set_foreground(LCD_RGBPACK(250, 184, 36));
    lcd_clear_display();
    lcd_fillrect(0, 0, LCD_WIDTH, 12);
    lcd_fillrect(0, LCD_HEIGHT - 12, LCD_WIDTH, 12);
    lcd_putsxy(28, 58, (const unsigned char *)"FiiO X5");
    lcd_putsxy(28, 98, (const unsigned char *)"DEBUG MODE");
    lcd_set_foreground(LCD_WHITE);
    lcd_putsxy(28, 156, (const unsigned char *)"HWSTUB 4.3");
    lcd_putsxy(28, 190, (const unsigned char *)"RAM ONLY");
    lcd_putsxy(28, 224, (const unsigned char *)"USB fee1:dead");
    fiiox5_lcd_emergency_update();
}

void fiiox5_return_to_hwstub(void)
{
    volatile const uint32_t *stub = (const uint32_t *)0x82000000;

    /* A recovery request received during a temporary PMIC transaction is
     * honored by the worker immediately after exact restoration. */
    if (fiiox5_headphone_probe_active() || fiiox5_sine_probe_active)
    {
        fiiox5_hwstub_return_deferred = true;
        return;
    }
    fiiox5_hwstub_return_deferred = false;

    /* Refuse the jump unless x5_session.py actually parked this hwstub. */
    if (stub[0] != 0x04100001 || stub[2] != 0x27e2fff8 ||
        stub[3] != 0x0040d025)
        return;

    /* Stop DMA/mixing and execute the target's mute/power-down sequence while
     * IRQs and I2C are still available. Otherwise the parked hwstub can leave
     * the DAC driving its last sample indefinitely. */
    mixer_reset();
    audiohw_close();

    disable_irq();
    fiiox5_show_hwstub_screen();
    commit_discard_idcache();
    ((void (*)(void))0x82000000)();
    while (1)
        ;
}

#ifdef FIIO_X5_USB_SERIAL_MONITOR

#include <errno.h>
#include "audio.h"
#include "button.h"
#include "crc32.h"
#include "dir.h"
#include "disk.h"
#include "file.h"
#include "file_internal.h"
#include "fileobj_mgr.h"
#include "fixedpoint.h"
#include "kernel.h"
#include "mv.h"
#include "pathfuncs.h"
#include "rbpaths.h"
#include "rb_namespace.h"
#include "stdio.h"
#include "storage.h"
#include "string.h"
#include "string-extra.h"
#include "usbstack/usb_serial.h"
#ifdef USB_ENABLE_AUDIO
#include "usbstack/usb_audio.h"
#include "usb-fiio_x5.h"
#endif

#define X5_DEBUG_COMMAND_SIZE 32
#define X5_DEBUG_REPLY_SIZE   448
#define X5_FB_CHUNK_PIXELS    80
#define X5_SYNC_PACKET_SIZE   32
#define X5_SYNC_QUEUE_SIZE    128
#define X5_SYNC_COMMAND_SIZE  256
#define X5_SYNC_BUFFER_SIZE   4096
#define X5_SYNC_ACK_WINDOW    512
#define X5_SYNC_MAX_FILE_SIZE (128u * 1024u * 1024u)

extern void fiiox5_lcd_debug_state(uint32_t *state);
extern void fiiox5_lcd_perf_state(uint32_t *state);
extern void fiiox5_sd_debug_state(int drive, uint32_t *state);
extern void fiiox5_audio_clock_state(unsigned int *state);
extern void fiiox5_sd_debug_trace(uint32_t *state);
extern void fiiox5_sd_bitbang_probe(uint32_t *state);
extern void fiiox5_power_debug_state(uint32_t *state);
extern void fiiox5_charge_debug_state(int *state);
extern void fiiox5_headphone_fingerprint(uint32_t *state);
extern void fiiox5_headphone_active_fingerprint(uint32_t *state);
extern void fiiox5_cpu_debug_state(uint32_t *state);
extern bool fiiox5_lcd_dma_step(unsigned int step);
extern bool fiiox5_lcd_dma_part(char part);
extern unsigned int fiiox5_lcd_bench(void);
extern void fiiox5_lcd_test_pattern(void);
extern void fiiox5_lcd_sync_state(uint32_t *state);
extern void fiiox5_lcd_sync_set(bool on);
extern bool fiiox5_lcd_sync_tune(unsigned int line, unsigned int delay_us);
extern void fiiox5_lcd_sync_test(void);
extern bool fiiox5_lcd_clock(unsigned int divider);
extern void fiiox5_lcd_pace(uint32_t *state);
extern unsigned int fiiox5_lcd_convert_bench(void);
extern void fiiox5_lcd_gpio_delay(unsigned int nops);
extern struct frame_buffer_t lcd_framebuffer_default;

#define X5_SINE_FREQUENCY_HZ  37
#define X5_SINE_DURATION_MS   800
#define X5_SINE_FADE_MS       100
#define X5_SINE_AMPLITUDE     512
#define X5_SINE_MAX_RATE      48000
#define X5_SINE_MAX_FRAMES    (X5_SINE_MAX_RATE * X5_SINE_DURATION_MS / 1000)

static unsigned char fb_reply[X5_FB_CHUNK_PIXELS * sizeof(fb_data)];
static unsigned char sector0[512] CACHEALIGN_ATTR;
static int16_t sine_buffer[X5_SINE_MAX_FRAMES * 2]
    IBSS_ATTR __attribute__((aligned(4)));

struct x5_sync_packet
{
    unsigned char length;
    unsigned char data[X5_SYNC_PACKET_SIZE];
};

struct x5_sync_transfer
{
    int fd;
    uint32_t expected;
    uint32_t received;
    uint32_t expected_crc;
    uint32_t crc;
    size_t buffered;
    char path[MAX_PATH];
    char temporary[MAX_PATH];
    unsigned char buffer[X5_SYNC_BUFFER_SIZE];
};

static struct semaphore sync_wakeup;
static long sync_stack[(DEFAULT_STACK_SIZE + 0x1000) / sizeof(long)];
static struct x5_sync_packet sync_queue[X5_SYNC_QUEUE_SIZE];
static struct x5_sync_transfer sync_transfer;
static volatile unsigned int sync_queue_head;
static volatile unsigned int sync_queue_tail;
static volatile bool sync_receiving;
static volatile bool sync_command_pending;
static volatile bool sync_abort_requested;
static bool sync_thread_ready;

static uint16_t debug_le16(const unsigned char *data)
{
    return data[0] | ((uint16_t)data[1] << 8);
}

static uint32_t debug_le32(const unsigned char *data)
{
    return data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static void debug_send(const char *text)
{
    usb_serial_send((const unsigned char *)text, strlen(text));
}

/* Reset the player unless disarmed within 5 s. */
static void debug_watchdog(bool arm)
{
    REG_WDT_WCER = 0;
    REG_WDT_WCNT = 0;
    if (!arm)
    {
        /* Clearing the enable bit alone does not seem to be enough. */
        REG_WDT_WDR = 0xffff;
        REG_TCU_TSSR = TSSR_WDT;
        return;
    }
    REG_WDT_WCSR = WCSR_PRESCALE1024 | WCSR_CLKIN_EXT;
    REG_WDT_WCNT = 0;
    REG_WDT_WDR = JZ_EXTAL / 1024 * 5;
    REG_TCU_TSCR = TSCR_WDT;
    REG_WDT_WCER = WCER_TCEN;
}

static void debug_post_key(int button)
{
    button_queue_post(button, 0);
    button_queue_post(button | BUTTON_REL, 0);
}

static bool debug_parse_fb_offset(const char *command, unsigned int *offset)
{
    const char *cursor = command + 3;
    unsigned int value = 0;

    if (strncmp(command, "fb ", 3) || *cursor < '0' || *cursor > '9')
        return false;

    while (*cursor >= '0' && *cursor <= '9')
    {
        unsigned int digit = *cursor++ - '0';
        if (value > (LCD_WIDTH * LCD_HEIGHT - digit) / 10)
            return false;
        value = value * 10 + digit;
    }

    if (*cursor != '\0' || value >= LCD_WIDTH * LCD_HEIGHT)
        return false;

    *offset = value;
    return true;
}

static void debug_send_fb(unsigned int offset)
{
    unsigned int count = MIN(X5_FB_CHUNK_PIXELS,
                             LCD_WIDTH * LCD_HEIGHT - offset);

    for (unsigned int i = 0; i < count; ++i)
    {
        unsigned int position = offset + i;
        fb_data *pixel = lcd_framebuffer_default.get_address_fn(
                            position % LCD_WIDTH, position / LCD_WIDTH);
        fb_reply[i * 2] = *pixel & 0xff;
        fb_reply[i * 2 + 1] = *pixel >> 8;
    }

    usb_serial_send(fb_reply, count * sizeof(fb_data));
}

static bool sync_write_all(int fd, const void *buffer, size_t size)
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

static bool sync_parse_u32(const char **cursor, unsigned int base,
                           uint32_t *value)
{
    uint32_t result = 0;
    bool found = false;

    while (**cursor == ' ' || **cursor == '\t')
        ++*cursor;

    while (**cursor != '\0')
    {
        unsigned int digit;
        char c = **cursor;

        if (c >= '0' && c <= '9')
            digit = c - '0';
        else if (c >= 'a' && c <= 'f')
            digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            digit = c - 'A' + 10;
        else
            break;
        if (digit >= base || result > (UINT32_MAX - digit) / base)
            return false;
        result = result * base + digit;
        found = true;
        ++*cursor;
    }

    if (!found || (**cursor != ' ' && **cursor != '\t' && **cursor != '\0'))
        return false;
    *value = result;
    return true;
}

static bool sync_valid_relative_path(const char *path)
{
    const char *component = path;

    if (*path == '\0' || *path == '/' || *path == '\\' ||
        strlen(path) >= MAX_PATH - 32)
        return false;

    for (const char *cursor = path; ; ++cursor)
    {
        unsigned char c = *cursor;

        if (c == '\\' || c == ':' || c < 0x20 || c == 0x7f)
            return false;
        if (c == '/' || c == '\0')
        {
            size_t length = cursor - component;
            if (length == 0 || (length == 1 && component[0] == '.') ||
                (length == 2 && component[0] == '.' && component[1] == '.'))
                return false;
            if (c == '\0')
                return true;
            component = cursor + 1;
        }
    }
}

static bool sync_volume_root(char *root, size_t root_size)
{
#ifdef HAVE_MULTIVOLUME
    for (int pass = 0; pass < 2; ++pass)
    {
        for (int volume = 0; volume < NUM_VOLUMES; ++volume)
        {
            if (!volume_ismounted(volume))
                continue;
            /* Volume 0 supplies the native Rockbox root namespace on this
             * target and is hidden as an explicit /<microSD0> entry. Address
             * its contents through "/"; explicit hidden-volume paths return
             * EINVAL once root redirection is active. */
            if (volume == path_strip_volume(RB_ROOT_CONTENTS_DIR, NULL, false))
                strlcpy(root, "/", root_size);
            else
            {
                char volume_root[VOL_MAX_LEN + 2];
                make_volume_root(volume, volume_root);
                strlcpy(root, volume_root, root_size);
            }
            return true;
        }
        disk_mount_all();
    }
    errno = ENODEV;
    return false;
#else
    strlcpy(root, "/", root_size);
    return true;
#endif
}

static bool sync_resolve_path(const char *relative, char *path,
                              size_t path_size)
{
    char root[VOL_MAX_LEN + 2];

    if (!sync_valid_relative_path(relative) ||
        !sync_volume_root(root, sizeof(root)))
        return false;
    int used = snprintf(path, path_size, "%s%s%s", root,
                        root[strlen(root) - 1] == '/' ? "" : "/", relative);
    if (used < 0 || used >= (int)path_size)
    {
        errno = ENAMETOOLONG;
        return false;
    }
    return true;
}

/* The root-contents mount is readable as "/", but the namespace root is not
 * a FAT directory and cannot be the parent of a newly-created top-level
 * entry. Create directories through the mounted volume's device path while
 * retaining root-relative paths for normal file access. */
static int sync_mkdir_device_path(const char *relative)
{
#ifdef HAVE_MULTIVOLUME
    int volume = -1;

    /* This helper supplies the physical parent only for a top-level entry.
     * Once .rockbox exists, normal namespace traversal can create children. */
    if (strchr(relative, '/') != NULL)
    {
        errno = EINVAL;
        return -1;
    }

    for (int candidate = 0; candidate < NUM_VOLUMES; ++candidate)
    {
        if (volume_ismounted(candidate))
        {
            volume = candidate;
            break;
        }
    }
    if (volume < 0)
    {
        errno = ENODEV;
        return -1;
    }

    int rc;
    struct filestr_base stream;
    struct file_base_info parentinfo;
    uint16_t attr;
    unsigned int callflags = FF_DIR | FF_DEVPATH;

    file_internal_lock_WRITER();
    filestr_base_init(&stream);
    rc = ns_open_root(volume, &callflags, &parentinfo, &attr);
    if (rc == 0)
        rc = create_stream_internal(&parentinfo, relative, strlen(relative),
                                    ATTR_NEW_DIRECTORY,
                                    FO_DIRECTORY, &stream);
    close_stream_internal(&stream);
    file_internal_unlock_WRITER();

    if (rc < 0 && errno == 0)
        errno = EIO;
    return rc;
#else
    char path[MAX_PATH];
    int used = snprintf(path, sizeof(path), "/%s", relative);
    if (used < 0 || used >= (int)sizeof(path))
    {
        errno = ENAMETOOLONG;
        return -1;
    }
    return mkdir(path);
#endif
}

static void sync_reset_transfer(bool remove_temporary)
{
    sync_receiving = false;
    if (sync_transfer.fd >= 0)
    {
        close(sync_transfer.fd);
        sync_transfer.fd = -1;
    }
    if (remove_temporary && sync_transfer.temporary[0] != '\0')
        remove(sync_transfer.temporary);
    sync_transfer.buffered = 0;
    sync_transfer.path[0] = '\0';
    sync_transfer.temporary[0] = '\0';
}

static bool sync_flush_transfer(void)
{
    if (sync_transfer.buffered == 0)
        return true;
    if (!sync_write_all(sync_transfer.fd, sync_transfer.buffer,
                        sync_transfer.buffered))
        return false;
    sync_transfer.buffered = 0;
    return true;
}

static void sync_finish_transfer(void)
{
    char reply[X5_DEBUG_REPLY_SIZE];
    uint32_t actual_crc = sync_transfer.crc ^ 0xffffffffu;
    int saved_errno = 0;

    if (!sync_flush_transfer() || fsync(sync_transfer.fd) < 0)
        saved_errno = errno ? errno : EIO;
    close(sync_transfer.fd);
    sync_transfer.fd = -1;

    if (saved_errno != 0)
    {
        snprintf(reply, sizeof(reply), "ERR fs-write errno=%d\r\n",
                 saved_errno);
        sync_reset_transfer(true);
        debug_send(reply);
        return;
    }
    if (actual_crc != sync_transfer.expected_crc)
    {
        snprintf(reply, sizeof(reply),
                 "ERR crc expected=%08lx actual=%08lx\r\n",
                 (unsigned long)sync_transfer.expected_crc,
                 (unsigned long)actual_crc);
        sync_reset_transfer(true);
        debug_send(reply);
        return;
    }

    if (file_exists(sync_transfer.path) && remove(sync_transfer.path) < 0)
        saved_errno = errno ? errno : EIO;
    if (saved_errno == 0 &&
        rename(sync_transfer.temporary, sync_transfer.path) < 0)
        saved_errno = errno ? errno : EIO;
    if (saved_errno != 0)
    {
        snprintf(reply, sizeof(reply), "ERR fs-rename errno=%d\r\n",
                 saved_errno);
        sync_reset_transfer(true);
        debug_send(reply);
        return;
    }

    snprintf(reply, sizeof(reply), "SAVED size=%lu crc=%08lx %s\r\n",
             (unsigned long)sync_transfer.received,
             (unsigned long)actual_crc, sync_transfer.path);
    sync_reset_transfer(false);
    debug_send(reply);
}

static void sync_receive_data(const unsigned char *data, size_t length)
{
    char reply[96];

    if (length > sync_transfer.expected - sync_transfer.received)
    {
        sync_reset_transfer(true);
        debug_send("ERR data-overflow\r\n");
        return;
    }

    sync_transfer.crc = crc_32r(data, length, sync_transfer.crc);
    sync_transfer.received += length;
    while (length > 0)
    {
        size_t count = MIN(length,
                           X5_SYNC_BUFFER_SIZE - sync_transfer.buffered);
        memcpy(sync_transfer.buffer + sync_transfer.buffered, data, count);
        sync_transfer.buffered += count;
        data += count;
        length -= count;
        if (sync_transfer.buffered == X5_SYNC_BUFFER_SIZE &&
            !sync_flush_transfer())
        {
            int saved_errno = errno ? errno : EIO;
            sync_reset_transfer(true);
            snprintf(reply, sizeof(reply), "ERR fs-write errno=%d\r\n",
                     saved_errno);
            debug_send(reply);
            return;
        }
    }

    if (sync_transfer.received == sync_transfer.expected)
        sync_finish_transfer();
    else if (sync_transfer.received % X5_SYNC_ACK_WINDOW == 0)
    {
        snprintf(reply, sizeof(reply), "ACK %lu\r\n",
                 (unsigned long)sync_transfer.received);
        debug_send(reply);
    }
}

static void sync_begin_put(const char *arguments)
{
    char reply[X5_DEBUG_REPLY_SIZE];
    const char *cursor = arguments;
    const char *relative;
    uint32_t size, crc;

    if (!sync_parse_u32(&cursor, 10, &size) ||
        !sync_parse_u32(&cursor, 16, &crc))
    {
        debug_send("ERR fs-put syntax\r\n");
        return;
    }
    while (*cursor == ' ' || *cursor == '\t')
        ++cursor;
    relative = cursor;
    if (size > X5_SYNC_MAX_FILE_SIZE ||
        !sync_resolve_path(relative, sync_transfer.path,
                           sizeof(sync_transfer.path)))
    {
        snprintf(reply, sizeof(reply), "ERR fs-put errno=%d\r\n",
                 errno ? errno : EINVAL);
        debug_send(reply);
        return;
    }

    int used = snprintf(sync_transfer.temporary,
                        sizeof(sync_transfer.temporary), "%s.x5sync.tmp",
                        sync_transfer.path);
    if (used < 0 || used >= (int)sizeof(sync_transfer.temporary))
    {
        debug_send("ERR fs-put path-too-long\r\n");
        return;
    }
    remove(sync_transfer.temporary);
    sync_transfer.fd = open(sync_transfer.temporary,
                            O_CREAT | O_TRUNC | O_WRONLY, 0666);
    if (sync_transfer.fd < 0)
    {
        snprintf(reply, sizeof(reply), "ERR fs-open errno=%d\r\n",
                 errno ? errno : EIO);
        debug_send(reply);
        return;
    }

    sync_transfer.expected = size;
    sync_transfer.received = 0;
    sync_transfer.expected_crc = crc;
    sync_transfer.crc = 0xffffffffu;
    sync_transfer.buffered = 0;
    sync_receiving = true;
    snprintf(reply, sizeof(reply), "READY size=%lu window=%d\r\n",
             (unsigned long)size, X5_SYNC_ACK_WINDOW);
    debug_send(reply);
    if (size == 0)
        sync_finish_transfer();
}

static void sync_stat(const char *relative)
{
    char path[MAX_PATH];
    char reply[X5_DEBUG_REPLY_SIZE];
    uint32_t crc = 0xffffffffu;
    int fd;

    if (!sync_resolve_path(relative, path, sizeof(path)) ||
        (fd = open(path, O_RDONLY)) < 0)
    {
        snprintf(reply, sizeof(reply), "MISSING errno=%d\r\n",
                 errno ? errno : ENOENT);
        debug_send(reply);
        return;
    }

    off_t size = ffilesize(fd);
    ssize_t count;
    while ((count = read(fd, sync_transfer.buffer,
                         sizeof(sync_transfer.buffer))) > 0)
        crc = crc_32r(sync_transfer.buffer, count, crc);
    int saved_errno = count < 0 ? (errno ? errno : EIO) : 0;
    close(fd);
    if (saved_errno != 0 || size < 0 || (uint64_t)size > UINT32_MAX)
    {
        snprintf(reply, sizeof(reply), "ERR fs-stat errno=%d\r\n",
                 saved_errno ? saved_errno : EFBIG);
        debug_send(reply);
        return;
    }

    snprintf(reply, sizeof(reply), "FILE size=%lu crc=%08lx %s\r\n",
             (unsigned long)size, (unsigned long)(crc ^ 0xffffffffu),
             relative);
    debug_send(reply);
}

static void sync_send_headphone_fingerprint(const char *prefix,
                                             const uint32_t *fingerprint)
{
    char reply[X5_DEBUG_REPLY_SIZE];
    int offset = snprintf(reply, sizeof(reply),
                          "%s tick=%lu rc=%08lx/%08lx/%08lx held=%lu "
                          "orig=%02lx/%02lx/%02lx/%02lx/%02lx range=%02lx "
                          "active=%02lx/%02lx/%02lx/%02lx/%02lx "
                          "final=%02lx/%02lx/%02lx/%02lx/%02lx adc=",
                          prefix, (unsigned long)current_tick,
                          (unsigned long)fingerprint[0],
                          (unsigned long)fingerprint[1],
                          (unsigned long)fingerprint[2],
                          (unsigned long)fingerprint[56],
                          (unsigned long)fingerprint[3],
                          (unsigned long)fingerprint[4],
                          (unsigned long)fingerprint[5],
                          (unsigned long)fingerprint[6],
                          (unsigned long)fingerprint[7],
                          (unsigned long)fingerprint[8],
                          (unsigned long)fingerprint[14],
                          (unsigned long)fingerprint[15],
                          (unsigned long)fingerprint[16],
                          (unsigned long)fingerprint[17],
                          (unsigned long)fingerprint[18],
                          (unsigned long)fingerprint[51],
                          (unsigned long)fingerprint[52],
                          (unsigned long)fingerprint[53],
                          (unsigned long)fingerprint[54],
                          (unsigned long)fingerprint[55]);
    for (unsigned int sample = 0; sample < 8; ++sample)
        offset += snprintf(reply + offset, sizeof(reply) - offset,
                           "%s%03lx/%03lx/%03lx/%03lx",
                           sample == 0 ? "" : ",",
                           (unsigned long)fingerprint[19 + sample * 4],
                           (unsigned long)fingerprint[20 + sample * 4],
                           (unsigned long)fingerprint[21 + sample * 4],
                           (unsigned long)fingerprint[22 + sample * 4]);
    snprintf(reply + offset, sizeof(reply) - offset, "\r\n");
    debug_send(reply);
    if (fiiox5_hwstub_return_deferred &&
        !fiiox5_headphone_probe_active() && !fiiox5_sine_probe_active)
        fiiox5_return_to_hwstub();
}

static unsigned int sync_prepare_sine(unsigned int rate)
{
    unsigned int frames = rate * X5_SINE_DURATION_MS / 1000;
    unsigned int fade_frames = rate * X5_SINE_FADE_MS / 1000;
    uint32_t phase = 0;
    uint32_t step = ((uint64_t)X5_SINE_FREQUENCY_HZ << 32) / rate;

    for (unsigned int i = 0; i < frames; ++i)
    {
        unsigned int envelope = fade_frames;
        unsigned int remaining = frames - 1 - i;
        if (i < envelope)
            envelope = i;
        if (remaining < envelope)
            envelope = remaining;
        int sample = ((int64_t)fp_sincos(phase, NULL) *
                      X5_SINE_AMPLITUDE) >> 31;
        sample = sample * (int)envelope / (int)fade_frames;
        sine_buffer[i * 2] = sample;
        sine_buffer[i * 2 + 1] = sample;
        phase += step;
    }

    return frames;
}

static void sync_headphone_probe(void)
{
    uint32_t fingerprint[57];

    fiiox5_headphone_active_fingerprint(fingerprint);
    sync_send_headphone_fingerprint("HPFPA", fingerprint);
}

static void sync_headphone_sine_probe(void)
{
    uint32_t fingerprint[57];
    unsigned int rate;
    unsigned int frames;
    long stop_tick;

    if (audio_status() != 0)
    {
        debug_send("ERR hpfps audio-busy\r\n");
        return;
    }

    rate = mixer_get_frequency();
    if (rate == 0 || rate > X5_SINE_MAX_RATE)
    {
        debug_send("ERR hpfps sample-rate\r\n");
        return;
    }

    frames = sync_prepare_sine(rate);
    fiiox5_sine_probe_active = true;
    stop_tick = current_tick + MAX(HZ * X5_SINE_DURATION_MS / 1000, 1);
    mixer_channel_stop(PCM_MIXER_CHAN_BEEP);
    mixer_channel_set_amplitude(PCM_MIXER_CHAN_BEEP, MIX_AMP_UNITY);
    mixer_channel_play_data(PCM_MIXER_CHAN_BEEP, NULL, sine_buffer,
                            frames * 2 * sizeof(int16_t));
    sleep(1);
    if (mixer_channel_status(PCM_MIXER_CHAN_BEEP) != CHANNEL_PLAYING)
    {
        mixer_channel_stop(PCM_MIXER_CHAN_BEEP);
        fiiox5_sine_probe_active = false;
        debug_send("ERR hpfps start\r\n");
        return;
    }

    fiiox5_headphone_active_fingerprint(fingerprint);
    long remaining = stop_tick - current_tick;
    if (remaining > 0)
        sleep(remaining);
    mixer_channel_stop(PCM_MIXER_CHAN_BEEP);
    fiiox5_sine_probe_active = false;
    sync_send_headphone_fingerprint("HPFPS", fingerprint);
}

static void sync_handle_command(const char *command)
{
    char path[MAX_PATH];
    char reply[X5_DEBUG_REPLY_SIZE];

    if (!strcmp(command, "hpfpa"))
        sync_headphone_probe();
    else if (!strcmp(command, "hpfps"))
        sync_headphone_sine_probe();
    else if (!strcmp(command, "fs-info"))
    {
        bool mounted = sync_volume_root(path, sizeof(path));
        snprintf(reply, sizeof(reply),
                 "SYNC version=1 mounted=%d root=%s max=%lu window=%d\r\n",
                 mounted, mounted ? path : "-",
                 (unsigned long)X5_SYNC_MAX_FILE_SIZE, X5_SYNC_ACK_WINDOW);
        debug_send(reply);
    }
    else if (!strncmp(command, "fs-mkdir ", 9))
    {
        const char *relative = command + 9;
        if (!sync_resolve_path(relative, path, sizeof(path)))
            snprintf(reply, sizeof(reply), "ERR fs-mkdir errno=%d\r\n",
                     errno ? errno : EINVAL);
        else if (dir_exists(path) || mkdir(path) == 0 ||
                 sync_mkdir_device_path(relative) == 0)
            snprintf(reply, sizeof(reply), "OK mkdir %s\r\n", relative);
        else
            snprintf(reply, sizeof(reply), "ERR fs-mkdir errno=%d\r\n",
                     errno ? errno : EIO);
        debug_send(reply);
    }
    else if (!strncmp(command, "fs-stat ", 8))
        sync_stat(command + 8);
    else if (!strncmp(command, "fs-put ", 7))
        sync_begin_put(command + 7);
    else if (!strcmp(command, "fs-abort"))
    {
        sync_reset_transfer(true);
        debug_send("OK fs-abort\r\n");
    }
    else
        debug_send("ERR unknown fs command\r\n");
}

static void sync_thread(void)
{
    char command[X5_SYNC_COMMAND_SIZE];
    size_t command_length = 0;

    while (true)
    {
        semaphore_wait(&sync_wakeup, TIMEOUT_BLOCK);
        if (sync_abort_requested)
        {
            sync_abort_requested = false;
            command_length = 0;
            sync_reset_transfer(true);
        }

        while (sync_queue_tail != sync_queue_head)
        {
            struct x5_sync_packet packet = sync_queue[sync_queue_tail];
            sync_queue_tail = (sync_queue_tail + 1) % X5_SYNC_QUEUE_SIZE;

            if (sync_receiving)
            {
                sync_receive_data(packet.data, packet.length);
                continue;
            }

            for (unsigned int i = 0; i < packet.length; ++i)
            {
                unsigned char c = packet.data[i];
                if (c == '\n')
                {
                    command[command_length] = '\0';
                    sync_handle_command(command);
                    command_length = 0;
                }
                else if (c != '\r')
                {
                    if (command_length + 1 >= sizeof(command))
                    {
                        command_length = 0;
                        debug_send("ERR fs-command-too-long\r\n");
                    }
                    else
                        command[command_length++] = c;
                }
            }
        }
    }
}

void fiiox5_debug_serial_init(void)
{
    if (sync_thread_ready)
        return;

    memset(&sync_transfer, 0, sizeof(sync_transfer));
    sync_transfer.fd = -1;
    semaphore_init(&sync_wakeup, X5_SYNC_QUEUE_SIZE, 0);
    if (create_thread(sync_thread, sync_stack, sizeof(sync_stack), 0,
                      "x5 sync" IF_PRIO(, PRIORITY_BACKGROUND)
                      IF_COP(, CPU)) != 0)
        sync_thread_ready = true;
}

void fiiox5_debug_serial_disconnect(void)
{
    sync_command_pending = false;
    if (!sync_thread_ready)
        return;
    sync_abort_requested = true;
    semaphore_release(&sync_wakeup);
}

static bool sync_enqueue(const unsigned char *data, int length)
{
    unsigned int head = sync_queue_head;
    unsigned int next = (head + 1) % X5_SYNC_QUEUE_SIZE;

    if (!sync_thread_ready || next == sync_queue_tail)
    {
        sync_abort_requested = true;
        if (sync_thread_ready)
            semaphore_release(&sync_wakeup);
        debug_send("ERR sync-queue-full\r\n");
        return false;
    }

    sync_queue[head].length = MIN(length, X5_SYNC_PACKET_SIZE);
    memcpy(sync_queue[head].data, data, sync_queue[head].length);
    sync_queue_head = next;
    semaphore_release(&sync_wakeup);
    return true;
}

void fiiox5_debug_serial_receive(const unsigned char *data, int length)
{
    char command[X5_DEBUG_COMMAND_SIZE];
    char reply[X5_DEBUG_REPLY_SIZE];
    uint32_t lcd[6];
    uint32_t lcd_perf[8];
    uint32_t sd[40];
    uint32_t power[24];
    uint32_t fingerprint[22];
    uint32_t cpu[10];
    unsigned int fb_offset;
    int used = MIN(length, X5_DEBUG_COMMAND_SIZE - 1);

    if (sync_receiving || sync_command_pending ||
        (length >= 3 && data[0] == 'f' && data[1] == 's' && data[2] == '-') ||
        (length >= 5 && data[0] == 'h' && data[1] == 'p' && data[2] == 'f' &&
         data[3] == 'p' && (data[4] == 'a' || data[4] == 's')))
    {
        if (!sync_receiving)
        {
            sync_command_pending = true;
            for (int i = 0; i < length; ++i)
            {
                if (data[i] == '\n')
                {
                    sync_command_pending = false;
                    break;
                }
            }
        }
        sync_enqueue(data, length);
        return;
    }

    memcpy(command, data, used);
    command[used] = '\0';
    while (used > 0 &&
           (command[used - 1] == '\r' || command[used - 1] == '\n' ||
            command[used - 1] == ' ' || command[used - 1] == '\t'))
        command[--used] = '\0';

    if (!strcmp(command, "ping"))
    {
        snprintf(reply, sizeof(reply), "PONG tick=%lu\r\n",
                 (unsigned long)current_tick);
        debug_send(reply);
    }
    else if (!strcmp(command, "lcd"))
    {
        fiiox5_lcd_debug_state(lcd);
        fiiox5_lcd_perf_state(lcd_perf);
        snprintf(reply, sizeof(reply),
                 "LCD tick=%lu ready=%lu fast=%lu updates=%lu fast_updates=%lu "
                 "failures=%lu phase=%08lx req_s=%lu pres_s=%lu flush_s=%lu "
                 "kpix_s=%lu same_s=%lu failed_s=%lu cfg=%08lx ctrl=%08lx "
                 "state=%08lx slcd_cfg=%08lx slcd_ctrl=%02x slcd_state=%02x "
                 "pc_pin=%08lx pc_fun=%08lx pc_sel=%08lx pc_dir=%08lx\r\n",
                 (unsigned long)current_tick,
                 (unsigned long)lcd[0], (unsigned long)lcd[1],
                 (unsigned long)lcd[2], (unsigned long)lcd[3],
                 (unsigned long)lcd[4], (unsigned long)lcd[5],
                 (unsigned long)lcd_perf[0], (unsigned long)lcd_perf[1],
                 (unsigned long)lcd_perf[2], (unsigned long)lcd_perf[3],
                 (unsigned long)lcd_perf[4], (unsigned long)lcd_perf[5],
                 (unsigned long)REG_LCD_CFG, (unsigned long)REG_LCD_CTRL,
                 (unsigned long)REG_LCD_STATE, (unsigned long)REG_SLCD_CFG,
                 REG_SLCD_CTRL, REG_SLCD_STATE,
                 (unsigned long)REG_GPIO_PXPIN(2),
                 (unsigned long)REG_GPIO_PXFUN(2),
                 (unsigned long)REG_GPIO_PXSEL(2),
                 (unsigned long)REG_GPIO_PXDIR(2));
        debug_send(reply);
    }
    else if (!strcmp(command, "storage"))
    {
        int offset = snprintf(reply, sizeof(reply),
                              "STORAGE d0=%d d1=%d root=%s mounted=",
                              storage_present(0), storage_present(1),
                              root_realpath());
        for (int volume = 0; volume < NUM_VOLUMES &&
             offset < (int)sizeof(reply) - 32; ++volume)
        {
            if (!volume_ismounted(volume))
                continue;
            char name[VOL_MAX_LEN + 1];
            get_volume_name(volume, name);
            offset += snprintf(reply + offset, sizeof(reply) - offset,
                               "%s(v%d,d%d,p%d) ", name, volume,
                               volume_drive(volume), volume_partition(volume));
        }
        snprintf(reply + offset, sizeof(reply) - offset, "\r\n");
        debug_send(reply);
    }
    else if (!strcmp(command, "sector0"))
    {
        int rc = storage_read_sectors(0, 0, 1, sector0);
        int offset = snprintf(reply, sizeof(reply),
                              "SECTOR0 rc=%d sig=%02x%02x bps=%u spc=%u "
                              "reserved=%u fats=%u fat16=%u fat32=%lu ",
                              rc, sector0[510], sector0[511],
                              debug_le16(&sector0[11]), sector0[13],
                              debug_le16(&sector0[14]), sector0[16],
                              debug_le16(&sector0[22]),
                              (unsigned long)debug_le32(&sector0[36]));
        for (int partition = 0; partition < 4 &&
             offset < (int)sizeof(reply) - 64; ++partition)
        {
            const unsigned char *entry = &sector0[446 + partition * 16];
            offset += snprintf(reply + offset, sizeof(reply) - offset,
                               "p%d=%02x:%lu:%lu ", partition, entry[4],
                               (unsigned long)debug_le32(&entry[8]),
                               (unsigned long)debug_le32(&entry[12]));
        }
        snprintf(reply + offset, sizeof(reply) - offset, "\r\n");
        debug_send(reply);
    }
    else if (!strcmp(command, "sdstate") || !strcmp(command, "sdstate1"))
    {
        const int sd_drive = command[7] == '1' ? 1 : 0;
        fiiox5_sd_debug_state(sd_drive, sd);
        snprintf(reply, sizeof(reply),
                 "SDSTATE d=%d msc=%lu det=%lu init=%lu init_rc=%ld "
                 "cmd=%ld cmd_rc=%ld blocks=%lu stat=%08lx ireg=%08lx "
                 "cmdat=%08lx clkrt=%lu arg=%08lx msccdr=%08lx "
                 "pd_fun=%08lx pd_sel=%08lx pd_dir=%08lx lpm=%08lx "
                 "pre=%08lx/%08lx post=%08lx "
                 "resp=%02lx%02lx%02lx%02lx%02lx parse=%ld r1=%08lx "
                 "bb=%lu/%lu c55=%04lx%08lx c41=%04lx%08lx ocr=%08lx "
                 "res=%04lx/%04lx/%04lx\r\n",
                 sd_drive, (unsigned long)sd[0], (unsigned long)sd[1],
                 (unsigned long)sd[2], (long)sd[3], (long)sd[4],
                 (long)sd[5], (unsigned long)sd[6],
                 (unsigned long)sd[7], (unsigned long)sd[8],
                 (unsigned long)sd[9], (unsigned long)sd[10],
                 (unsigned long)sd[11], (unsigned long)sd[12],
                 (unsigned long)sd[13], (unsigned long)sd[14],
                 (unsigned long)sd[15], (unsigned long)sd[33],
                 (unsigned long)sd[34], (unsigned long)sd[35],
                 (unsigned long)sd[36],
                 (unsigned long)sd[16],
                 (unsigned long)sd[17], (unsigned long)sd[18],
                 (unsigned long)sd[19], (unsigned long)sd[20],
                 (long)sd[21], (unsigned long)sd[22],
                 (unsigned long)sd[23], (unsigned long)sd[24],
                 (unsigned long)sd[25], (unsigned long)sd[26],
                 (unsigned long)sd[27], (unsigned long)sd[28],
                 (unsigned long)sd[29], (unsigned long)sd[30],
                 (unsigned long)sd[31], (unsigned long)sd[32]);
        debug_send(reply);
    }
    else if (!strcmp(command, "sdpower"))
    {
        snprintf(reply, sizeof(reply),
                 "SDPOWER pb_pin=%08lx pf_pin=%08lx pf_dat=%08lx "
                 "pf_fun=%08lx pf_sel=%08lx pf_dir=%08lx pf_pe=%08lx\r\n",
                 (unsigned long)REG_GPIO_PXPIN(1),
                 (unsigned long)REG_GPIO_PXPIN(5),
                 (unsigned long)REG_GPIO_PXDAT(5),
                 (unsigned long)REG_GPIO_PXFUN(5),
                 (unsigned long)REG_GPIO_PXSEL(5),
                 (unsigned long)REG_GPIO_PXDIR(5),
                 (unsigned long)REG_GPIO_PXPE(5));
        debug_send(reply);
    }
    else if (!strcmp(command, "sdtrace"))
    {
        fiiox5_sd_debug_trace(sd);
        snprintf(reply, sizeof(reply),
                 "SDTRACE c%lu a=%lx s=%lu e=%lu/%lu w=%08lx%08lx t=%08lx/%04lx r=%08lx%02lx "
                 "c%lu a=%lx s=%lu e=%lu/%lu w=%08lx%08lx t=%08lx/%04lx r=%08lx%02lx "
                 "c%lu a=%lx s=%lu e=%lu/%lu w=%08lx%08lx t=%08lx/%04lx r=%08lx%02lx\r\n",
                 (unsigned long)sd[0], (unsigned long)sd[1],
                 (unsigned long)sd[2], (unsigned long)sd[3],
                 (unsigned long)sd[4], (unsigned long)sd[5],
                 (unsigned long)sd[6], (unsigned long)sd[7],
                 (unsigned long)sd[8], (unsigned long)sd[9],
                 (unsigned long)sd[10], (unsigned long)sd[11],
                 (unsigned long)sd[12], (unsigned long)sd[13],
                 (unsigned long)sd[14], (unsigned long)sd[15],
                 (unsigned long)sd[16], (unsigned long)sd[17],
                 (unsigned long)sd[18], (unsigned long)sd[19],
                 (unsigned long)sd[20], (unsigned long)sd[21],
                 (unsigned long)sd[22], (unsigned long)sd[23],
                 (unsigned long)sd[24], (unsigned long)sd[25],
                 (unsigned long)sd[26], (unsigned long)sd[27],
                 (unsigned long)sd[28], (unsigned long)sd[29],
                 (unsigned long)sd[30], (unsigned long)sd[31],
                 (unsigned long)sd[32]);
        debug_send(reply);
    }
    else if (!strcmp(command, "sdprobe"))
    {
        fiiox5_sd_bitbang_probe(sd);
        snprintf(reply, sizeof(reply),
                 "SDPROBE PD pre=%08lx idle=%lu/%lu bits=%lu wait=%lu "
                 "resp=%04lx%08lx post=%08lx PE pre=%08lx idle=%lu/%lu "
                 "bits=%lu wait=%lu resp=%04lx%08lx post=%08lx\r\n",
                 (unsigned long)sd[0], (unsigned long)sd[1],
                 (unsigned long)sd[2], (unsigned long)sd[3],
                 (unsigned long)sd[4], (unsigned long)sd[5],
                 (unsigned long)sd[6], (unsigned long)sd[7],
                 (unsigned long)sd[8], (unsigned long)sd[9],
                 (unsigned long)sd[10], (unsigned long)sd[11],
                 (unsigned long)sd[12], (unsigned long)sd[13],
                 (unsigned long)sd[14], (unsigned long)sd[15]);
        debug_send(reply);
    }
    else if (!strcmp(command, "power"))
    {
        long temperature;
        fiiox5_power_debug_state(power);
        temperature = (int32_t)power[21];
        snprintf(reply, sizeof(reply),
                 "POWER status=%ld:%02lx mode=%ld:%02lx outputs=%ld:%02lx "
                 "ldo23=%ld:%02lx gpio0=%ld:%02lx gpio1=%ld:%02lx "
                 "gpio2=%ld:%02lx gpio_sig=%ld:%02lx "
                 "dcdc2=%ld:%02lx:%ldmV temp=%ld:%03lx:%ld.%ldC "
                 "adc2=%ld:%02lx\r\n",
                 (long)power[0], (unsigned long)power[1],
                 (long)power[2], (unsigned long)power[3],
                 (long)power[4], (unsigned long)power[5],
                 (long)power[6], (unsigned long)power[7],
                 (long)power[8], (unsigned long)power[9],
                 (long)power[10], (unsigned long)power[11],
                 (long)power[12], (unsigned long)power[13],
                 (long)power[14], (unsigned long)power[15],
                 (long)power[16], (unsigned long)power[17],
                 (long)power[20], (long)power[18],
                 (unsigned long)power[19], temperature / 10,
                 temperature < 0 ? -(temperature % 10) : temperature % 10,
                 (long)power[22], (unsigned long)power[23]);
        debug_send(reply);
    }
    else if (!strcmp(command, "hpfp"))
    {
        fiiox5_headphone_fingerprint(fingerprint);
        snprintf(reply, sizeof(reply),
                 "HPFP tick=%lu rc=%ld/%ld/%ld "
                 "adc=%02lx%02lx%02lx%02lx%02lx%02lx%02lx%02lx "
                 "enable=%02lx%02lx%02lx "
                 "control=%02lx%02lx%02lx%02lx%02lx%02lx%02lx%02lx "
                 "g=%lu/%lu/%lu/%lu\r\n",
                 (unsigned long)current_tick,
                 (long)(int32_t)fingerprint[0],
                 (long)(int32_t)fingerprint[9],
                 (long)(int32_t)fingerprint[13],
                 (unsigned long)fingerprint[1],
                 (unsigned long)fingerprint[2],
                 (unsigned long)fingerprint[3],
                 (unsigned long)fingerprint[4],
                 (unsigned long)fingerprint[5],
                 (unsigned long)fingerprint[6],
                 (unsigned long)fingerprint[7],
                 (unsigned long)fingerprint[8],
                 (unsigned long)fingerprint[10],
                 (unsigned long)fingerprint[11],
                 (unsigned long)fingerprint[12],
                 (unsigned long)fingerprint[14],
                 (unsigned long)fingerprint[15],
                 (unsigned long)fingerprint[16],
                 (unsigned long)fingerprint[17],
                 (unsigned long)fingerprint[18],
                 (unsigned long)fingerprint[19],
                 (unsigned long)fingerprint[20],
                 (unsigned long)fingerprint[21],
                 (unsigned long)((fingerprint[1] << 4) |
                                 (fingerprint[2] & 0x0f)),
                 (unsigned long)((fingerprint[3] << 4) |
                                 (fingerprint[4] & 0x0f)),
                 (unsigned long)((fingerprint[5] << 4) |
                                 (fingerprint[6] & 0x0f)),
                 (unsigned long)((fingerprint[7] << 4) |
                                 (fingerprint[8] & 0x0f)));
        debug_send(reply);
    }
    else if (!strcmp(command, "charge"))
    {
        int c[11];
        fiiox5_charge_debug_state(c);
        snprintf(reply, sizeof(reply),
                 "CHARGE r00=%02x r01=%02x r30=%02x r33=%02x r34=%02x "
                 "policy=%d/%d off=%d limit=%d low=%d mv=%d\r\n",
                 c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8],
                 c[9], c[10]);
        debug_send(reply);
    }
    else if (!strcmp(command, "lag-pc"))
    {
        static char text[448];

        fiiox5_lag_places(text, sizeof(text) - 2);
        strcat(text, "\r\n");
        debug_send(text);
    }
    else if (!strcmp(command, "lag"))
    {
        static char text[400];

        fiiox5_lag_report(text, sizeof(text) - 2);
        strcat(text, "\r\n");
        debug_send(text);
    }
    else if (!strcmp(command, "idle"))
    {
        static const char *const names[] = { "screen", "sound", "dark", "idle" };
        struct fiiox5_drain d[FIIOX5_DRAIN_STATES];
        uint32_t s[4];
        int n;

        fiiox5_idle_state(s, d);
        n = snprintf(reply, sizeof(reply), "IDLE audio=%lu/%lu usb=%lu/%lu",
                     (unsigned long)s[0], (unsigned long)s[2],
                     (unsigned long)s[1], (unsigned long)s[3]);
        /* name=seconds:average:lowest:highest in mA */
        for (int i = 0; i < FIIOX5_DRAIN_STATES; ++i)
            n += snprintf(reply + n, sizeof(reply) - n, " %s=%lu:%lu:%lu:%lu",
                          names[i], (unsigned long)d[i].samples / 2,
                          (unsigned long)(d[i].samples ?
                                          d[i].sum / d[i].samples / 2 : 0),
                          (unsigned long)d[i].min / 2,
                          (unsigned long)d[i].max / 2);
        snprintf(reply + n, sizeof(reply) - n, "\r\n");
        debug_send(reply);
    }
    else if (!strcmp(command, "audioclk"))
    {
        unsigned int c[7];
        fiiox5_audio_clock_state(c);
        snprintf(reply, sizeof(reply),
                 "AUDIOCLK fs=%u source=%u pll0=%u cppcr1=%08x i2scdr=%08x "
                 "i2sdiv=%08x cppcr0=%08x\r\n",
                 c[0], c[1], c[2], c[3], c[4], c[5], c[6]);
        debug_send(reply);
    }
    else if (!strcmp(command, "clock"))
    {
        fiiox5_cpu_debug_state(cpu);
        snprintf(reply, sizeof(reply),
                 "CLOCK busy=%lu idle=%lu cclk=%lu pll0=%lu "
                 "cpccr=%08lx cppcr0=%08lx tcu2=%08lx idle_ticks=%lu "
                 "tstr=%08lx invalid=%lu\r\n",
                 (unsigned long)cpu[0], (unsigned long)cpu[1],
                 (unsigned long)cpu[2], (unsigned long)cpu[3],
                 (unsigned long)cpu[4], (unsigned long)cpu[5],
                 (unsigned long)cpu[6], (unsigned long)cpu[7],
                 (unsigned long)cpu[8], (unsigned long)cpu[9]);
        debug_send(reply);
    }
#ifdef USB_ENABLE_AUDIO
    else if (!strcmp(command, "audio"))
    {
        struct usb_audio_debug_snapshot audio;
        usb_audio_get_debug_snapshot(&audio);
        snprintf(reply, sizeof(reply),
                 "AUDIO session=%lu active=%lu playing=%lu alt=%lu freq=%lu "
                 "bytes=%lu queued=%lu dropped=%lu packets=%lu statuserr=%lu "
                 "badpkt=%lu badgroup=%lu ringdrop=%lu underevents=%lu "
                 "underflow=%lu overflow=%lu volume=%ld alloc_failed=%lu\r\n",
                 (unsigned long)audio.session, (unsigned long)audio.active,
                 (unsigned long)audio.playing, (unsigned long)audio.alternate,
                 (unsigned long)audio.frequency,
                 (unsigned long)audio.bytes_received,
                 (unsigned long)audio.prebuffered,
                 (unsigned long)audio.frames_dropped,
                 (unsigned long)audio.packets_received,
                 (unsigned long)audio.packet_status_errors,
                 (unsigned long)audio.bad_packets,
                 (unsigned long)audio.bad_microframe_groups,
                 (unsigned long)audio.ring_drops,
                 (unsigned long)audio.underflow_events,
                 (unsigned long)audio.underflow,
                 (unsigned long)audio.overflow, (long)audio.volume,
                 (unsigned long)audio.alloc_failed);
        debug_send(reply);
    }
#endif
    else if (!strncmp(command, "lcd-dma ", 8) &&
             command[8] >= '0' && command[8] <= '3' && command[9] == '\0')
    {
        /* If the controller hangs the bus, the watchdog reboots the player. */
        debug_watchdog(true);
        bool ok = fiiox5_lcd_dma_step(command[8] - '0');
        debug_watchdog(false);
        snprintf(reply, sizeof(reply), "%s lcd-dma %c\r\n",
                 ok ? "OK" : "ERR", command[8]);
        debug_send(reply);
    }
    else if (!strncmp(command, "lcd-part ", 9) &&
             command[9] != '\0' && command[10] == '\0')
    {
        debug_watchdog(true);
        bool ok = fiiox5_lcd_dma_part(command[9]);
        mdelay(20); /* let a bus hang show before the reply */
        debug_watchdog(false);
        snprintf(reply, sizeof(reply), "%s lcd-part %c\r\n",
                 ok ? "OK" : "ERR", command[9]);
        debug_send(reply);
    }
    else if (!strncmp(command, "lcd-peek ", 9))
    {
        /* Offset in the LCD block, or c + offset in the clock block */
        bool cpm = command[9] == 'c';
        unsigned int offset = strtoul(command + 9 + cpm, NULL, 16);
        if ((offset & 3) || offset > (cpm ? 0x64 : 0x12c) ||
            (!cpm && (REG_CPM_CLKGR0 & CLKGR0_LCD)))
            debug_send("ERR lcd-peek\r\n");
        else
        {
            snprintf(reply, sizeof(reply), "OK %s%03x=%08lx\r\n",
                     cpm ? "c" : "", offset, (unsigned long)
                     REG32((cpm ? CPM_BASE : LCD_BASE) + offset));
            debug_send(reply);
        }
    }
    else if (!strcmp(command, "lcd-test"))
    {
        fiiox5_lcd_test_pattern();
        debug_send("OK lcd-test\r\n");
    }
    else if (!strcmp(command, "lcd-sync") || !strcmp(command, "lcd-sync 0") ||
             !strcmp(command, "lcd-sync 1"))
    {
        uint32_t sync[5];

        if (command[8] == ' ')
            fiiox5_lcd_sync_set(command[9] == '1');
        fiiox5_lcd_sync_state(sync);
        snprintf(reply, sizeof(reply),
                 "OK marks=%lu/500ms missed=%lu sync=%lu buffers=%lu "
                 "period_us=%lu\r\n",
                 (unsigned long)sync[0], (unsigned long)sync[1],
                 (unsigned long)sync[2], (unsigned long)sync[3],
                 (unsigned long)sync[4]);
        debug_send(reply);
    }
    else if (!strncmp(command, "lcd-mark ", 9) &&
             command[9] >= '0' && command[9] <= '9')
    {
        /* Panel line, then optionally microseconds to wait after the mark */
        const char *delay = strchr(command + 9, ' ');
        bool ok = fiiox5_lcd_sync_tune(atoi(command + 9),
                                       delay ? atoi(delay + 1) : 0);
        debug_send(ok ? "OK lcd-mark\r\n" : "ERR lcd-mark\r\n");
    }
    else if (!strncmp(command, "lcd-clock ", 10))
    {
        /* If the controller hangs the bus, the watchdog reboots the player. */
        debug_watchdog(true);
        bool ok = fiiox5_lcd_clock(strtoul(command + 10, NULL, 16)) &&
                  fiiox5_lcd_bench() != 0;
        debug_watchdog(false);
        debug_send(ok ? "OK lcd-clock\r\n" : "ERR lcd-clock\r\n");
    }
    else if (!strncmp(command, "usb-log ", 8))
    {
        unsigned int index = strtoul(command + 8, NULL, 10);
        uint32_t e[FIIOX5_USB_LOG_WORDS] = { 0 };
        unsigned int count = fiiox5_usb_log_get(index, e);

        if (index >= count)
            snprintf(reply, sizeof(reply), "OK end %u\r\n", count);
        else
            snprintf(reply, sizeof(reply),
                     "OK %u/%u %lu %08lx %lx %lx %lx\r\n", index, count,
                     (unsigned long)e[0], (unsigned long)e[1],
                     (unsigned long)e[2], (unsigned long)e[3],
                     (unsigned long)e[4]);
        debug_send(reply);
    }
    else if (!strcmp(command, "lcd-pace"))
    {
        uint32_t pace[6];

        fiiox5_lcd_pace(pace);
        snprintf(reply, sizeof(reply),
                 "OK scans per frame: 0=%lu 1=%lu 2=%lu 3=%lu 4=%lu more=%lu\r\n",
                 (unsigned long)pace[0], (unsigned long)pace[1],
                 (unsigned long)pace[2], (unsigned long)pace[3],
                 (unsigned long)pace[4], (unsigned long)pace[5]);
        debug_send(reply);
    }
    else if (!strcmp(command, "lcd-tear"))
    {
        fiiox5_lcd_sync_test();
        debug_send("OK lcd-tear\r\n");
    }
    else if (!strcmp(command, "lcd-bench"))
    {
        debug_watchdog(true);
        unsigned int frame = fiiox5_lcd_bench();
        unsigned int convert = fiiox5_lcd_convert_bench();
        debug_watchdog(false);
        snprintf(reply, sizeof(reply), "OK frame_us=%u convert_us=%u\r\n",
                 frame, convert);
        debug_send(reply);
    }
    else if (!strncmp(command, "lcd-gpio ", 9) &&
             command[9] >= '0' && command[9] <= '9')
    {
        fiiox5_lcd_gpio_delay(atoi(command + 9));
        debug_send("OK lcd-gpio\r\n");
    }
    else if (!strcmp(command, "key-up"))
    {
        debug_post_key(BUTTON_SCROLL_BACK);
        debug_send("OK key-up\r\n");
    }
    else if (!strcmp(command, "key-down"))
    {
        debug_post_key(BUTTON_SCROLL_FWD);
        debug_send("OK key-down\r\n");
    }
    else if (!strcmp(command, "key-select"))
    {
        debug_post_key(BUTTON_SELECT);
        debug_send("OK key-select\r\n");
    }
    else if (!strcmp(command, "key-back"))
    {
        debug_post_key(BUTTON_BACK);
        debug_send("OK key-back\r\n");
    }
    else if (!strcmp(command, "key-shortcut"))
    {
        debug_post_key(BUTTON_SHORTCUT);
        debug_send("OK key-shortcut\r\n");
    }
    else if (!strcmp(command, "key-prev"))
    {
        debug_post_key(BUTTON_PREV);
        debug_send("OK key-prev\r\n");
    }
    else if (!strcmp(command, "key-next"))
    {
        debug_post_key(BUTTON_NEXT);
        debug_send("OK key-next\r\n");
    }
    else if (!strcmp(command, "fb-info"))
    {
        snprintf(reply, sizeof(reply),
                 "FB width=%d height=%d format=rgb565le chunk=%d\r\n",
                 LCD_WIDTH, LCD_HEIGHT, X5_FB_CHUNK_PIXELS);
        debug_send(reply);
    }
    else if (debug_parse_fb_offset(command, &fb_offset))
    {
        debug_send_fb(fb_offset);
    }
    else if (!strcmp(command, "hwstub"))
    {
        fiiox5_return_to_hwstub();
    }
    else if (!strcmp(command, "help"))
    {
        debug_send("commands: ping lcd storage sector0 sdstate sdpower sdtrace sdprobe power idle lag lag-pc hpfp hpfpa hpfps clock audio lcd-dma <0-3> lcd-part <a-k|=> lcd-peek <hex> lcd-test lcd-sync [0|1] lcd-mark <line> [us] lcd-tear lcd-clock <hex> lcd-pace usb-log <n> lcd-bench lcd-gpio <nops> key-* fb-info fb <offset> fs-info fs-stat fs-mkdir fs-put fs-abort hwstub help\r\n");
    }
    else
    {
        debug_send("ERR unknown command\r\n");
    }
}

#endif /* FIIO_X5_USB_SERIAL_MONITOR */
