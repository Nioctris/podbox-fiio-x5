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
 * through the FIFO. There is no host interrupt. The port turns round by
 * itself when an adapter is plugged in.
 ****************************************************************************/

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "cpu.h"
#include "power.h"
#include "powermgmt.h"
#include "usb_ch9.h"
#include "usb_drv.h"
#include "idle-fiio_x5.h"
#include "power-fiio_x5.h"
#include "usb.h"
#include "usb-host-fiio_x5.h"
#include "usb-drive-fiio_x5.h"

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
#define BATTERY_MIN     3600
/* From the battery, in mA: the player itself and 500 mA at 5V are less */
#define DRAIN_MAX       1400

volatile bool fiiox5_usb_supply_on;

static struct mutex host_mtx;
static volatile bool host_active;
static bool powered;
static bool connected;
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
    measure("before");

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

/*--- The port ---*/

static void state(const char *when)
{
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
    fiiox5_host_note("start: board %s hwvers %04x epinfo %02x raminfo %02x opcr %08lx",
         info.board, REG_USB_HWVERS, REG_USB_EPINFO, REG_USB_RAMINFO,
         (unsigned long)REG_CPM_OPCR);
    state("start");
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

    if (info.adapter != !__gpio_get_pin(PIN_ID))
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
        if (irq & USB_INTR_DISCONNECT)
            drop_device();
        if (irq & USB_INTR_CONNECT)
        {
            drop_device();
            /* A device pulled out can give both events at once */
            connected = REG_DEVCTL & (DEVCTL_FSDEV | DEVCTL_LSDEV);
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

/*--- The adapter ---*/

/* The pull-up of the ID contact is in the PHY. The PHY of a device has it
 * off, and then the contact is low without an adapter too. */
static bool adapter_plugged_in(void)
{
    const uint32_t mask = USBPCR_OTG_DISABLE | (3u << 28);
    static bool noted;
    uint32_t before;
    bool low = true;

    if (!fiiox5_host_adapter())
        return false;
    /* The port does not turn round meanwhile */
    mutex_lock(&host_mtx);
    if (host_active)
    {
        mutex_unlock(&host_mtx);
        return true;
    }
    fiiox5_usb_phy(true);
    __cpm_resume_otgphy();      /* whatever it was at the start */
    before = REG_CPM_USBPCR & mask;
    REG_CPM_USBPCR = (REG_CPM_USBPCR & ~mask) | (3u << 28);
    for (int i = 0; i < 6 && low; i++)
    {
        udelay(200);
        low = fiiox5_host_adapter();
        if (low)
            sleep(HZ/100);
    }
    REG_CPM_USBPCR = (REG_CPM_USBPCR & ~mask) | before;
    /* A cable may have come meanwhile */
    if (fiiox5_usb_parked())
        fiiox5_usb_phy(false);
    mutex_unlock(&host_mtx);
    if (!low && !noted)
    {
        noted = true;
        fiiox5_host_note("ID contact: low only without its pull-up");
    }
    return low;
}

/* Turns the port round when an adapter is plugged in and back when it is
 * taken out, and tells the drive what is there */
static void NORETURN_ATTR host_thread(void)
{
    struct usb_drv_host_status st;
    int stable = 0;

    while (1)
    {
        bool on = usb_host_probe_active();
        bool want;

        sleep(on ? HZ/5 : HZ/2);
        on = usb_host_probe_active();
        want = on ? fiiox5_host_adapter() :
               !fiiox5_external_power() &&
               usb_get_mode() != USB_MODE_MASS_STORAGE &&
               adapter_plugged_in();
        if (on)
        {
            usb_drv_host_poll(&st);
            fiiox5_drive_update(st.active && connected &&
                                usb_host_get_enum()->result == 1 ? resets : 0);
        }
        else
            fiiox5_drive_update(0);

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
    static long host_stack[(DEFAULT_STACK_SIZE * 2) / sizeof(long)];

    mutex_init(&host_mtx);
    /* As the stock firmware sets it */
    __gpio_as_input(PIN_ID);
    __gpio_enable_pull(PIN_ID);
    fiiox5_drive_init();
    create_thread(host_thread, host_stack, sizeof(host_stack), 0, "usb host"
                  IF_PRIO(, PRIORITY_USER_INTERFACE) IF_COP(, CPU));
}
