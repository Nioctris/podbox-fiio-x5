/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * A drive plugged into the first FiiO X5 with an OTG adapter: USB mass
 * storage, bulk only, SCSI commands. It is the last drive of the player,
 * after the card slots, comes and goes as a card does, and is read only.
 ****************************************************************************/

#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "storage.h"
#include "disk.h"
#include "usb_ch9.h"
#include "usb_drv.h"
#include "usb-host-fiio_x5.h"
#include "usb-drive-fiio_x5.h"

#define DRIVE           (NUM_DRIVES - 1)
#define SECTOR          512
/* Sectors of one command. Longer ones keep the screen waiting. */
#define MAX_COUNT       128
#define TIMEOUT         (3*HZ)
#define READY_TIMEOUT   (8*HZ)
#define MAX_LUNS        8

#define CBW_LEN         31
#define CSW_LEN         13
#define CBW_SIGNATURE   0x43425355
#define CSW_SIGNATURE   0x53425355

#define REQ_RESET       0xff
#define REQ_MAX_LUN     0xfe

#define RC_FAILED       (-1)    /* the drive refused the command */
#define RC_TRANSPORT    (-2)

static struct mutex drive_mtx;
static int device;              /* which one this is, 0: none */
static volatile bool present;   /* ready to be read */
static bool announced;          /* the rest of the player knows it */
static struct fiiox5_host_bulk pipe;
static int address, interface, lun;
static uint32_t sectors;
static uint32_t tag;
static char vendor[9], product[17], revision[5];
static const char *state = "none";
static unsigned long read_sectors, read_ticks;
static int errors;
static long last_activity;

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v, bool big)
{
    for (int i = 0; i < 4; i++)
        p[i] = v >> (big ? 24 - 8*i : 8*i);
}

static bool clear_halt(bool in)
{
    int ep = in ? pipe.ep_in | USB_DIR_IN : pipe.ep_out;
    bool ok = usb_drv_host_control(address, USB_RECIP_ENDPOINT,
                                   USB_REQ_CLEAR_FEATURE, 0, ep, NULL, 0) == 0;

    fiiox5_host_bulk_toggle(in);
    return ok;
}

static bool recover(void)
{
    if (usb_drv_host_control(address, USB_TYPE_CLASS | USB_RECIP_INTERFACE,
                             REQ_RESET, 0, interface, NULL, 0) < 0)
        return false;
    sleep(HZ/20);
    return clear_halt(true) && clear_halt(false);
}

/* A command that reads `len` bytes, or none. The bytes that came, or RC_... */
static int command(const uint8_t *cdb, int cdb_len, void *data, int len)
{
    uint32_t block[(CBW_LEN + 3) / 4];
    uint8_t *b = (uint8_t *)block;
    int done = 0, rc;

    memset(block, 0, sizeof(block));
    put32(b, CBW_SIGNATURE, false);
    put32(b + 4, ++tag, false);
    put32(b + 8, len, false);
    b[12] = 0x80;
    b[13] = lun;
    b[14] = cdb_len;
    memcpy(b + 15, cdb, cdb_len);
    if (fiiox5_host_bulk(false, b, CBW_LEN, TIMEOUT) != CBW_LEN)
        return RC_TRANSPORT;

    if (len > 0)
    {
        done = fiiox5_host_bulk(true, data, len, TIMEOUT);
        if (done == FIIOX5_BULK_STALL)
        {
            done = 0;
            if (!clear_halt(true))
                return RC_TRANSPORT;
        }
        else if (done < 0)
            return RC_TRANSPORT;
    }

    rc = fiiox5_host_bulk(true, b, CSW_LEN, TIMEOUT);
    if (rc == FIIOX5_BULK_STALL && clear_halt(true))
        rc = fiiox5_host_bulk(true, b, CSW_LEN, TIMEOUT);
    if (rc != CSW_LEN || letoh32(block[0]) != CSW_SIGNATURE ||
        letoh32(block[1]) != tag || b[12] > 1)
        return RC_TRANSPORT;
    return b[12] ? RC_FAILED : done;
}

/* Why the last command was refused: the sense key and the code */
static int sense(void)
{
    static const uint8_t cdb[6] = { 0x03, 0, 0, 0, 18 };
    uint8_t s[20];
    int n = command(cdb, sizeof(cdb), s, 18);

    return n < 14 ? -1 : (s[2] & 15) << 16 | s[12] << 8 | s[13];
}

static void copy_text(char *to, const uint8_t *from, int len)
{
    memcpy(to, from, len);
    while (len > 0 && (to[len - 1] == ' ' || to[len - 1] == '\0'))
        len--;
    to[len] = '\0';
}

/* The bulk only interface with SCSI commands, and its endpoints */
static bool find_interface(const struct usb_drv_host_enum *e)
{
    bool ours = false;

    memset(&pipe, 0, sizeof(pipe));
    for (int i = 0; i + 2 <= e->cfg_len && e->cfg[i] >= 2; i += e->cfg[i])
    {
        const uint8_t *c = &e->cfg[i];

        if (i + c[0] > e->cfg_len)
            break;
        if (c[1] == USB_DT_INTERFACE && c[0] >= 9)
        {
            if (pipe.ep_in && pipe.ep_out)
                break;
            ours = c[3] == 0 && c[5] == 8 && c[6] == 6 && c[7] == 0x50;
            if (ours)
            {
                interface = c[2];
                memset(&pipe, 0, sizeof(pipe));
            }
        }
        else if (ours && c[1] == USB_DT_ENDPOINT && c[0] >= 7 &&
                 (c[3] & 3) == USB_ENDPOINT_XFER_BULK)
        {
            int mps = (c[4] | c[5] << 8) & 0x7ff;

            if (mps == 0 || mps > 512)
                continue;
            if (c[2] & USB_DIR_IN)
            {
                pipe.ep_in = c[2] & 15;
                pipe.mps_in = mps;
            }
            else
            {
                pipe.ep_out = c[2] & 15;
                pipe.mps_out = mps;
            }
        }
    }
    return pipe.ep_in && pipe.ep_out;
}

/* A card reader has a unit for each slot: the first with a medium is it.
 * Spins up for a few seconds, if it has to. */
static bool wait_ready(void)
{
    static const uint8_t test[6];
    long end = current_tick + READY_TIMEOUT;
    uint8_t max_lun = 0;
    int luns;

    /* Those with one unit may refuse this */
    if (usb_drv_host_control(address, USB_DIR_IN | USB_TYPE_CLASS |
                             USB_RECIP_INTERFACE, REQ_MAX_LUN, 0, interface,
                             &max_lun, 1) != 1)
        max_lun = 0;
    luns = MIN(max_lun + 1, MAX_LUNS);

    while (1)
    {
        int empty = 0;

        for (lun = 0; lun < luns; lun++)
        {
            int rc = command(test, sizeof(test), NULL, 0), why;

            if (rc == 0)
                return true;
            if (rc == RC_TRANSPORT)
            {
                errors++;
                if (!recover())
                    return false;
                continue;
            }
            why = sense();
            if ((why >> 8) == 0x23a)    /* no medium */
                empty++;
        }
        if (empty == luns)
        {
            state = "no card in the reader";
            return false;
        }
        if (TIME_AFTER(current_tick, end) || !fiiox5_host_adapter())
            return false;
        sleep(HZ/5);
    }
}

static bool open_drive(void)
{
    static const uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36 };
    static const uint8_t capacity[10] = { 0x25 };
    const struct usb_drv_host_enum *e = usb_host_get_enum();
    uint8_t b[36];

    if (!find_interface(e))
    {
        state = "not a drive";
        return false;
    }
    address = e->addr;
    read_sectors = read_ticks = 0;
    errors = 0;
    state = "does not get ready";
    fiiox5_host_bulk_open(address, &pipe);

    if (!wait_ready())
        return false;
    vendor[0] = product[0] = revision[0] = '\0';
    if (command(inquiry, sizeof(inquiry), b, 36) >= 36)
    {
        copy_text(vendor, b + 8, 8);
        copy_text(product, b + 16, 16);
        copy_text(revision, b + 32, 4);
    }
    if (command(capacity, sizeof(capacity), b, 8) != 8)
    {
        state = "size unknown";
        return false;
    }
    sectors = be32(b) + 1;
    fiiox5_host_note("drive: unit %d \"%s\" \"%s\", %lu sectors of %lu", lun,
                     vendor, product, (unsigned long)sectors,
                     (unsigned long)be32(b + 4));
    if (be32(b + 4) != SECTOR || sectors == 0)
    {
        /* 0: more than 2 TB */
        state = sectors ? "sectors are not 512 bytes" : "too large";
        return false;
    }
    state = "ready";
    return true;
}

void fiiox5_drive_init(void)
{
    mutex_init(&drive_mtx);
}

void fiiox5_drive_update(int now)
{
    if (now == device)
        return;

    present = false;
    if (announced)
    {
        fiiox5_host_note("drive: gone, %lu kB read, %d errors",
                         read_sectors / 2, errors);
        announced = false;
        queue_broadcast(SYS_HOTSWAP_EXTRACTED, DRIVE);
    }
    mutex_lock(&drive_mtx);
    device = now;
    state = "none";
    present = now && open_drive();
    if (now && !present)
        fiiox5_host_note("drive: %s", state);
    mutex_unlock(&drive_mtx);
    if (present)
    {
        announced = true;
        queue_broadcast(SYS_HOTSWAP_INSERTED, DRIVE);
    }
}

const char *fiiox5_drive_state(void)
{
    if (present)
        for (int v = 0; v < NUM_VOLUMES; v++)
            if (volume_drive(v) == DRIVE)
                return "ready, read only";
    return present ? "no FAT32 on it" : state;
}

void fiiox5_drive_speed(unsigned long *kb, unsigned long *ticks, int *errs)
{
    *kb = read_sectors / 2;
    *ticks = read_ticks;
    *errs = errors;
}

/*--- For storage.c ---*/

static int read_some(uint32_t start, int count, void *buf)
{
    uint8_t cdb[10] = { 0x28, 0, 0, 0, 0, 0, 0, count >> 8, count, 0 };

    put32(cdb + 2, start, true);
    for (int attempt = 0; attempt < 3 && present; attempt++)
    {
        int rc = command(cdb, sizeof(cdb), buf, count * SECTOR);

        if (rc == count * SECTOR)
            return 0;
        errors++;
        if (rc == RC_FAILED)
            fiiox5_host_note("drive: read %lu+%d refused, sense %06x",
                             (unsigned long)start, count, sense());
        else
        {
            fiiox5_host_note("drive: read %lu+%d failed: %d, status %08lx",
                             (unsigned long)start, count, rc,
                             (unsigned long)usb_drv_host_last_status());
            if (!recover())
            {
                /* Each further read would take seconds to fail. What is
                 * mounted goes when the drive is taken out. */
                state = "does not answer";
                present = false;
            }
        }
    }
    return -1;
}

int usbdrive_read_sectors(int drive, sector_t start, int count, void *buf)
{
    uint8_t *p = buf;
    int rc = count > 0 ? 0 : -1;
    long begin;
    (void)drive;

    mutex_lock(&drive_mtx);
    begin = current_tick;
    if (!present || start >= sectors || (sector_t)count > sectors - start)
        rc = -1;
    while (rc == 0 && count > 0)
    {
        int n = MIN(count, MAX_COUNT);

        rc = read_some(start, n, p);
        start += n;
        count -= n;
        p += n * SECTOR;
        read_sectors += n;
    }
    last_activity = current_tick;
    read_ticks += current_tick - begin;
    mutex_unlock(&drive_mtx);
    return rc;
}

int usbdrive_write_sectors(int drive, sector_t start, int count,
                           const void *buf)
{
    (void)drive;
    (void)start;
    (void)count;
    (void)buf;
    return -1;
}

bool usbdrive_present(int drive)
{
    (void)drive;
    return present;
}

void usbdrive_get_info(int drive, struct storage_info *info)
{
    (void)drive;
    info->sector_size = SECTOR;
    info->num_sectors = present ? sectors : 0;
    info->vendor = vendor;
    info->product = product;
    info->revision = revision;
}

int usbdrive_event(long id, intptr_t data)
{
    if (id == SYS_HOTSWAP_INSERTED || id == SYS_HOTSWAP_EXTRACTED)
        return 0;
    return storage_event_default_handler(id, data, last_activity,
                                         STORAGE_USB_BIT);
}
