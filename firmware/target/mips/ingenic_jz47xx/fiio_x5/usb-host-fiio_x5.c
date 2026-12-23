/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The first FiiO X5 as a USB host, for what is plugged in with an OTG
 * adapter. The stock firmware could do it from 2.0 to 2.6; the pins and the
 * order of the steps are as there.
 *
 *  PA29  high on the board V03, which the stock firmware does not make a
 *        host; low on M00, which it does
 *  PA22  low with an OTG adapter in the socket (the ID contact)
 *  PC28  supply, shared with the sound path
 *  PE10  DRVVBUS, by the USB controller
 *
 * The controller is a Mentor MUSB. Everything is polled, transfers go
 * through the FIFO; only the sound for a USB DAC runs from the interrupt. The
 * port turns round by itself when an adapter is plugged in.
 ****************************************************************************/

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "cpu.h"
#include "power.h"
#include "backlight.h"
#include "powermgmt.h"
#include "usb_ch9.h"
#include "usb_drv.h"
#include "idle-fiio_x5.h"
#include "power-fiio_x5.h"
#include "usb.h"
#include "usb-host-fiio_x5.h"
#include "usb-drive-fiio_x5.h"
#include "usb-keys-fiio_x5.h"
#include "usb_host_audio.h"

#define PIN_BOARD       (32 * 0 + 29)
#define PIN_ID          (32 * 0 + 22)
#define PIN_SUPPLY      (32 * 2 + 28)
#define PIN_DRVVBUS     (32 * 4 + 10)

#define REG_DEVCTL      REG8(USB_BASE + 0x60)
#define DEVCTL_BDEVICE  0x80
#define DEVCTL_FSDEV    0x40
#define DEVCTL_LSDEV    0x20
#define DEVCTL_VBUS     0x18
#define DEVCTL_HM       0x04
#define DEVCTL_HOSTREQ  0x02
#define DEVCTL_SESSION  0x01

#define POWER_RESET     0x08

/* Endpoint 0 of a host */
#define REG_TYPE0       REG8(USB_BASE + 0x1a)
#define REG_NAKLIMIT0   REG8(USB_BASE + 0x1b)
#define REG_TXFUNCADDR0 REG8(USB_BASE + 0x80)
#define REG_TXHUBADDR0  REG8(USB_BASE + 0x82)
#define REG_TXHUBPORT0  REG8(USB_BASE + 0x83)
#define REG_RXFUNCADDR0 REG8(USB_BASE + 0x84)
/* Indexed: the FIFO memory of an endpoint */
#define REG_TXFIFOSZ    REG8(USB_BASE + 0x62)
#define REG_RXFIFOSZ    REG8(USB_BASE + 0x63)
#define REG_TXFIFOADD   REG16(USB_BASE + 0x64)
#define REG_RXFIFOADD   REG16(USB_BASE + 0x66)
#define REG_SOFT_RST    REG8(USB_BASE + 0x7f)
#define CSR0_RXPKTRDY   0x0001
#define CSR0_TXPKTRDY   0x0002
#define CSR0_RXSTALL    0x0004
#define CSR0_SETUPPKT   0x0008
#define CSR0_ERROR      0x0010
#define CSR0_REQPKT     0x0020
#define CSR0_STATUSPKT  0x0040
#define CSR0_NAKTIMEOUT 0x0080
#define CSR0_FLUSH      0x0100
#define CSR0_NOPING     0x0800
#define CSR0_FAILED     (CSR0_RXSTALL | CSR0_ERROR | CSR0_NAKTIMEOUT)

/* Endpoint 1 of a host, indexed; both directions are bulk */
#define REG_TXCSR       REG_USB_INCSR
#define REG_RXCSR       REG_USB_OUTCSR
#define REG_TXTYPE      REG8(USB_BASE + 0x1a)
#define REG_TXINTERVAL  REG8(USB_BASE + 0x1b)
#define REG_RXTYPE      REG8(USB_BASE + 0x1c)
#define REG_RXINTERVAL  REG8(USB_BASE + 0x1d)
#define REG_TXFUNCADDR1 REG8(USB_BASE + 0x88)
#define REG_TXHUBADDR1  REG8(USB_BASE + 0x8a)
#define REG_TXHUBPORT1  REG8(USB_BASE + 0x8b)
#define REG_RXFUNCADDR1 REG8(USB_BASE + 0x8c)
#define REG_RXHUBADDR1  REG8(USB_BASE + 0x8e)
#define REG_RXHUBPORT1  REG8(USB_BASE + 0x8f)
/* Endpoint 2, for the buttons */
#define REG_RXFUNCADDR2 REG8(USB_BASE + 0x94)
#define REG_RXHUBADDR2  REG8(USB_BASE + 0x96)
#define REG_RXHUBPORT2  REG8(USB_BASE + 0x97)
#define TXCSR_TXPKTRDY  0x0001
#define TXCSR_NOTEMPTY  0x0002
#define TXCSR_ERROR     0x0004
#define TXCSR_FLUSH     0x0008
#define TXCSR_STALL     0x0020
#define TXCSR_CLRTOGGLE 0x0040
#define TXCSR_MODE      0x2000
#define RXCSR_RXPKTRDY  0x0001
#define RXCSR_ERROR     0x0004
#define RXCSR_DATAERR   0x0008
#define RXCSR_FLUSH     0x0010
#define RXCSR_REQPKT    0x0020
#define RXCSR_STALL     0x0040
#define RXCSR_CLRTOGGLE 0x0080

#define CONTROL_TIMEOUT HZ
/* For the pull-up of the ID contact to work */
#define ID_SETTLE       (HZ*6/10)
#define BATTERY_MIN     3600
/* From the battery, in mA: the player itself and 500 mA at 5V are less */
#define DRAIN_MAX       1400

volatile bool fiiox5_usb_supply_on;

static void iso_stop(void);
static void iso_lost(void);

static struct mutex host_mtx;
static volatile bool host_active;
static bool powered;
static bool was_powered;        /* since the port became a host */
static long start_tick;
static bool connected;
static long connect_tick;
static bool reset_done;
static int resets;
static bool stopped;            /* after a fault, until it is plugged in again */
static uint32_t usbpcr_saved, usbvbfil_saved, usbrdt_saved;
static uint32_t last_status;
static struct fiiox5_host_info info;
static struct usb_drv_host_route routes[USB_DRV_HOST_ADDRS];

/* A journal for the card: the socket is taken while this is tried */
static char journal[6144];
static size_t journal_len;

void fiiox5_host_note(const char *fmt, ...)
{
    va_list ap;
    int n;

    if (journal_len + 160 > sizeof(journal))
        return;
    journal_len += snprintf(journal + journal_len, 16, "%ld ", current_tick);
    va_start(ap, fmt);
    n = vsnprintf(journal + journal_len, 140, fmt, ap);
    va_end(ap);
    journal_len += MIN(n, 139);
    journal[journal_len++] = '\n';
    journal[journal_len] = '\0';
}

void fiiox5_host_journal_clear(void)
{
    journal_len = 0;
}

const char *fiiox5_host_journal(size_t *len)
{
    *len = journal_len;
    return journal;
}

static void measure(const char *when)
{
    info.vbus_mv = fiiox5_usb_voltage(false);
    info.acin_mv = fiiox5_usb_voltage(true);
    info.drain_ma = fiiox5_battery_drain() / 2;
    fiiox5_host_note("%s: vbus %d mV, acin %d mV, battery %d mA %d mV, "
         "devctl %02x power %02x", when, info.vbus_mv, info.acin_mv,
         info.drain_ma, _battery_voltage(), REG_DEVCTL, REG_USB_POWER);
}

/*--- Power and the PHY ---*/

static void phy_mode(uint32_t clear, uint32_t set)
{
    REG_CPM_USBPCR = (REG_CPM_USBPCR & ~clear) | set;
    REG_CPM_USBPCR |= USBPCR_POR;
    udelay(30);
    REG_CPM_USBPCR &= ~USBPCR_POR;
    udelay(300);
}

static void phy_host(void)
{
    phy_mode(USBPCR_VBUSVLDEXT | USBPCR_VBUSVLDEXTSEL |
             USBPCR_OTG_DISABLE | 0x3f,
             USBPCR_USB_MODE | (3u << 28) | 0x7f);
}

static void controller_quiet(void)
{
    REG_USB_INTRINE = 0;
    REG_USB_INTROUTE = 0;
    REG_USB_INTRUSBE = 0;
    (void)REG_USB_INTRIN;
    (void)REG_USB_INTROUT;
    (void)REG_USB_INTRUSB;
    REG_USB_FADDR = 0;
    REG_USB_INDEX = 0;
}

static void drop_device(void)
{
    iso_lost();
    connected = false;
    reset_done = false;
    usb_host_enum_clear();
}

static void power_down(void)
{
    if (!powered)
        return;

    REG_DEVCTL = 0;
    __gpio_clear_pin(PIN_DRVVBUS);
    __gpio_as_output(PIN_DRVVBUS);
    if (fiiox5_audiohw_asleep)
        __gpio_clear_pin(PIN_SUPPLY);
    /* The power chip must not take what is left for a charger */
    for (int i = 0; i < 20 && fiiox5_external_power(); i++)
        sleep(HZ/20);
    fiiox5_usb_supply_on = false;
    powered = false;
    drop_device();
    fiiox5_host_note("5V off, external power %d", fiiox5_external_power());
}

static void power_up(void)
{
    fiiox5_host_note("board %s hwvers %04x epinfo %02x raminfo %02x opcr %08lx",
         info.board, REG_USB_HWVERS, REG_USB_EPINFO, REG_USB_RAMINFO,
         (unsigned long)REG_CPM_OPCR);
    measure("before");
    was_powered = true;

    REG_CPM_USBVBFIL = 0x08000080;
    REG_CPM_USBRDT |= USBRDT_VBFIL_LD_EN;

    fiiox5_usb_supply_on = true;
    powered = true;
    /* Stops charging: the battery would be charged from itself */
    power_input_status();

    __gpio_as_output(PIN_SUPPLY);
    __gpio_set_pin(PIN_SUPPLY);
    sleep(HZ/20);
    measure("supply on");

    phy_host();
    controller_quiet();
    REG_USB_POWER = 0x80 | USB_POWER_SOFTCONN | USB_POWER_HSENAB;

    __gpio_as_func0(PIN_DRVVBUS);
    REG_DEVCTL |= DEVCTL_SESSION;
    if (REG_DEVCTL & DEVCTL_BDEVICE)
        REG_DEVCTL |= DEVCTL_HOSTREQ;
    fiiox5_host_note("usbpcr %08lx", (unsigned long)REG_CPM_USBPCR);
    sleep(HZ/10);
    measure("session");
}

/*--- Control transfers ---*/

void usb_drv_host_set_route(int addr, const struct usb_drv_host_route *r)
{
    if (addr >= 0 && addr < USB_DRV_HOST_ADDRS)
        routes[addr] = *r;
}

bool usb_drv_host_high_speed(void)
{
    return REG_USB_POWER & USB_POWER_HSMODE;
}

uint32_t usb_drv_host_last_status(void)
{
    return last_status;
}

/* Until `bit` is set, or clear. stage and CSR0 are the status of a failure */
static bool ep0_wait(int stage, unsigned bit, bool set)
{
    long end = current_tick + CONTROL_TIMEOUT;

    while (1)
    {
        unsigned csr = REG_USB_CSR0;

        if (csr & CSR0_FAILED)
        {
            last_status = stage << 16 | csr;
            return false;
        }
        if (!!(csr & bit) == set)
            return true;
        if (TIME_AFTER(current_tick, end) || !(REG_DEVCTL & DEVCTL_HM))
        {
            last_status = 0x80000000 | stage << 16 | csr;
            return false;
        }
        yield();
    }
}

static void ep0_clear(void)
{
    REG_USB_CSR0 = 0;
    for (int i = 0; i < 2; i++)
        if (REG_USB_CSR0 & (CSR0_RXPKTRDY | CSR0_TXPKTRDY))
            REG_USB_CSR0 = CSR0_FLUSH;
    REG_USB_CSR0 = 0;
}

static void ep0_write(const uint8_t *p, int n)
{
    while (n-- > 0)
        REG8(USB_FIFO_EP(0)) = *p++;
}

static int host_control(int addr, int reqtype, int req, int value, int index,
                        uint8_t *data, int len)
{
    const struct usb_drv_host_route *r = &routes[addr];
    const uint8_t setup[8] = { reqtype, req, value, value >> 8,
                               index, index >> 8, len, len >> 8 };
    int mps = r->mps ? r->mps : 64, done = 0;

    REG_USB_INDEX = 0;
    ep0_clear();
    REG_USB_FADDR = addr;
    REG_TXFUNCADDR0 = addr;
    REG_RXFUNCADDR0 = addr;
    REG_TXHUBADDR0 = r->tt_hub;
    REG_TXHUBPORT0 = r->tt_port;
    REG_TYPE0 = r->high_speed ? 0x40 :
                (REG_DEVCTL & DEVCTL_LSDEV) ? 0xc0 : 0x80;
    REG_NAKLIMIT0 = 0;

    ep0_write(setup, sizeof(setup));
    REG_USB_CSR0 = CSR0_SETUPPKT | CSR0_TXPKTRDY;
    if (!ep0_wait(1, CSR0_TXPKTRDY, false))
        goto fail;

    if (reqtype & USB_DIR_IN)
    {
        while (done < len)
        {
            int n;

            REG_USB_CSR0 = CSR0_REQPKT | CSR0_NOPING;
            if (!ep0_wait(2, CSR0_RXPKTRDY, true))
                goto fail;
            n = REG_USB_COUNT0 & 0x7f;
            for (int i = 0; i < n; i++)
            {
                uint8_t b = REG8(USB_FIFO_EP(0));
                if (done + i < len)
                    data[done + i] = b;
            }
            REG_USB_CSR0 = 0;
            done += MIN(n, len - done);
            if (n < mps)
                break;
        }
        REG_USB_CSR0 = CSR0_STATUSPKT | CSR0_TXPKTRDY | CSR0_NOPING;
        if (!ep0_wait(3, CSR0_TXPKTRDY, false))
            goto fail;
    }
    else
    {
        while (done < len)
        {
            int n = MIN(mps, len - done);

            ep0_write(data + done, n);
            REG_USB_CSR0 = CSR0_TXPKTRDY | CSR0_NOPING;
            if (!ep0_wait(2, CSR0_TXPKTRDY, false))
                goto fail;
            done += n;
        }
        REG_USB_CSR0 = CSR0_STATUSPKT | CSR0_REQPKT | CSR0_NOPING;
        if (!ep0_wait(3, CSR0_RXPKTRDY, true))
            goto fail;
    }
    REG_USB_CSR0 = 0;
    return done;

fail:
    fiiox5_host_note("control %02x %02x %04x to %d failed: %08lx", reqtype, req, value,
         addr, (unsigned long)last_status);
    ep0_clear();
    return -1;
}

int usb_drv_host_control(int addr, int reqtype, int req, int value,
                         int index, void *data, int len)
{
    int n = -1;

    if (!host_active || addr < 0 || addr >= USB_DRV_HOST_ADDRS)
        return -1;
    mutex_lock(&host_mtx);
    if (host_active && powered)
        n = host_control(addr, reqtype, req, value, index, data, len);
    mutex_unlock(&host_mtx);
    return n;
}

/*--- Bulk transfers, on endpoint 1 ---*/

static int bulk_mps_in, bulk_mps_out;

void fiiox5_host_bulk_toggle(bool in)
{
    mutex_lock(&host_mtx);
    if (!host_active)
    {
        mutex_unlock(&host_mtx);
        return;
    }
    REG_USB_INDEX = 1;
    /* The FIFO can hold two packets */
    for (int i = 0; i < 2; i++)
    {
        if (in)
            REG_RXCSR = RXCSR_CLRTOGGLE |
                (REG_RXCSR & RXCSR_RXPKTRDY ? RXCSR_FLUSH : 0);
        else
            REG_TXCSR = TXCSR_MODE | TXCSR_CLRTOGGLE |
                (REG_TXCSR & TXCSR_NOTEMPTY ? TXCSR_FLUSH : 0);
    }
    if (in)
        REG_RXCSR = 0;
    else
        REG_TXCSR = TXCSR_MODE;
    mutex_unlock(&host_mtx);
}

void fiiox5_host_bulk_open(int addr, const struct fiiox5_host_bulk *b)
{
    const struct usb_drv_host_route *r = &routes[addr];
    int type = (r->high_speed ? 0x40 : 0x80) | USB_ENDPOINT_XFER_BULK << 4;

    mutex_lock(&host_mtx);
    bulk_mps_in = b->mps_in;
    bulk_mps_out = b->mps_out;
    if (!host_active)
    {
        mutex_unlock(&host_mtx);
        return;
    }
    REG_USB_INDEX = 1;
    REG_USB_INMAXP = b->mps_out;
    REG_USB_OUTMAXP = b->mps_in;
    REG_TXTYPE = type | b->ep_out;
    REG_RXTYPE = type | b->ep_in;
    /* No limit of NAKs: the time is limited here */
    REG_TXINTERVAL = 0;
    REG_RXINTERVAL = 0;
    REG_TXFUNCADDR1 = addr;
    REG_RXFUNCADDR1 = addr;
    REG_TXHUBADDR1 = REG_RXHUBADDR1 = r->tt_hub;
    REG_TXHUBPORT1 = REG_RXHUBPORT1 = r->tt_port;
    mutex_unlock(&host_mtx);
    fiiox5_host_bulk_toggle(true);
    fiiox5_host_bulk_toggle(false);
}

/* Until `bits` are gone (out) or there (in): 0, or FIIOX5_BULK_... */
static int bulk_wait(bool in, long end)
{
    const unsigned stall = in ? RXCSR_STALL : TXCSR_STALL;
    const unsigned error = in ? RXCSR_ERROR | RXCSR_DATAERR : TXCSR_ERROR;

    for (int spins = 0; ; spins++)
    {
        unsigned csr = in ? REG_RXCSR : REG_TXCSR;

        if (csr & stall)
            return FIIOX5_BULK_STALL;
        if (csr & error)
            return FIIOX5_BULK_ERROR;
        if (in ? csr & RXCSR_RXPKTRDY :
                 !(csr & (TXCSR_TXPKTRDY | TXCSR_NOTEMPTY)))
            return 0;
        /* The next packet of a transfer is a few microseconds away, the
         * first one the time the drive takes */
        if (spins < 200)
            continue;
        if (TIME_AFTER(current_tick, end) || !(REG_DEVCTL & DEVCTL_HM) ||
            __gpio_get_pin(PIN_ID))
            return FIIOX5_BULK_ERROR;
        yield();
    }
}

static int bulk_out(const uint8_t *p, int len, long end)
{
    int done = 0;

    while (done < len)
    {
        int n = MIN(len - done, bulk_mps_out), rc, i = 0;

        if (!((uintptr_t)p & 3))
            for (; i + 4 <= n; i += 4)
                REG32(USB_FIFO_EP(1)) = *(const uint32_t *)(p + i);
        for (; i < n; i++)
            REG8(USB_FIFO_EP(1)) = p[i];
        REG_TXCSR = TXCSR_MODE | TXCSR_TXPKTRDY;
        rc = bulk_wait(false, end);
        if (rc < 0)
            return rc;
        p += n;
        done += n;
    }
    return done;
}

static int bulk_in(uint8_t *p, int len, long end)
{
    int done = 0;

    for (int packets = 1; done < len; packets++)
    {
        int n, rc, i = 0;

        REG_RXCSR = RXCSR_REQPKT;
        rc = bulk_wait(true, end);
        if (rc < 0)
            return rc;
        n = REG_USB_OUTCOUNT;
        if (n > len - done)
            return FIIOX5_BULK_ERROR;
        if (!((uintptr_t)p & 3))
            for (; i + 4 <= n; i += 4)
                *(uint32_t *)(p + i) = REG32(USB_FIFO_EP(1));
        for (; i < n; i++)
            p[i] = REG8(USB_FIFO_EP(1));
        REG_RXCSR = 0;
        p += n;
        done += n;
        if (n < bulk_mps_in)
            break;
        if (packets % 8 == 0)
            yield();
    }
    return done;
}

/* Bytes, or FIIOX5_BULK_... Endpoint 0 keeps its own index, so that both can
 * be used in turn. */
int fiiox5_host_bulk(bool in, void *data, int len, long timeout)
{
    int rc = FIIOX5_BULK_ERROR;

    if (!host_active)
        return rc;
    mutex_lock(&host_mtx);
    if (host_active && powered && connected)
    {
        long end = current_tick + timeout;

        REG_USB_INDEX = 1;
        rc = in ? bulk_in(data, len, end) : bulk_out(data, len, end);
        if (rc < 0)
        {
            last_status = in ? REG_RXCSR : REG_TXCSR;
            if (in)
                REG_RXCSR = REG_RXCSR & RXCSR_RXPKTRDY ? RXCSR_FLUSH : 0;
            else
                REG_TXCSR = TXCSR_MODE |
                    (REG_TXCSR & TXCSR_NOTEMPTY ? TXCSR_FLUSH : 0);
        }
        REG_USB_INDEX = 0;
    }
    mutex_unlock(&host_mtx);
    return rc;
}

/*--- The sound stream, also on endpoint 1: a DAC is not a drive ---*/

#define REG_FIFOSIZE    REG8(USB_BASE + 0x1f)   /* where it is fixed */
#define CONFIG_DYNFIFO  0x04
/* In the FIFO memory, behind what the endpoints have as a device */
#define ISO_FIFO_TX     4096
#define ISO_FIFO_RX     (ISO_FIFO_TX + 2 * ISO_PACKET)
#define ISO_PACKET      1024

static struct usb_drv_host_iso iso_cfg;
static struct usb_drv_host_iso_stats iso_stats;
static uint32_t iso_buf[ISO_PACKET / 4];
static uint32_t iso_acc;                /* samples owed, 16.16 */
static int iso_max;                     /* sample frames in a packet */
static bool iso_high_speed, iso_busy;
static int iso_frame, iso_ahead;
static unsigned iso_elapsed;
static bool iso_fifo_moved;
#define KEYS_FIFO_RX    (ISO_FIFO_RX + 64)
static bool keys_on;                    /* endpoint 2 is read */
static uint8_t keys_sz_saved;
static uint16_t keys_add_saved;
static uint8_t fifo_sz_saved[2];
static uint16_t fifo_add_saved[2];

static bool fifo_can_move(void)
{
    REG_USB_INDEX = 0;
    return (REG_USB_CONFIGDATA & CONFIG_DYNFIFO) &&
           (4 << (REG_USB_RAMINFO & 15)) >= KEYS_FIFO_RX + 64;
}

static void iso_feedback(void)
{
    unsigned csr = REG_RXCSR;
    uint32_t v = 0, nom = iso_cfg.nominal;
    int n;

    if (csr & RXCSR_REQPKT && !(csr & (RXCSR_RXPKTRDY | RXCSR_ERROR)))
        return;
    if (csr & RXCSR_RXPKTRDY)
    {
        n = REG_USB_OUTCOUNT;
        for (int i = 0; i < n; i++)
        {
            uint8_t b = REG8(USB_FIFO_EP(1));
            if (i < 4)
                v |= (uint32_t)b << (8 * i);
        }
        if (!iso_high_speed)
            v = (v & 0xffffff) << 2;        /* 10.14 */
        iso_stats.fb_raw = v;
        /* More than an eighth off is noise, not a rate */
        if (n >= 3 && v > nom - nom / 8 && v < nom + nom / 8)
        {
            iso_stats.feedback = MIN(v, ((uint32_t)iso_max << 16) /
                                        iso_cfg.interval_out);
            iso_stats.fb_ok++;
        }
        else
            iso_stats.fb_bad++;
    }
    else if (csr & RXCSR_ERROR)
        iso_stats.errors++;
    REG_RXCSR = RXCSR_REQPKT;
}

/* With interrupts off and endpoint 1 selected */
static void iso_service(void)
{
    const int per_ms = iso_high_speed ? 8 : 1;
    int frame, ahead;

    if (iso_cfg.ep_fb)
        iso_feedback();

    /* The FIFO has room for two packets */
    for (int i = 0; i < 2 && !(REG_TXCSR & TXCSR_TXPKTRDY); i++)
    {
        const uint8_t *p = (const uint8_t *)iso_buf;
        int n, bytes, b = 0;

        if (iso_cfg.begin && !iso_cfg.begin())
            return;
        iso_acc += iso_stats.feedback * iso_cfg.interval_out;
        n = MIN((int)(iso_acc >> 16), iso_max);
        iso_acc -= (uint32_t)n << 16;
        bytes = n * iso_cfg.frame_bytes;
        iso_cfg.fill((uint8_t *)iso_buf, n);
        for (; b + 4 <= bytes; b += 4)
            REG32(USB_FIFO_EP(1)) = iso_buf[b / 4];
        for (; b < bytes; b++)
            REG8(USB_FIFO_EP(1)) = p[b];
        /* Zeros would clear these two flags */
        REG_TXCSR = TXCSR_MODE | TXCSR_NOTEMPTY | TXCSR_ERROR |
                    TXCSR_TXPKTRDY;
        iso_stats.frames++;
    }

    /* Packets given less those the bus had time for: it only falls when a
     * frame went by without one. One interrupt more or less is no loss. */
    frame = REG_USB_FRAME & 0x7ff;
    iso_elapsed += ((frame - iso_frame) & 0x7ff) * per_ms;
    iso_frame = frame;
    ahead = (int)(iso_stats.frames - iso_elapsed / iso_cfg.interval_out);
    if (iso_stats.frames <= 2 || ahead > iso_ahead)
        iso_ahead = ahead;
    else if (iso_ahead - ahead > per_ms)
    {
        iso_stats.underruns += iso_ahead - ahead;
        iso_ahead = ahead;
    }
}

/* With interrupts off and endpoint 2 selected */
static void keys_service(void)
{
    unsigned csr = REG_RXCSR;
    uint8_t report[64];
    int n;

    fiiox5_keys_tick();
    if (csr & RXCSR_STALL)
    {
        REG_RXCSR = 0;
        fiiox5_keys_release();
        keys_on = false;
        return;
    }
    if (csr & RXCSR_RXPKTRDY)
    {
        n = REG_USB_OUTCOUNT;
        for (int i = 0; i < n; i++)
        {
            uint8_t b = REG8(USB_FIFO_EP(2));
            if (i < (int)sizeof(report))
                report[i] = b;
        }
        fiiox5_keys_report(report, MIN(n, (int)sizeof(report)));
    }
    else if (csr & RXCSR_REQPKT && !(csr & RXCSR_ERROR))
        return;
    REG_RXCSR = RXCSR_REQPKT;
}

void fiiox5_host_iso_kick(void)
{
    int oldlevel = disable_irq_save();

    /* fill() can end up here again */
    if (host_active && iso_stats.running && !iso_stats.lost && !iso_busy)
    {
        uint8_t index = REG_USB_INDEX;

        iso_busy = true;
        REG_USB_INDEX = 1;
        iso_service();
        if (keys_on)
        {
            REG_USB_INDEX = 2;
            keys_service();
        }
        REG_USB_INDEX = index;
        iso_busy = false;
    }
    restore_irq(oldlevel);
}

bool fiiox5_host_irq(void)
{
    if (!host_active)
        return false;
    (void)REG_USB_INTRIN;
    (void)REG_USB_INTROUT;
    fiiox5_host_iso_kick();
    return true;
}

static void iso_lost(void)
{
    if (iso_stats.running)
        iso_stats.lost = true;
}

static void iso_flush(void)
{
    for (int i = 0; i < 2; i++)
    {
        REG_TXCSR = TXCSR_MODE | TXCSR_CLRTOGGLE |
            (REG_TXCSR & (TXCSR_TXPKTRDY | TXCSR_NOTEMPTY) ? TXCSR_FLUSH : 0);
        REG_RXCSR = RXCSR_CLRTOGGLE |
            (REG_RXCSR & RXCSR_RXPKTRDY ? RXCSR_FLUSH : 0);
    }
    REG_TXCSR = TXCSR_MODE;
    REG_RXCSR = 0;
}

/* The caller holds the lock */
static void iso_stop(void)
{
    int oldlevel;

    if (!iso_stats.running)
        return;
    tick_remove_task(fiiox5_host_iso_kick);
    oldlevel = disable_irq_save();
    iso_stats.running = false;
    REG_USB_INTRINE = 0;
    REG_USB_INTROUTE = 0;
    if (keys_on)
    {
        keys_on = false;
        fiiox5_keys_release();
    }
    REG_USB_INDEX = 2;
    REG_RXCSR = RXCSR_CLRTOGGLE |
        (REG_RXCSR & RXCSR_RXPKTRDY ? RXCSR_FLUSH : 0);
    REG_RXCSR = 0;
    if (iso_fifo_moved)
    {
        REG_RXFIFOSZ = keys_sz_saved;
        REG_RXFIFOADD = keys_add_saved;
    }
    REG_USB_INDEX = 1;
    iso_flush();
    if (iso_fifo_moved)
    {
        REG_TXFIFOSZ = fifo_sz_saved[0];
        REG_RXFIFOSZ = fifo_sz_saved[1];
        REG_TXFIFOADD = fifo_add_saved[0];
        REG_RXFIFOADD = fifo_add_saved[1];
        iso_fifo_moved = false;
    }
    REG_USB_INDEX = 0;
    restore_irq(oldlevel);
}

static int log2_interval(int n)
{
    int i = 0;

    while (n > 1)
    {
        n >>= 1;
        i++;
    }
    return i;
}

bool usb_drv_host_iso_start(const struct usb_drv_host_iso *iso)
{
    const struct usb_drv_host_route *r = &routes[iso->addr];
    int packet = usb_drv_host_iso_max_packet(r->high_speed,
                                             iso->interval_out);
    int type = (r->high_speed ? 0x40 : 0x80) | USB_ENDPOINT_XFER_ISOC << 4;
    int oldlevel;

    mutex_lock(&host_mtx);
    iso_stop();
    if (!host_active || !powered || !connected)
    {
        mutex_unlock(&host_mtx);
        return false;
    }
    iso_cfg = *iso;
    memset(&iso_stats, 0, sizeof(iso_stats));
    iso_stats.feedback = iso->nominal;
    iso_high_speed = r->high_speed;
    iso_max = MIN(iso->mps_out, packet) / iso->frame_bytes;
    iso_acc = 0;
    iso_elapsed = 0;
    iso_ahead = 0;

    oldlevel = disable_irq_save();
    iso_fifo_moved = fifo_can_move();
    REG_USB_INDEX = 2;
    keys_sz_saved = REG_RXFIFOSZ;
    keys_add_saved = REG_RXFIFOADD;
    if (iso_fifo_moved)
    {
        REG_RXFIFOSZ = 3;                   /* 64 */
        REG_RXFIFOADD = KEYS_FIFO_RX / 8;
    }
    REG_USB_INDEX = 1;
    iso_flush();
    fifo_sz_saved[0] = REG_TXFIFOSZ;
    fifo_sz_saved[1] = REG_RXFIFOSZ;
    fifo_add_saved[0] = REG_TXFIFOADD;
    fifo_add_saved[1] = REG_RXFIFOADD;
    if (iso_fifo_moved)
    {
        REG_TXFIFOSZ = 0x10 | 7;            /* 2 * 1024 */
        REG_RXFIFOSZ = 3;                   /* 64 */
        REG_TXFIFOADD = ISO_FIFO_TX / 8;
        REG_RXFIFOADD = ISO_FIFO_RX / 8;
    }
    REG_USB_INMAXP = iso->mps_out;
    REG_USB_OUTMAXP = iso->ep_fb ? iso->mps_fb : 64;
    REG_TXTYPE = type | iso->ep_out;
    REG_RXTYPE = type | (iso->ep_fb & 0xf);
    REG_TXINTERVAL = log2_interval(iso->interval_out) + 1;
    REG_RXINTERVAL = log2_interval(iso->interval_fb) + 1;
    REG_TXFUNCADDR1 = REG_RXFUNCADDR1 = iso->addr;
    REG_TXHUBADDR1 = REG_RXHUBADDR1 = r->tt_hub;
    REG_TXHUBPORT1 = REG_RXHUBPORT1 = r->tt_port;
    REG_USB_INDEX = 0;
    iso_frame = REG_USB_FRAME & 0x7ff;
    iso_stats.running = true;
    REG_USB_INTRINE = 1 << 1;
    REG_USB_INTROUTE = iso->ep_fb ? 1 << 1 : 0;
    fiiox5_host_iso_kick();
    restore_irq(oldlevel);
    /* Goes on after a refill that was skipped */
    tick_add_task(fiiox5_host_iso_kick);
    mutex_unlock(&host_mtx);

    fiiox5_host_note("stream: %d bytes a sample, packets %d of %d, every %d, "
                     "feedback %02x", iso->frame_bytes, iso->mps_out, packet,
                     iso->interval_out, iso->ep_fb);
    fiiox5_host_note("fifo: %s, was tx %02x at %04x, rx %02x at %04x",
                     iso_fifo_moved ? "moved" : "fixed", fifo_sz_saved[0],
                     fifo_add_saved[0], fifo_sz_saved[1], fifo_add_saved[1]);
    return true;
}

/* The buttons are read as long as the stream runs */
static void keys_start(void)
{
    const struct usb_drv_host_enum *e = usb_host_get_enum();
    const struct usb_drv_host_route *r = &routes[e->addr];
    int ep, mps, interval, oldlevel;

    if (!fiiox5_keys_open(&ep, &mps, &interval))
        return;
    mutex_lock(&host_mtx);
    oldlevel = disable_irq_save();
    if (host_active && iso_stats.running && !iso_stats.lost)
    {
        REG_USB_INDEX = 2;
        REG_RXCSR = RXCSR_CLRTOGGLE |
            (REG_RXCSR & RXCSR_RXPKTRDY ? RXCSR_FLUSH : 0);
        REG_USB_OUTMAXP = mps;
        REG_RXTYPE = (r->high_speed ? 0x40 : 0x80) |
                     USB_ENDPOINT_XFER_INT << 4 | ep;
        REG_RXINTERVAL = interval;
        REG_RXFUNCADDR2 = e->addr;
        REG_RXHUBADDR2 = r->tt_hub;
        REG_RXHUBPORT2 = r->tt_port;
        REG_RXCSR = RXCSR_REQPKT;
        REG_USB_INDEX = 0;
        keys_on = true;
    }
    restore_irq(oldlevel);
    mutex_unlock(&host_mtx);
}

void usb_drv_host_iso_stop(void)
{
    mutex_lock(&host_mtx);
    iso_stop();
    mutex_unlock(&host_mtx);
}

void usb_drv_host_iso_set_nominal(uint32_t nominal)
{
    int oldlevel = disable_irq_save();
    iso_cfg.nominal = nominal;
    iso_stats.feedback = nominal;
    restore_irq(oldlevel);
}

int usb_drv_host_iso_max_packet(bool high_speed, int interval_out)
{
    int oldlevel, size = ISO_PACKET;
    uint8_t index;

    (void)interval_out;
    if (!host_active)
        return 0;
    oldlevel = disable_irq_save();
    index = REG_USB_INDEX;
    if (!fifo_can_move())
    {
        REG_USB_INDEX = 1;
        size = 1 << (REG_FIFOSIZE & 15);
        /* A drive's packets have always fitted */
        size = MIN(MAX(size, 512), ISO_PACKET);
    }
    REG_USB_INDEX = index;
    restore_irq(oldlevel);
    return high_speed ? size : MIN(size, 1023);
}

void usb_drv_host_iso_get_stats(struct usb_drv_host_iso_stats *st)
{
    int oldlevel = disable_irq_save();
    *st = iso_stats;
    restore_irq(oldlevel);
}

/*--- The port ---*/

static void state(const char *when)
{
    if (!was_powered)
        return;
    fiiox5_host_note("  %s: devctl %02x power %02x usbpcr %08lx", when, REG_DEVCTL,
         REG_USB_POWER, (unsigned long)REG_CPM_USBPCR);
}

void usb_drv_host_start(void)
{
    mutex_lock(&host_mtx);
    fiiox5_usb_phy(true);
    __cpm_start_otg();
    controller_quiet();
    if (!usbpcr_saved)
    {
        usbpcr_saved = REG_CPM_USBPCR;
        usbvbfil_saved = REG_CPM_USBVBFIL;
        usbrdt_saved = REG_CPM_USBRDT;
    }
    __gpio_as_input(PIN_BOARD);

    info.board = __gpio_get_pin(PIN_BOARD) ? "V03" : "M00";
    REG_DEVCTL = 0;
    REG_USB_POWER = 0;
    phy_host();
    start_tick = current_tick;
    info.adapter = false;
    was_powered = false;
    powered = false;
    stopped = false;
    drop_device();
    host_active = true;
    mutex_unlock(&host_mtx);
}

static void device_mode(void)
{
    state("from");

    /* The session has to end while the PHY is still that of a host. High
     * speed stays on for ever otherwise, and with it there is no pull-up. */
    phy_host();
    REG_DEVCTL = 0;
    REG_USB_POWER = 0;
    sleep(HZ/2);
    state("closed");

    phy_mode(~USBPCR_POR, usbpcr_saved & ~(USBPCR_POR | USBPCR_VBUSVLDEXT));
    sleep(HZ/20);
    REG_CPM_USBPCR |= usbpcr_saved & USBPCR_VBUSVLDEXT;
    sleep(HZ/20);
    if (!(REG_DEVCTL & DEVCTL_SESSION))
    {
        REG_DEVCTL = DEVCTL_SESSION;
        sleep(HZ/20);
    }
    state("device");
}

bool fiiox5_host_adapter(void)
{
    return !__gpio_get_pin(PIN_ID);
}

void usb_drv_host_stop(void)
{
    mutex_lock(&host_mtx);
    iso_lost();
    iso_stop();
    host_active = false;
    power_down();
    controller_quiet();
    REG_CPM_USBVBFIL = usbvbfil_saved;
    REG_CPM_USBRDT = usbrdt_saved;
    device_mode();
    mutex_unlock(&host_mtx);
}

static void fault(const char *why)
{
    measure(why);
    power_down();
    stopped = true;
}

static void reset_and_enumerate(void)
{
    const struct usb_drv_host_enum *e = usb_host_get_enum();

    reset_done = true;
    for (int attempt = 0; attempt < 3; attempt++)
    {
        resets++;
        sleep(HZ/10);
        REG_USB_POWER |= POWER_RESET;
        sleep(HZ*6/100);
        REG_USB_POWER &= ~POWER_RESET;
        sleep(HZ/50);
        fiiox5_host_note("reset: devctl %02x power %02x", REG_DEVCTL, REG_USB_POWER);
        if (!(REG_DEVCTL & DEVCTL_HM))
            continue;
        usb_host_enumerate();
        if (e->result == 1)
        {
            fiiox5_host_note("device %02x%02x:%02x%02x \"%s\" \"%s\", %s speed", e->dev[9],
                 e->dev[8], e->dev[11], e->dev[10], e->manufacturer,
                 e->product, e->high_speed ? "high" : "full");
            for (int i = 0; i + 2 <= e->cfg_len && e->cfg[i] >= 2;
                 i += e->cfg[i])
            {
                const uint8_t *c = &e->cfg[i];

                if (i + c[0] > e->cfg_len)
                    break;
                if (c[1] == USB_DT_CONFIG && c[0] >= 9)
                    fiiox5_host_note("config: %d mA", c[8] * 2);
                else if (c[1] == USB_DT_INTERFACE && c[0] >= 9)
                    fiiox5_host_note("interface %d.%d %02x/%02x/%02x", c[2], c[3], c[5],
                         c[6], c[7]);
                else if (c[1] == USB_DT_ENDPOINT && c[0] >= 7)
                    fiiox5_host_note("endpoint %02x type %d size %d", c[2], c[3] & 3,
                         (c[4] | c[5] << 8) & 0x7ff);
            }
            measure("in use");
            return;
        }
        fiiox5_host_note("enumeration failed at \"%s\"", e->step ? e->step : "?");
    }
}

void usb_drv_host_poll(struct usb_drv_host_status *st)
{
    static const char * const speeds[] = { "?", "low", "full", "high" };
    unsigned irq, devctl;
    int speed;

    st->active = host_active;
    if (!host_active)
        return;
    mutex_lock(&host_mtx);
    st->active = host_active;
    if (!host_active)
    {
        mutex_unlock(&host_mtx);
        return;
    }

    static bool id_noted;
    bool low = fiiox5_host_adapter();

    if (!low && !id_noted)
    {
        id_noted = true;
        fiiox5_host_note("ID contact: high after %ld ticks as a host",
                         current_tick - start_tick);
    }
    if (TIME_BEFORE(current_tick, start_tick + ID_SETTLE))
        low = false;
    if (info.adapter != low)
    {
        info.adapter = !info.adapter;
        fiiox5_host_note("adapter %s", info.adapter ? "in" : "out");
        stopped = false;
    }

    if (!info.adapter)
    {
        power_down();
        info.state = "Plug in the OTG adapter";
    }
    else if (!powered && fiiox5_external_power())
        info.state = "External power: 5V stays off";
    else if (!powered && _battery_voltage() < BATTERY_MIN)
        info.state = "Battery too low";
    else if (stopped)
        info.state = "Overload, 5V off. Plug it in again";
    else
    {
        if (!powered)
            power_up();

        irq = REG_USB_INTRUSB;
        if (irq & ~USB_INTR_SOF)
            fiiox5_host_note("event %02x: devctl %02x power %02x", irq, REG_DEVCTL,
                 REG_USB_POWER);
        /* Gone just when the player's own DAC was switched off: then the 5V
         * need its supply */
        if (irq & (USB_INTR_DISCONNECT | USB_INTR_VBUS_ERR) &&
            info.adapter && fiiox5_audio_keep_awake(connect_tick))
            fiiox5_host_note("the player's DAC stays on from now");
        if (irq & USB_INTR_DISCONNECT)
            drop_device();
        if (irq & USB_INTR_CONNECT)
        {
            drop_device();
            /* A device pulled out can give both events at once */
            connected = REG_DEVCTL & (DEVCTL_FSDEV | DEVCTL_LSDEV);
            connect_tick = current_tick;
        }

        info.vbus_mv = fiiox5_usb_voltage(false);
        info.acin_mv = fiiox5_usb_voltage(true);
        info.drain_ma = fiiox5_battery_drain() / 2;

        if (irq & USB_INTR_VBUS_ERR)
            fault("VBUS error");
        else if (info.drain_ma > DRAIN_MAX)
            fault("overload");
        else if (connected && !reset_done)
            reset_and_enumerate();
        info.state = !connected ? "Looking for a device" :
                     usb_host_get_enum()->result < 0 ? "Device does not answer" :
                     "Device connected";
    }

    devctl = REG_DEVCTL;
    speed = !connected ? 0 : (REG_USB_POWER & USB_POWER_HSMODE) ? 3 :
            (devctl & DEVCTL_LSDEV) ? 1 : (devctl & DEVCTL_FSDEV) ? 2 : 0;
    st->host_mode = devctl & DEVCTL_HM;
    st->vbus = (devctl & DEVCTL_VBUS) == DEVCTL_VBUS;
    st->connected = connected;
    st->enabled = connected && reset_done && (devctl & DEVCTL_HM);
    st->line = (devctl & DEVCTL_LSDEV) ? 2 : (devctl & DEVCTL_FSDEV) ? 1 : 0;
    st->speed = connected ? speeds[speed] : "-";
    st->resets = resets;
    st->regs[0].name = "DEVCTL";
    st->regs[0].val = devctl;
    st->regs[1].name = "POWER";
    st->regs[1].val = REG_USB_POWER;
    st->regs[2].name = "USBPCR";
    st->regs[2].val = REG_CPM_USBPCR;
    st->nregs = 3;
    mutex_unlock(&host_mtx);
}

void fiiox5_host_get_info(struct fiiox5_host_info *i)
{
    *i = info;
}

/*--- Playback to a DAC ---*/

static bool audio_auto = true;
static volatile bool audio_wanted, audio_try;
static volatile bool hub_watch;
static int audio_device;

void usb_set_dac_output(int mode)
{
    audio_auto = mode != 0;
}

/* The thread below does it: it may come from an interrupt */
void usb_host_stream(bool on)
{
    audio_wanted = on;
    audio_try = on;
}

void usb_host_hub_watch(bool on)
{
    hub_watch = on;
}

bool usb_dac_playing(void)
{
    return !strcmp(usb_host_audio_get_status()->state, "on");
}

void fiiox5_host_audio_note(void)
{
    const struct usb_host_audio_status *a = usb_host_audio_get_status();
    struct usb_drv_host_iso_stats st;

    fiiox5_keys_note();
    usb_drv_host_iso_get_stats(&st);
    if (!st.frames)
        return;
    fiiox5_host_note("sound now: %s, %lu Hz (reads %lu), %d cB (%d by the DAC), %u packets, "
                     "%u lost, %u errors, feedback %u ok %u bad %08lx",
                     a->state, (unsigned long)a->rate_set,
                     (unsigned long)a->rate_read, a->gain_cb,
                     a->dac_volume ? a->dac_cb : 0, st.frames,
                     st.underruns, st.errors, st.fb_ok, st.fb_bad,
                     (unsigned long)st.fb_raw);
}

/* audio_update() looks at it itself */
void usb_host_volume_changed(void)
{
}

static void audio_stop(void)
{
    fiiox5_host_audio_note();
    usb_host_audio_stop();
}

/* now: which device there is, 0 for none */
static void audio_update(int now)
{
    const struct usb_host_audio_status *a = usb_host_audio_get_status();
    static long hub_tick, dac_tick;
    static bool dac_slept, dac_noted = true;
    int min, max, res;
    bool follows;

    if (now != audio_device)
    {
        if (usb_dac_playing())
            audio_stop();
        audio_device = now;
        usb_host_stream(now && audio_auto);
    }
    if (usb_dac_playing())
    {
        if (hub_watch && TIME_AFTER(current_tick, hub_tick + HZ))
        {
            hub_tick = current_tick;
            if (!usb_host_hub_device_present())
                audio_wanted = false;
        }
        /* What it saves, for the journal */
        if (fiiox5_audiohw_asleep != dac_slept)
        {
            dac_slept = !dac_slept;
            dac_tick = current_tick;
            dac_noted = false;
            fiiox5_host_note("player's DAC %s, battery was %d mA",
                             dac_slept ? "off" : "on", info.drain_ma);
        }
        if (!dac_noted && TIME_AFTER(current_tick, dac_tick + 3*HZ))
        {
            dac_noted = true;
            fiiox5_host_note("  now %d mA", info.drain_ma);
        }
        if (!audio_wanted)
            audio_stop();
        else
            usb_host_audio_volume();
    }
    else if (now && audio_wanted && audio_try)
    {
        audio_try = false;
        if (usb_host_audio_start())
        {
            fiiox5_host_note("sound: class %d, setting %d.%d, %d channels, "
                             "%d of %d bits, %lu Hz", a->uac, a->iface,
                             a->alt, a->channels, a->bits, a->subslot * 8,
                             (unsigned long)a->rate_set);
            usb_host_audio_volume_range(&min, &max, &res, &follows);
            fiiox5_host_note("volume: %d to %d, step %d of 1/256 dB, %s", min,
                             max, res, follows ? "follows" : "fixed");
            keys_start();
        }
        else
        {
            fiiox5_host_note("sound: %s (%08lx)", a->state,
                             (unsigned long)a->ctrl_status);
            usb_drv_host_iso_stop();
        }
    }
}

/*--- The adapter ---*/

/* The ID contact only tells whether an adapter is plugged in while the PHY is
 * that of a host: a device's has no pull-up there, and then it is low all the
 * time. So the port waits as a host, without 5V, as long as there is no cable
 * and somebody looks at the screen. */
static void NORETURN_ATTR host_thread(void)
{
    struct usb_drv_host_status st;
    int stable = 0;

    /* Until the power chip has told whether there is a cable */
    sleep(3*HZ);
    while (1)
    {
        bool on = usb_host_probe_active();
        bool want;

        sleep(on ? HZ/5 : HZ/2);
        on = usb_host_probe_active();
        if (on)
        {
            int now;

            usb_drv_host_poll(&st);
            now = st.active && connected &&
                  usb_host_get_enum()->result == 1 ? resets : 0;
            fiiox5_drive_update(now);
            audio_update(now);
        }
        else
        {
            fiiox5_drive_update(0);
            audio_update(0);
        }

        want = (on && info.adapter) ||
               (!fiiox5_external_power() && is_backlight_on(true) &&
                usb_get_mode() != USB_MODE_MASS_STORAGE);
        stable = want == on ? 0 : stable + 1;
        if (stable >= 2)
        {
            stable = 0;
            usb_set_host_probe(want);
        }
    }
}

void fiiox5_host_init(void)
{
    static long host_stack[(DEFAULT_STACK_SIZE * 4) / sizeof(long)];

    mutex_init(&host_mtx);
    /* As the stock firmware sets it */
    __gpio_as_input(PIN_ID);
    __gpio_enable_pull(PIN_ID);
    fiiox5_drive_init();
    create_thread(host_thread, host_stack, sizeof(host_stack), 0, "usb host"
                  IF_PRIO(, PRIORITY_USER_INTERFACE) IF_COP(, CPU));
}
