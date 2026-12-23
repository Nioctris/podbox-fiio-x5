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
 * through the FIFO. There is no host interrupt.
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
#include "usb-host-fiio_x5.h"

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

#define CONTROL_TIMEOUT HZ
#define BATTERY_MIN     3600
/* From the battery, in mA: the player itself and 500 mA at 5V are less */
#define DRAIN_MAX       1400

volatile bool fiiox5_usb_supply_on;

static struct mutex host_mtx;
static bool host_mtx_ready;
static volatile bool host_active;
static bool powered;
static bool connected;
static bool reset_done;
static int resets;
static bool announced;          /* in the journal; 5V is next */
static bool stopped;            /* after a fault, waiting for a retry */
static uint32_t usbpcr_saved, usbvbfil_saved, usbrdt_saved;
static uint32_t last_status;
static struct fiiox5_host_info info;
static struct usb_drv_host_route routes[USB_DRV_HOST_ADDRS];

/* A journal for the card: the socket is taken while this is tried */
static char journal[6144];
static size_t journal_len;

static void note(const char *fmt, ...)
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
    note("%s: vbus %d mV, acin %d mV, battery %d mA %d mV, "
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
    note("5V off, external power %d", fiiox5_external_power());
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
    note("usbpcr %08lx", (unsigned long)REG_CPM_USBPCR);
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
    note("control %02x %02x %04x to %d failed: %08lx", reqtype, req, value,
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

/*--- The port ---*/

static void state(const char *when)
{
    note("  %s: devctl %02x power %02x usbpcr %08lx", when, REG_DEVCTL,
         REG_USB_POWER, (unsigned long)REG_CPM_USBPCR);
}

void usb_drv_host_start(void)
{
    if (!host_mtx_ready)
    {
        mutex_init(&host_mtx);
        host_mtx_ready = true;
    }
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
    /* An input with its pull-up, as the stock firmware reads it */
    __gpio_as_input(PIN_ID);
    __gpio_enable_pull(PIN_ID);

    info.board = __gpio_get_pin(PIN_BOARD) ? "V03" : "M00";
    note("start: board %s hwvers %04x epinfo %02x raminfo %02x opcr %08lx",
         info.board, REG_USB_HWVERS, REG_USB_EPINFO, REG_USB_RAMINFO,
         (unsigned long)REG_CPM_OPCR);
    state("start");
    powered = false;
    announced = false;
    stopped = false;
    resets = 0;
    drop_device();
    host_active = true;
    mutex_unlock(&host_mtx);
}

/* Which of these makes a device of the controller again is being found out:
 * the test screen goes through them until a computer gives an address. */
static const char * const backs[FIIOX5_HOST_BACKS] =
{
    "session closed first",
    "PHY as in FW2.6",      /* stays as for a host, VBUS is the real one */
    "controller reset",
    "PHY and clock off",
};
static int back;

/* The reset forgets how the FIFO memory is divided, if that can be set */
static void controller_reset(void)
{
    uint8_t size[3][2];
    uint16_t addr[3][2];

    for (int ep = 1; ep < 3; ep++)
    {
        REG_USB_INDEX = ep;
        size[ep][0] = REG_TXFIFOSZ;
        size[ep][1] = REG_RXFIFOSZ;
        addr[ep][0] = REG_TXFIFOADD;
        addr[ep][1] = REG_RXFIFOADD;
        note("  fifo %d: tx %02x at %04x, rx %02x at %04x", ep, size[ep][0],
             addr[ep][0], size[ep][1], addr[ep][1]);
    }
    REG_SOFT_RST = 0x03;
    sleep(HZ/20);
    note("  reset register %02x", REG_SOFT_RST);
    for (int ep = 1; ep < 3; ep++)
    {
        REG_USB_INDEX = ep;
        REG_TXFIFOSZ = size[ep][0];
        REG_RXFIFOSZ = size[ep][1];
        REG_TXFIFOADD = addr[ep][0];
        REG_RXFIFOADD = addr[ep][1];
    }
    controller_quiet();
}

static void device_mode(void)
{
    note("back %d: %s", back, backs[back]);
    state("from");

    /* The session has to end while the PHY is still that of a host. High
     * speed stays on for ever otherwise, and with it there is no pull-up. */
    phy_host();
    REG_DEVCTL = 0;
    REG_USB_POWER = 0;
    sleep(HZ/2);
    state("closed");

    if (back == 1)
    {
        /* Without a cable the controller opens the session when it comes */
        if (!fiiox5_external_power())
            return;
        goto session;
    }
    if (back == 3)
    {
        __cpm_suspend_otgphy();
        REG_CPM_USBPCR |= USBPCR_POR;
        __cpm_stop_otg();
        sleep(HZ/2);
        __cpm_start_otg();
        __cpm_resume_otgphy();
        sleep(HZ/20);
    }

    phy_mode(~USBPCR_POR, usbpcr_saved & ~(USBPCR_POR | USBPCR_VBUSVLDEXT));
    if (back == 2)
        controller_reset();
    sleep(HZ/20);
    REG_CPM_USBPCR |= usbpcr_saved & USBPCR_VBUSVLDEXT;
    sleep(HZ/20);
    state("device");
session:
    if (!(REG_DEVCTL & DEVCTL_SESSION))
    {
        REG_DEVCTL = DEVCTL_SESSION;
        sleep(HZ/20);
        state("session by hand");
    }
}

const char *fiiox5_host_set_back(int way)
{
    back = way;
    return backs[way];
}

/* A computer has given the player an address */
bool fiiox5_host_computer(void)
{
    return REG_USB_FADDR != 0;
}

bool fiiox5_host_adapter(void)
{
    return !__gpio_get_pin(PIN_ID);
}

void fiiox5_host_power_off(void)
{
    if (!host_active)
        return;
    mutex_lock(&host_mtx);
    stopped = true;
    power_down();
    mutex_unlock(&host_mtx);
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

/* What the controller is like as a device again */
void fiiox5_host_note_device(void)
{
    note("device mode: devctl %02x power %02x faddr %02x usbpcr %08lx "
         "opcr %08lx", REG_DEVCTL, REG_USB_POWER, REG_USB_FADDR,
         (unsigned long)REG_CPM_USBPCR, (unsigned long)REG_CPM_OPCR);
}

void fiiox5_host_retry(void)
{
    if (!host_active)
        return;
    mutex_lock(&host_mtx);
    stopped = false;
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
        note("reset: devctl %02x power %02x", REG_DEVCTL, REG_USB_POWER);
        if (!(REG_DEVCTL & DEVCTL_HM))
            continue;
        usb_host_enumerate();
        if (e->result == 1)
        {
            note("device %02x%02x:%02x%02x \"%s\" \"%s\", %s speed", e->dev[9],
                 e->dev[8], e->dev[11], e->dev[10], e->manufacturer,
                 e->product, e->high_speed ? "high" : "full");
            for (int i = 0; i + 2 <= e->cfg_len && e->cfg[i] >= 2;
                 i += e->cfg[i])
            {
                const uint8_t *c = &e->cfg[i];

                if (i + c[0] > e->cfg_len)
                    break;
                if (c[1] == USB_DT_CONFIG && c[0] >= 9)
                    note("config: %d mA", c[8] * 2);
                else if (c[1] == USB_DT_INTERFACE && c[0] >= 9)
                    note("interface %d.%d %02x/%02x/%02x", c[2], c[3], c[5],
                         c[6], c[7]);
                else if (c[1] == USB_DT_ENDPOINT && c[0] >= 7)
                    note("endpoint %02x type %d size %d", c[2], c[3] & 3,
                         (c[4] | c[5] << 8) & 0x7ff);
            }
            measure("in use");
            return;
        }
        note("enumeration failed at \"%s\"", e->step ? e->step : "?");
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
        note("adapter %s", info.adapter ? "in" : "out");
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
        info.state = "Overload, 5V off. Select: try again";
    else if (!powered && !announced)
    {
        /* The caller saves the journal before 5V goes on: should the player
         * not survive that, the card tells */
        note("switching 5V on");
        announced = true;
        info.state = "Switching 5V on";
    }
    else
    {
        announced = false;
        if (!powered)
            power_up();

        irq = REG_USB_INTRUSB;
        if (irq & ~USB_INTR_SOF)
            note("event %02x: devctl %02x power %02x", irq, REG_DEVCTL,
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
