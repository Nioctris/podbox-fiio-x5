/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2016 Roman Stolyarov
 * Copyright (C) 2020 Solomon Peachy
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

#include "config.h"
//#define LOGF_ENABLE
#include <string.h>
#include "logf.h"
#include "kernel.h"
#include "panic.h"
#include "system.h"
#include "usb_ch9.h"
#include "usb_drv.h"
#include "usb_core.h"
#include "cpu.h"
#include "thread.h"
#include "usb.h"
#ifdef FIIO_X5_USB_LOG
#include "usb-fiio_x5.h"
#include "usb-host-fiio_x5.h"
#endif
#ifdef FIIO_X5_PLL172_DIAGNOSTIC
#include "pll172-diag-fiio-x5.h"
#endif

#define USE_USB_DMA

#define PIN_USB_DET      (32*4+19)
#define IRQ_USB_DET      GPIO_IRQ(PIN_USB_DET)
#define GPIO_USB_DET     GPIO147

#define PIN_USB_DRVVBUS  (32*4+10)
#define PIN_USB_OTG_ID   (32*3+7)

#define EP_BUF_LEFT(ep)  ((ep)->length - (ep)->sent)
#define EP_PTR(ep)       ((void*)((unsigned int)(ep)->buf + (ep)->sent))
#define EP_NUMBER(ep)    (((int)(ep) - (int)&endpoints[0])/sizeof(struct usb_endpoint))
#define EP_NUMBER2(ep)   (EP_NUMBER((ep))/2)
#define TOTAL_EP()       (sizeof(endpoints)/sizeof(struct usb_endpoint))
/* endpoints[] holds the IN half of each pair first, see usb_drv_ep_init() */
#define EP_IS_IN(ep)     (EP_NUMBER((ep))%2 == 0)

#define TXCSR_WZC_BITS (USB_INCSR_SENTSTALL | USB_INCSR_UNDERRUN | USB_INCSR_FFNOTEMPT | USB_INCSR_INCOMPTX)
#define RXCSR_WZC_BITS (USB_OUTCSR_SENTSTALL | USB_OUTCSR_OVERRUN | USB_OUTCSR_OUTPKTRDY)

/* NOTE:  IN/OUT is from the HOST perspective.  We're a peripheral, so:
     IN = DEV->HOST, (ie we send)
     OUT = HOST->DEV, (ie we recv)
*/

enum ep_type {
    ep_control,
    ep_bulk,
    ep_interrupt,
    ep_isochronous
};

struct usb_endpoint {
    enum ep_type type;
    const long fifo_addr;
    unsigned short fifo_size;
    bool allocated;
    int use_dma;  /* -1 = no, 0 = mode_0, 1 = mode_1 */

    struct semaphore complete;

    uint8_t config;

    volatile void *buf;
    volatile size_t length;
    union {
        volatile size_t sent;
        volatile size_t received;
    };
    volatile int rc;
    volatile bool busy;
    volatile bool wait;
};

#define EP_INIT(_type, _fifo_addr, _fifo_size, _buf) \
    { .type = (_type), .fifo_addr = (_fifo_addr), .fifo_size = (_fifo_size), \
      .buf = (_buf), .use_dma = -1, \
      .length = 0, .busy = false, .wait = false, .allocated = false }

#define short_not_ok 1   /* only works for mass storage.. */
#define ep_doublebuf(__ep) 0

static union {
    int buf[64 / sizeof(int)];
    struct usb_ctrlrequest request;
} ep0_rx;

#ifdef FIIO_X5_PLL172_DIAGNOSTIC
static volatile uint32_t x5_usb_reset_generation;

uint32_t fiiox5_usb_reset_generation(void)
{
    return x5_usb_reset_generation;
}
#endif

static volatile bool ep0_data_supplied = false;
static volatile bool ep0_data_requested = false;
static volatile bool ep0_ack_pending = false;
static volatile bool ep0_status_in_pending = false;
static volatile bool ep0_status_out_pending = false;
static volatile bool ep0_set_address_request = false;
static volatile int ep0_pending_address = -1;

enum ep0_hw_status {
    EP0_HW_STATUS_NONE,
    EP0_HW_STATUS_IN_ACTIVE,
    EP0_HW_STATUS_IN_DONE,
    EP0_HW_STATUS_OUT_ACTIVE,
    EP0_HW_STATUS_OUT_DONE,
};

static volatile enum ep0_hw_status ep0_hw_status = EP0_HW_STATUS_NONE;

#ifdef HAVE_USB_DEVICE_VENDOR_REQUEST
#define X5_DIAG_REQUEST 0x5a
#define X5_DIAG_VERSION 1
#define X5_DIAG_MAGIC 0x31443558u /* "X5D1" */
#define X5_MSC_DIAG_REQUEST 0x5c
#define X5_MSC_DIAG_VERSION 2
#define X5_MSC_DIAG_MAGIC 0x324d3558u /* "X5M2" */
#define X5_RECOVERY_REQUEST 0x5b
#define X5_RECOVERY_VALUE 0x4857u /* "HW" */

#ifdef FIIO_X5_HWSTUB_RECOVERY
static volatile bool x5_recovery_pending;
extern void fiiox5_return_to_hwstub(void);

static void x5_finish_recovery_request(void)
{
    if (x5_recovery_pending)
    {
        x5_recovery_pending = false;
        fiiox5_return_to_hwstub();
    }
}
#else
#define x5_finish_recovery_request() do { } while (0)
#endif

extern void fiiox5_lcd_diag_state(uint32_t *state);
extern void fiiox5_backlight_diag_state(uint32_t *state);
#ifdef FIIO_X5_USB_MODE_SELECTOR
extern void fiiox5_usb_mode_diag_state(uint32_t *state);
extern void fiiox5_usb_storage_diag_state(uint32_t *state);
extern void fiiox5_usb_out_state(uint32_t *state);
#endif

static void x5_diag_put_u16(uint8_t **out, uint16_t value)
{
    *(*out)++ = value;
    *(*out)++ = value >> 8;
}

static void x5_diag_put_u32(uint8_t **out, uint32_t value)
{
    *(*out)++ = value;
    *(*out)++ = value >> 8;
    *(*out)++ = value >> 16;
    *(*out)++ = value >> 24;
}

int usb_drv_device_vendor_request(const struct usb_ctrlrequest *req,
                                  uint8_t *response,
                                  size_t response_capacity)
{
    enum { HEADER_SIZE = 12, VALUE_COUNT = 37, SNAPSHOT_SIZE =
           HEADER_SIZE + VALUE_COUNT * sizeof(uint32_t),
           MSC_USB_VALUE_COUNT = 8, MSC_STORAGE_VALUE_COUNT = 18,
           MSC_OUT_VALUE_COUNT = 15,
           MSC_VALUE_COUNT = MSC_USB_VALUE_COUNT + MSC_STORAGE_VALUE_COUNT +
                             MSC_OUT_VALUE_COUNT,
           MSC_SNAPSHOT_SIZE = HEADER_SIZE + MSC_VALUE_COUNT * sizeof(uint32_t) };
    uint32_t value[MSC_VALUE_COUNT];
    uint8_t *out = response;
    int flags;
    unsigned int i;

#ifdef FIIO_X5_HWSTUB_RECOVERY
    if (req->bRequestType == (USB_DIR_OUT | USB_TYPE_VENDOR | USB_RECIP_DEVICE) &&
        req->bRequest == X5_RECOVERY_REQUEST &&
        req->wValue == X5_RECOVERY_VALUE && req->wIndex == 0 &&
        req->wLength == 0)
    {
        x5_recovery_pending = true;
        return 0;
    }
#endif

#ifdef FIIO_X5_USB_MODE_SELECTOR
    if (req->bRequestType == (USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE) &&
        req->bRequest == X5_MSC_DIAG_REQUEST &&
        req->wValue == X5_MSC_DIAG_VERSION && req->wIndex == 0 &&
        response_capacity >= MSC_SNAPSHOT_SIZE)
    {
        flags = disable_irq_save();
        fiiox5_usb_mode_diag_state(&value[0]);
        fiiox5_usb_storage_diag_state(&value[MSC_USB_VALUE_COUNT]);
        fiiox5_usb_out_state(&value[MSC_USB_VALUE_COUNT +
                                    MSC_STORAGE_VALUE_COUNT]);
        restore_irq(flags);

        x5_diag_put_u32(&out, X5_MSC_DIAG_MAGIC);
        x5_diag_put_u16(&out, X5_MSC_DIAG_VERSION);
        x5_diag_put_u16(&out, MSC_SNAPSHOT_SIZE);
        x5_diag_put_u32(&out, current_tick);
        for (i = 0; i < MSC_VALUE_COUNT; ++i)
            x5_diag_put_u32(&out, value[i]);
        return MSC_SNAPSHOT_SIZE;
    }
#endif

    if (req->bRequestType != (USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE) ||
        req->bRequest != X5_DIAG_REQUEST || req->wValue != X5_DIAG_VERSION ||
        req->wIndex != 0 || response_capacity < SNAPSHOT_SIZE)
        return -1;

    flags = disable_irq_save();
    fiiox5_lcd_diag_state(&value[0]);
    value[4] = REG_CPM_CPCCR;
    value[5] = REG_CPM_CLKGR0;
    value[6] = REG_CPM_LPCDR;
    value[7] = REG_LCD_CFG;
    value[8] = REG_LCD_CTRL;
    value[9] = REG_LCD_STATE;
    value[10] = REG_SLCD_CFG;
    value[11] = REG_SLCD_CTRL;
    value[12] = REG_SLCD_STATE;
    value[13] = REG_GPIO_PXPIN(2);
    value[14] = REG_GPIO_PXDAT(2);
    value[15] = REG_GPIO_PXFUN(2);
    value[16] = REG_GPIO_PXSEL(2);
    value[17] = REG_GPIO_PXDIR(2);
    value[18] = REG_GPIO_PXPIN(4);
    value[19] = REG_GPIO_PXDAT(4);
    value[20] = REG_GPIO_PXFUN(4);
    value[21] = REG_GPIO_PXSEL(4);
    value[22] = REG_GPIO_PXDIR(4);
    value[23] = REG_GPIO_PXPIN(5);
    value[24] = REG_GPIO_PXDAT(5);
    value[25] = REG_GPIO_PXFUN(5);
    value[26] = REG_GPIO_PXSEL(5);
    value[27] = REG_GPIO_PXDIR(5);
    value[28] = REG_TCU_TER;
    value[29] = REG_TCU_TSR;
    value[30] = ((uint32_t)REG_TCU_TCSR(1) << 16) | REG_TCU_TCNT(1);
    value[31] = ((uint32_t)REG_TCU_TDHR(1) << 16) | REG_TCU_TDFR(1);
    fiiox5_backlight_diag_state(&value[32]);
    restore_irq(flags);

    x5_diag_put_u32(&out, X5_DIAG_MAGIC);
    x5_diag_put_u16(&out, X5_DIAG_VERSION);
    x5_diag_put_u16(&out, SNAPSHOT_SIZE);
    x5_diag_put_u32(&out, current_tick);
    for (i = 0; i < VALUE_COUNT; ++i)
        x5_diag_put_u32(&out, value[i]);

    return SNAPSHOT_SIZE;
}
#else
#define x5_finish_recovery_request() do { } while (0)
#endif

#ifdef FIIO_X5_USB_TRACE
#define X5_USB_TRACE_WORDS ((volatile uint32_t *)0xa3f00000)
#define X5_USB_TRACE_LIMIT 120
#ifdef FIIO_X5_USB_TRACE_RETURN
#define X5_USB_TRACE_RETURN_EVENTS 112
#endif

static void x5_usb_trace(uint32_t event, uint32_t a, uint32_t b, uint32_t c)
{
    volatile uint32_t *trace = X5_USB_TRACE_WORDS;
    uint32_t index = trace[1];

    if (index >= X5_USB_TRACE_LIMIT)
        return;
    trace[2 + index * 4] = event;
    trace[3 + index * 4] = a;
    trace[4 + index * 4] = b;
    trace[5 + index * 4] = c;
    asm volatile("sync" ::: "memory");
    trace[1] = index + 1;
#ifdef FIIO_X5_USB_TRACE_RETURN
    if (index + 1 >= X5_USB_TRACE_RETURN_EVENTS) {
        asm volatile("sync" ::: "memory");
        ((void (*)(void))0x82000000)();
    }
#endif
}
#elif defined(FIIO_X5_USB_LOG)
/* The first events after USB DAC mode was entered. It is kept when the mode
 * changes, so that a host without a debug channel can be examined: read it with
 * the Dev command usb-log. */
#define X5_USB_LOG_TIMER 3 /* the one of udelay(): 16 bits, in us */
static uint32_t x5_usb_log[FIIOX5_USB_LOG_EVENTS][FIIOX5_USB_LOG_WORDS];
static volatile unsigned int x5_usb_log_count;
static volatile bool x5_usb_log_on;
static volatile uint32_t x5_usb_resets, x5_usb_setups;
static int x5_usb_speed;
static unsigned int x5_usb_quiet_resets; /* at high speed, since a request */
static struct timeout x5_usb_fallback_timeout;

/* A working host sends its first request after one or two resets. */
#define X5_USB_QUIET_RESETS 4

static void x5_usb_trace(uint32_t event, uint32_t a, uint32_t b, uint32_t c)
{
    if (!x5_usb_log_on)
        return;
    if ((event >> 28) == 6)
    {
        ++x5_usb_resets;
        if (a & USB_POWER_HSMODE)
            ++x5_usb_quiet_resets;
    }
    else if ((event >> 28) == 3)
    {
        ++x5_usb_setups;
        x5_usb_quiet_resets = 0;
    }

    int flags = disable_irq_save();
    unsigned int index = x5_usb_log_count;
    if (index < FIIOX5_USB_LOG_EVENTS)
    {
        uint32_t *entry = x5_usb_log[index];

        entry[0] = (current_tick << 16) |
                   REG_TCU_TCNT(X5_USB_LOG_TIMER);
        entry[1] = event;
        entry[2] = a;
        entry[3] = b;
        entry[4] = c;
        x5_usb_log_count = index + 1;
    }
    restore_irq(flags);
}

unsigned int fiiox5_usb_log_get(unsigned int index, uint32_t *entry)
{
    if (index < x5_usb_log_count)
        memcpy(entry, x5_usb_log[index], sizeof(x5_usb_log[index]));
    return x5_usb_log_count;
}

void fiiox5_usb_link_state(uint32_t *resets, uint32_t *setups)
{
    *resets = x5_usb_resets;
    *setups = x5_usb_setups;
}

/* FIIOX5_USB_SPEED_*, for hosts and cables that fail at high speed. Applies
 * when USB DAC mode is entered the next time; the other modes always offer high
 * speed. */
void fiiox5_set_usb_speed(int speed)
{
    x5_usb_speed = speed;
}

/* Runs in the tick interrupt: disconnect, then come back at full speed. */
static int x5_usb_fallback(struct timeout *tmo)
{
    if (tmo->data == 0)
    {
        x5_usb_trace(0x70000000, REG_USB_POWER, x5_usb_resets, 0);
        REG_USB_POWER &= ~(USB_POWER_SOFTCONN | USB_POWER_HSENAB);
        tmo->data = 1;
        return HZ/4; /* time for the host to notice */
    }
    REG_USB_POWER |= USB_POWER_SOFTCONN;
    return 0;
}

/* The host resets the bus again and again but none of its requests arrives:
 * the link does not work at high speed. */
static void x5_usb_check_link(void)
{
    if (x5_usb_log_on && x5_usb_speed == FIIOX5_USB_SPEED_AUTO &&
        x5_usb_quiet_resets >= X5_USB_QUIET_RESETS)
    {
        x5_usb_quiet_resets = 0;
        timeout_register(&x5_usb_fallback_timeout, x5_usb_fallback, 1, 0);
    }
}
#else
#define x5_usb_trace(event, a, b, c) do { } while (0)
#endif

static struct usb_endpoint endpoints[] =
{
    EP_INIT(ep_control,   USB_FIFO_EP(0),  64, NULL),
    EP_INIT(ep_control,   USB_FIFO_EP(0),  64, NULL),
    EP_INIT(ep_bulk,      USB_FIFO_EP(1), 512, NULL),
    EP_INIT(ep_bulk,      USB_FIFO_EP(1), 512, NULL),
    EP_INIT(ep_interrupt, USB_FIFO_EP(2), 512, NULL),
    EP_INIT(ep_interrupt, USB_FIFO_EP(2), 512, NULL),
};

#if defined(FIIO_X5_USB_STATE_TRACE) || defined(FIIO_X5_USB_MODE_SELECTOR)
static volatile uint32_t x5_out_rearm_count;
static volatile uint32_t x5_out_handler_count;
static volatile uint32_t x5_out_irq_count;
static volatile uint32_t x5_out_complete_count;
static volatile uint32_t x5_out_last_size;
static volatile uint32_t x5_out_requested_mps;

void fiiox5_usb_out_state(uint32_t *state)
{
    int flags = disable_irq_save();
    unsigned int saved_index = REG_USB_INDEX;
    struct usb_endpoint *ep = &endpoints[3];

    REG_USB_INDEX = 1;
    state[0] = x5_out_rearm_count;
    state[1] = x5_out_handler_count;
    state[2] = x5_out_irq_count;
    state[3] = x5_out_complete_count;
    state[4] = x5_out_last_size;
    state[5] = (ep->type << 16) | ep->fifo_size;
    state[6] = ep->busy;
    state[7] = ep->length;
    state[8] = ep->received;
    state[9] = REG_USB_OUTCSR;
    state[10] = REG_USB_OUTCOUNT;
    state[11] = (x5_out_requested_mps << 16) | REG_USB_OUTMAXP;
    state[12] = REG_USB_INTROUTE;
    state[13] = REG_USB_INTROUT;
    state[14] = REG_USB_POWER;
    REG_USB_INDEX = saved_index;
    restore_irq(flags);
}
#endif

struct usb_drv_ep_spec usb_drv_ep_specs[USB_NUM_ENDPOINTS] = {
    {.type = {USB_ENDPOINT_XFER_CONTROL, USB_ENDPOINT_XFER_CONTROL}},
#ifdef USB_HAS_ISOCHRONOUS
    {.type = {USB_ENDPOINT_TYPE_ANY, USB_ENDPOINT_TYPE_ANY}},
    {.type = {USB_ENDPOINT_TYPE_ANY, USB_ENDPOINT_TYPE_ANY}},
#else
    {.type = {USB_ENDPOINT_XFER_BULK, USB_ENDPOINT_XFER_BULK}},
    {.type = {USB_ENDPOINT_XFER_INT, USB_ENDPOINT_XFER_INT}},
#endif
};
uint8_t usb_drv_ep_specs_flags = 0;

static inline void select_endpoint(int ep)
{
    REG_USB_INDEX = ep;
}

static inline void ep0_csr_command(unsigned short command)
{
    /* CSR0 mixes live status with write-one command bits. Preserve the live
     * value exactly as the proven polling hwstub does. */
    REG_USB_CSR0 |= command;
}

static void readFIFO(struct usb_endpoint *ep, unsigned int size)
{
    logf("%s(EP%d, %d)", __func__, EP_NUMBER2(ep), size);

    register unsigned char *ptr = (unsigned char*)EP_PTR(ep);
    register unsigned int *ptr32 = (unsigned int*)ptr;
    register unsigned int s = size >> 2;
    register unsigned int x;

    if(size > 0) {
        if (((unsigned int)ptr & 3) == 0) {
            while(s--) {
                *ptr32++ = REG32(ep->fifo_addr);
            }
            ptr = (unsigned char*)ptr32;
        } else {
            while(s--) {
                x = REG32(ep->fifo_addr);
                *ptr++ = x & 0xFF; x >>= 8;
                *ptr++ = x & 0xFF; x >>= 8;
                *ptr++ = x & 0xFF; x >>= 8;
                *ptr++ = x;
            }
        }
        s = size & 3;
        while(s--) {
            *ptr++ = REG8(ep->fifo_addr);
        }
    }
}

static void writeFIFO(struct usb_endpoint *ep, size_t size)
{
    logf("%s(EP%d, %d)", __func__, EP_NUMBER2(ep), size);

    register unsigned int *d32 = (unsigned int *)EP_PTR(ep);
    register unsigned char *d8 = (unsigned char *)d32;
    register size_t s = size >> 2;
    register unsigned int x;

    if (size > 0) {
        if (((unsigned int)d8 & 3) == 0) {
            while (s--) {
                REG32(ep->fifo_addr) = *d32++;
            }
            d8 = (unsigned char *)d32;
        } else {
            while (s--) {
                x = (unsigned int)(*d8++) & 0xff;
                x |= ((unsigned int)(*d8++) & 0xff) << 8;
                x |= ((unsigned int)(*d8++) & 0xff) << 16;
                x |= ((unsigned int)(*d8++) & 0xff) << 24;
                REG32(ep->fifo_addr) = x;
            }
        }
	s = size & 3;
        while (s--) {
            REG8(ep->fifo_addr) = *d8++;
        }
    }
}

static void flushFIFO(struct usb_endpoint *ep)
{
    logf("%s(%d)", __func__, EP_NUMBER(ep));

    switch (ep->type) {
    case ep_control:
        break;
    case ep_bulk:
    case ep_interrupt:
    case ep_isochronous:
        if (EP_IS_IN(ep)) {
            REG_USB_INCSR |= (USB_INCSR_FF | USB_INCSR_CDT);
        } else {
            REG_USB_OUTCSR |= (USB_OUTCSR_FF | USB_OUTCSR_CDT);
        }
        break;
    }
}

static inline void ep_transfer_completed(struct usb_endpoint* ep)
{
    ep->sent   = 0;
    ep->length = 0;
    ep->buf    = NULL;
    ep->busy   = false;
    if (ep->wait) {
        semaphore_release(&ep->complete);
    }
}

static void ep_transfer_complete_and_notify(struct usb_endpoint *ep,
                                            int endpoint, int dir,
                                            int status, int length)
{
    bool notify = !ep->wait;

    ep->rc = status;
    ep_transfer_completed(ep);

    /* Fast class callbacks may immediately queue the next transfer. */
    if (notify)
        usb_core_transfer_complete(endpoint, dir, status, length);
}

static void EP0_send(void)
{
    struct usb_endpoint* ep = &endpoints[0];
    unsigned int length;
    unsigned short csr0;

    select_endpoint(0);
    csr0 = REG_USB_CSR0;
    (void)csr0;
    x5_usb_trace(0x40000000 | csr0, ep->sent, ep->length, REG_USB_FADDR);

    logf("%s(): 0x%x %d %d", __func__, csr0, ep->sent, ep->length);

    if (ep->sent == 0) {
        length = MIN(ep->length, ep->fifo_size);
        if (ep0_ack_pending) {
            ep0_csr_command(USB_CSR0_SVDOUTPKTRDY);
            ep0_ack_pending = false;
        }
    } else {
        length = MIN(EP_BUF_LEFT(ep), ep->fifo_size);
    }

    writeFIFO(ep, length);
    ep->sent += length;

    if (ep->sent >= ep->length) {
        bool notify = !ep->wait;
        unsigned int sent = ep->sent;

        ep0_hw_status = EP0_HW_STATUS_OUT_ACTIVE;
        ep0_csr_command(USB_CSR0_INPKTRDY | USB_CSR0_DATAEND);
        ep->rc = 0;
        ep_transfer_completed(ep);
        if (notify)
            usb_core_transfer_complete(EP_CONTROL, USB_DIR_IN, 0, sent);
    } else {
        ep0_csr_command(USB_CSR0_INPKTRDY);
    }
}

static bool ep0_finish_status_in(void)
{
    if (!ep0_status_in_pending || ep0_hw_status != EP0_HW_STATUS_IN_DONE)
        return false;

    /* The shared core arms status before supplying SET_ADDRESS. Do not expose
     * a completed status stage until FADDR can be updated atomically with it. */
    if (ep0_set_address_request && ep0_pending_address < 0)
        return false;

    if (ep0_pending_address >= 0) {
        x5_usb_trace(0x51000000 | ep0_pending_address, REG_USB_CSR0,
                     REG_USB_FADDR, 0);
        REG_USB_FADDR = ep0_pending_address;
        ep0_pending_address = -1;
    }

    ep0_set_address_request = false;
    ep0_status_in_pending = false;
    ep0_hw_status = EP0_HW_STATUS_NONE;
    return true;
}

static bool ep0_finish_status_out(void)
{
    if (!ep0_status_out_pending || ep0_hw_status != EP0_HW_STATUS_OUT_DONE)
        return false;

    ep0_status_out_pending = false;
    ep0_hw_status = EP0_HW_STATUS_NONE;
    return true;
}

static void ep0_latch_hw_status(unsigned short csr0)
{
    if (csr0 & USB_CSR0_DATAEND)
        return;

    if (ep0_hw_status == EP0_HW_STATUS_IN_ACTIVE)
        ep0_hw_status = EP0_HW_STATUS_IN_DONE;
    else if (ep0_hw_status == EP0_HW_STATUS_OUT_ACTIVE)
        ep0_hw_status = EP0_HW_STATUS_OUT_DONE;
}

static void EP0_handler(void)
{
    unsigned short csr0;
    struct usb_endpoint *ep_send = &endpoints[0];
    struct usb_endpoint *ep_recv = &endpoints[1];

    /* Read CSR0 */
    select_endpoint(0);
    csr0 = REG_USB_CSR0;

    logf("%s(): 0x%x %d", __func__, csr0, ep_send->busy);
    x5_usb_trace(0x20000000 | csr0, ep0_pending_address,
                 ep_send->busy | (ep_send->sent << 8), ep_send->length);

    /* DATAEND remains set until the hardware has finished the status stage.
     * Treating a clear OUTPKTRDY as completion fires during ordinary control
     * IN data transfers and loses coalesced status-plus-SETUP interrupts. */
    if (csr0 & USB_CSR0_DATAEND)
        return;
    ep0_latch_hw_status(csr0);

    /* Check for SentStall:
        This bit is set when a STALL handshake is transmitted. The CPU should clear this bit.
     */
    if (csr0 & USB_CSR0_SENTSTALL) {
        REG_USB_CSR0 = csr0 & ~USB_CSR0_SENTSTALL;
        ep0_ack_pending = false;
        ep0_status_in_pending = false;
        ep0_status_out_pending = false;
        ep0_hw_status = EP0_HW_STATUS_NONE;
        ep0_set_address_request = false;
        ep0_pending_address = -1;
        return;
    }

    /* Check for SetupEnd:
        This bit will be set when a control transaction ends before the DataEnd bit has been set.
        An interrupt will be generated and the FIFO flushed at this time.
        The bit is cleared by the CPU writing a 1 to the ServicedSetupEnd bit.
     */
    if (csr0 & USB_CSR0_SETUPEND) {
        ep0_csr_command(USB_CSR0_SVDSETUPEND);
        csr0 = REG_USB_CSR0;
        ep0_data_supplied = false;
        ep0_data_requested = false;
        ep0_ack_pending = false;
        ep0_status_in_pending = false;
        ep0_status_out_pending = false;
        ep0_hw_status = EP0_HW_STATUS_NONE;
        ep0_set_address_request = false;
        ep0_pending_address = -1;
        if (ep_send->busy)
            ep_transfer_completed(ep_send);
        if (ep_recv->busy)
            ep_transfer_completed(ep_recv);
        /* Neither the data nor the status stage will complete any more. */
        usb_core_setup_aborted();
    }

    /* Complete the old status before consuming a next SETUP that may have
     * arrived in the same interrupt. */
    if (ep0_finish_status_in()) {
        x5_usb_trace(0x52000080, csr0, REG_USB_FADDR, 0);
        usb_core_transfer_complete(EP_CONTROL, USB_DIR_IN, 0, 0);
        x5_finish_recovery_request();
    } else if (ep0_finish_status_out()) {
        x5_usb_trace(0x52000000, csr0, REG_USB_FADDR, 0);
        usb_core_transfer_complete(EP_CONTROL, USB_DIR_OUT, 0, 0);
    }

    /* Call relevant routines for endpoint 0 state */
    if (csr0 & USB_CSR0_OUTPKTRDY) { /* There is a packet in the fifo */
        if (ep_send->busy) {
            if (!ep_send->wait) {
                usb_core_transfer_complete(EP_CONTROL, USB_DIR_IN, -1, 0);
            }
            ep_transfer_completed(ep_send);
        }
        if (ep_recv->busy && ep_recv->buf && ep_recv->length) {
            unsigned int size = REG_USB_COUNT0;
            readFIFO(ep_recv, size);
            ep_recv->received += size;
            if (size < ep_recv->fifo_size || ep_recv->received >= ep_recv->length) {
                unsigned int received = ep_recv->received;

                /* Leave the final OUT packet pending. Status-IN must combine
                 * SVDOUTPKTRDY with DATAEND when the core accepts the data. */
                ep0_ack_pending = true;
                ep_transfer_completed(ep_recv);
                usb_core_transfer_complete(EP_CONTROL, USB_DIR_OUT, 0, received);
            } else {
                REG_USB_CSR0 = USB_CSR0_SVDOUTPKTRDY;
            }
        } else if (!ep0_data_supplied) {
            ep_recv->buf = ep0_rx.buf;
            readFIFO(ep_recv, REG_USB_COUNT0);
            ep0_set_address_request =
                ep0_rx.request.bRequestType ==
                    (USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE) &&
                ep0_rx.request.bRequest == USB_REQ_SET_ADDRESS;
            ep0_ack_pending = true;
            ep0_hw_status = EP0_HW_STATUS_NONE;
            if (!ep0_rx.request.wLength) {
                ep0_data_requested = false;
                ep0_data_supplied = false;
                /* The working v27 driver completed a no-data SET_ADDRESS
                 * SETUP before entering the shared core. Keep that ordering:
                 * the core can cancel stale endpoint work without delaying
                 * the hardware status handshake. */
                if (ep0_set_address_request) {
                    ep0_ack_pending = false;
                    ep0_hw_status = EP0_HW_STATUS_IN_ACTIVE;
                    ep0_csr_command(USB_CSR0_SVDOUTPKTRDY |
                                    USB_CSR0_DATAEND);
                    x5_usb_trace(0x56000080, REG_USB_CSR0,
                                 REG_USB_FADDR, ep0_hw_status);
                }
            } else if (ep0_rx.request.bRequestType & USB_DIR_IN) {
                ep0_data_requested = true;
            } else {
        	ep0_data_supplied = true;
	    }
            x5_usb_trace(0x30000000 | ep0_rx.request.bRequest,
                         ep0_rx.request.bRequestType |
                             (REG_USB_POWER << 8) | (REG_USB_FADDR << 16),
                         ep0_rx.request.wValue | (ep0_rx.request.wIndex << 16),
                         ep0_rx.request.wLength);
            /* The core may synchronously arm an OUT data receive. Retire the
             * temporary SETUP receive first so it cannot erase that re-arm. */
            ep_transfer_completed(ep_recv);
            usb_core_setup_received(&ep0_rx.request);
        }
    }
    else if (ep_send->busy) {
        EP0_send();
    }
}

/* Does new work */
static void EPIN_send(unsigned int endpoint)
{
    struct usb_endpoint* ep = &endpoints[endpoint*2];
    unsigned int length, csr;

    select_endpoint(endpoint);
    csr = REG_USB_INCSR;
    logf("%s(%d): 0x%x", __func__, endpoint, csr);

    if (!ep->busy) {
        logf("Entered EPIN handler without work!");
        return;
    }

    if (csr & USB_INCSR_INPKTRDY) {
        logf("PKTRDY %d", endpoint);
        return;
    }

    if (csr & USB_INCSR_SENTSTALL) {
        logf("TX SENTSTALL %d", endpoint);
        REG_USB_INCSR = csr & ~USB_INCSR_SENTSTALL;
        return;
    }

    if (csr & USB_INCSR_FFNOTEMPT) {
        logf("FIFO is not empty! 0x%x", csr);
        return;
    }

#ifdef USE_USB_DMA
    if(ep->use_dma >= 0) {
	logf("DMA busy(%x %x %x)", REG_USB_ADDR(USB_INTR_DMA_BULKIN), REG_USB_COUNT(USB_INTR_DMA_BULKIN),REG_USB_CNTL(USB_INTR_DMA_BULKIN));

        return;
    }
#endif

    logf("EP%d: %d -> %d", endpoint, ep->sent, ep->length);

#ifdef USE_USB_DMA
    /* Can we use DMA? */
#ifdef FIIO_X5_USB_MODE_SELECTOR
    /* The JZ4760 USB DMA path shifts aligned bulk-IN payloads by four bytes
     * and cannot retire a short CBW from a 512-byte mode-1 receive. Keep the
     * selector's bulk transport on the proven FIFO path; isochronous DAC
     * traffic remains unchanged. */
    if (ep->type == ep_bulk)
        ep->use_dma = -1;
    else
#endif
    if (ep->type == ep_bulk && ep->length && (!(((unsigned long)ep->buf + ep->sent) % 4)) && !button_hold()) {
        if (ep->length >= ep->fifo_size)
            ep->use_dma = 1;
        else
            ep->use_dma = 0;
    } else {
        ep->use_dma = -1;
    }

    if (ep->use_dma >= 0) {
        commit_discard_dcache_range((void*)ep->buf + ep->sent, ep->length - ep->sent);
        /* Set up DMA */
        uint16_t dmacr = USB_CNTL_BURST_16 | USB_CNTL_EP(EP_NUMBER2(ep)) | USB_CNTL_ENA | USB_CNTL_INTR_EN | USB_CNTL_DIR_IN ;
        if (ep->use_dma > 0)
            dmacr |= USB_CNTL_MODE_1;

        REG_USB_ADDR(USB_INTR_DMA_BULKIN) = PHYSADDR((unsigned long)ep->buf + ep->sent);
        REG_USB_COUNT(USB_INTR_DMA_BULKIN) = ep->length - ep->sent;
        REG_USB_CNTL(USB_INTR_DMA_BULKIN) = dmacr;

	uint16_t csr = REG_USB_INCSR;
	if (ep->use_dma == 0) {
            csr &= ~((USB_INCSRH_AUTOSET | USB_INCSRH_DMAREQENAB) << 8);
            REG_USB_INCSR = csr | TXCSR_WZC_BITS;
            csr &= ~((USB_INCSRH_DMAREQMODE) << 8);
            csr |= ((USB_INCSRH_DMAREQENAB | USB_INCSRH_MODE) << 8);
        } else {
            csr |= ((USB_INCSRH_DMAREQENAB | USB_INCSRH_MODE | USB_INCSRH_DMAREQMODE) << 8);
            csr |= ((USB_INCSRH_AUTOSET) << 8);
        }
        csr &= ~USB_INCSR_UNDERRUN;

        logf("DMA setup(%d: %x %x %x %x - %d)", EP_NUMBER2(ep), (unsigned int)PHYSADDR((unsigned long)ep->buf), ep->length, dmacr, csr, ep->use_dma);

        REG_USB_INCSR = csr;

        return;
    }
#endif

    /* Non-DMA code */
    if (ep->sent == 0)
        length = MIN(ep->length, ep->fifo_size);
    else
        length = MIN(EP_BUF_LEFT(ep), ep->fifo_size);

    writeFIFO(ep, length);
    ep->sent += length;
    csr &= ~USB_INCSR_UNDERRUN;
    csr |= USB_INCSR_INPKTRDY;
    logf("Non-DMA TX %x", csr);
    REG_USB_INCSR = csr;
}

static void EPIN_complete(unsigned int endpoint)
{
    struct usb_endpoint* ep = &endpoints[endpoint*2];
    uint16_t csr;

    select_endpoint(endpoint);
    csr = REG_USB_INCSR;
    logf("%s(%d): 0x%x", __func__, endpoint, csr);

    if (csr & USB_INCSR_SENTSTALL) {
        logf("TX SENTSTALL %d", endpoint);
        REG_USB_INCSR = csr & ~USB_INCSR_SENTSTALL; // XXX TXCSR_P_WZC_BITS
        return;
    }

    if (csr & USB_INCSR_UNDERRUN) {
        csr |= TXCSR_WZC_BITS;
        csr &= ~(USB_INCSR_UNDERRUN | USB_INCSR_INPKTRDY);
        REG_USB_INCSR = csr;
        logf("underrun! %x", csr);
    }

    if (!ep->busy) {
        logf("Entered EPIN_complete without work!");
        return;
    }

    if (ep->use_dma >= 0) {
        logf("DMA status (%x %x %x)", REG_USB_ADDR(USB_INTR_DMA_BULKIN), REG_USB_COUNT(USB_INTR_DMA_BULKIN),REG_USB_CNTL(USB_INTR_DMA_BULKIN));
        return;
    }

    /* If we get here, the operation is completed, and we need to clean up */

    /* Make sure DMA engine is idle */
    if (csr & (USB_INCSRH_DMAREQENAB << 8)) {
        csr |= TXCSR_WZC_BITS;
        csr &= ~(USB_INCSR_UNDERRUN | USB_INCSR_INPKTRDY |
                 ((USB_INCSRH_DMAREQENAB | USB_INCSRH_AUTOSET) << 8));
        REG_USB_INCSR = csr;
        csr = REG_USB_INCSR;
        logf("DMA cleanup %x", csr);
    }

    // XXX send a zero-length packet if necessary.
    // if tx complete, and ep->length > 0 and ep->length % fifo == 0,
    // REG_USB_INCSR = MODE | PKTRDY;
    // Not needed for mass storage as it counts packets but
    // if we ever enable other protocls...

    logf("EP%d: %d -> %d", endpoint, ep->sent, ep->length);

    if (ep->sent >= ep->length) {
        int sent = ep->sent;
        ep_transfer_complete_and_notify(ep, endpoint, USB_DIR_IN, 0, sent);
        logf("send complete");
    } else {
        EPIN_send(endpoint);
    }
}

static void EPOUT_handler(unsigned int endpoint)
{
    struct usb_endpoint* ep = &endpoints[endpoint*2+1];
    unsigned int size, csr;

#if defined(FIIO_X5_USB_STATE_TRACE) || defined(FIIO_X5_USB_MODE_SELECTOR)
    if (endpoint == 1)
        x5_out_handler_count++;
#endif

    if(!ep->busy) {
        logf("Entered EPOUT handler without work!");
        return;
    }

    select_endpoint(endpoint);
    while ((csr = REG_USB_OUTCSR) & (USB_OUTCSR_SENTSTALL|USB_OUTCSR_OUTPKTRDY)) {
        logf("%s(%d): 0x%x", __func__, endpoint, csr);
        if (csr & USB_OUTCSR_SENTSTALL) {
            logf("stall sent, flushing fifo..");
            flushFIFO(ep);
            REG_USB_OUTCSR = csr & ~USB_OUTCSR_SENTSTALL;
            return;
        }

#ifdef USE_USB_DMA
        if (ep->use_dma >= 0) {
            logf("DMA busy(%x %x %x)", REG_USB_ADDR(USB_INTR_DMA_BULKOUT), REG_USB_COUNT(USB_INTR_DMA_BULKOUT),REG_USB_CNTL(USB_INTR_DMA_BULKOUT));
            return;
        }

        /* Can we use DMA? */
#ifdef FIIO_X5_USB_MODE_SELECTOR
        if (ep->type == ep_bulk)
            ep->use_dma = -1;
        else
#endif
        if (ep->type == ep_bulk && ep->length && (!(((unsigned long)ep->buf + ep->received) % 4)) && !button_hold()) {
            if (ep->length >= ep->fifo_size && short_not_ok)
                ep->use_dma = 1;
            else
                ep->use_dma = 0;
        } else {
            ep->use_dma = -1;
        }
        logf("RX DMA? %d", ep->use_dma);

        /* Set up RX side for DMA */
        if (ep->use_dma == 1) {
            csr |= (USB_OUTCSRH_AUTOCLR) << 8;
            REG_USB_OUTCSR = csr;
            csr |= USB_OUTCSRH_DMAREQENAB << 8;
            REG_USB_OUTCSR = csr;

            csr |= (USB_OUTCSRH_DMAREQMODE << 8); // XXX
//            /* Work around HW quirk; write and clear DMAMODE */
//            REG_USB_OUTCSR = csr | (USB_OUTCSRH_DMAREQMODE << 8);

        } else if (ep->use_dma == 0) {
            if (ep_doublebuf(ep))  // XXX or isoc..
                csr |= ((USB_OUTCSRH_AUTOCLR) << 8);
            csr |= USB_OUTCSRH_DMAREQENAB << 8;
        }
        /* Set up DMA engine */
        if (ep->use_dma >= 0) {
            REG_USB_OUTCSR = csr;
            logf("DMA RX %d csr %x", ep->use_dma, csr);
            discard_dcache_range((void*)ep->buf + ep->received, ep->length - ep->received);

            /* Program actual DMA channel */
            uint16_t dmacr = USB_CNTL_BURST_16 | USB_CNTL_EP(EP_NUMBER2(ep)) | USB_CNTL_ENA | USB_CNTL_INTR_EN;
            if (ep->use_dma > 0)
                dmacr |= USB_CNTL_MODE_1;

            REG_USB_ADDR(USB_INTR_DMA_BULKOUT) = PHYSADDR((unsigned long)ep->buf + ep->received);
            REG_USB_COUNT(USB_INTR_DMA_BULKOUT) = ep->length - ep->received;
            REG_USB_CNTL(USB_INTR_DMA_BULKOUT) = dmacr;
            logf("DMA RX start %x %d %x", (unsigned int)ep->buf + ep->received,
                 (ep->length - ep->received), dmacr);

            return; /* ie wait for DMA to complete */
        }
#endif

        /* There is a packet in the fifo, copy it out via PIO */
        if (csr & USB_OUTCSR_OUTPKTRDY) {
            size = REG_USB_OUTCOUNT;

#if defined(FIIO_X5_USB_STATE_TRACE) || defined(FIIO_X5_USB_MODE_SELECTOR)
            if (endpoint == 1)
                x5_out_last_size = size;
#endif

            readFIFO(ep, size);
            ep->received += size;

            /*if(csr & USB_OUTCSR_FFFULL)
                csr &= ~USB_OUTCSR_FFFULL;*/

            REG_USB_OUTCSR = csr & ~USB_OUTCSR_OUTPKTRDY;

            logf("received: %d max length: %d", ep->received, ep->length);

            if (ep->type == ep_isochronous ||
                size < ep->fifo_size || ep->received >= ep->length) {
                int received = ep->received;
#if defined(FIIO_X5_USB_STATE_TRACE) || defined(FIIO_X5_USB_MODE_SELECTOR)
                if (endpoint == 1)
                    x5_out_complete_count++;
#endif
                ep_transfer_complete_and_notify(ep, endpoint, USB_DIR_OUT,
                                                0, received);
                logf("receive transfer_complete");
            }
        }
    }
}

static void EPOUT_ready(unsigned int endpoint)
{
    logf("%s(%d)", __func__, endpoint);

#if defined(FIIO_X5_USB_STATE_TRACE) || defined(FIIO_X5_USB_MODE_SELECTOR)
    if (endpoint == 1)
        x5_out_irq_count++;
#endif

#ifdef USE_USB_DMA
    struct usb_endpoint* ep = &endpoints[endpoint*2+1];
    unsigned int csr;

    select_endpoint(endpoint);
    csr = REG_USB_OUTCSR;

    if (!ep->busy) {
        logf("Entered EPOUT handler without work!");
        return;
    }

    // check for stall
    // check for overrun
    // check for incomprx

    /* If DMA engine is enabled, handle and clean up */
    if (ep->use_dma >= 0 && csr & (USB_OUTCSRH_DMAREQENAB << 8)) {
        int size = VIRTADDR(REG_USB_ADDR(USB_INTR_DMA_BULKOUT)) - ((unsigned int)ep->buf + ep->received);

        csr &= ~((USB_OUTCSRH_AUTOCLR | USB_OUTCSRH_DMAREQENAB | USB_OUTCSRH_DMAREQMODE) << 8);
        REG_USB_OUTCSR = csr | RXCSR_WZC_BITS;
        logf("EPOUT DMA RX %x %d @%d/%d", csr, size, ep->received, ep->length);
        ep->received += size;

        /* Autoclear doesn't clear OutPktRdy for short packets.. */
        if ((ep->use_dma == 0 && !ep_doublebuf(ep)) || size % ep->fifo_size) {
            csr &= ~USB_OUTCSR_OUTPKTRDY;
            REG_USB_OUTCSR = csr;
            logf("Cleanup after short RX %x", csr);
        }
        // XXX what about 0-length transfers?

        /* If we're incomplete, wait for the next one.. */
        if (ep->received < ep->length && size == ep->fifo_size) {
            csr = REG_USB_OUTCSR;
            if (csr & USB_OUTCSR_OUTPKTRDY && ep_doublebuf(ep))
               goto exit;
            return;
        }

        /* It we're done, clean up */
        if (size < ep->fifo_size || ep->received >= ep->length) {
            int received = ep->received;
            ep->use_dma = -1;
            ep_transfer_complete_and_notify(ep, endpoint, USB_DIR_OUT,
                                            0, received);
            logf("DMA RX transfer_complete");
            return;
        }
    }

exit:
#endif
    EPOUT_handler(endpoint);
}

#ifdef USE_USB_DMA
static void EPDMA_handler(int number)
{
    int endpoint = -1;
    int size = 0;
    struct usb_endpoint* ep = NULL;

    endpoint = (REG_USB_CNTL(number) >> 4) & 0xF;
    ep = &endpoints[endpoint*2];
    if (!(REG_USB_CNTL(number) & USB_CNTL_DIR_IN))
        ep++;  /* RX endpoint is +1 in the array */
    size = VIRTADDR(REG_USB_ADDR(number)) - ((unsigned int)ep->buf + ep->sent);

    if (number == USB_INTR_DMA_BULKIN) {
        if ((ep->use_dma == 0) || (size % ep->fifo_size)) {
            /* DMA is completed, but the final (short) packet needs to
               be manually initiated! */
            uint16_t incsr;
            select_endpoint(endpoint);
            incsr = REG_USB_INCSR;

            if (ep->use_dma == 1) {
                /* Switch to Mode 0 DMA */
                incsr &= ~((USB_INCSRH_AUTOSET | USB_INCSRH_DMAREQENAB) << 8);
                REG_USB_INCSR = incsr;
                incsr &= ~((USB_INCSRH_DMAREQMODE) << 8);
                incsr |= ((USB_INCSRH_DMAREQENAB) << 8);
            }
            incsr |= USB_INCSR_INPKTRDY;
            logf("DMA dangling %x", incsr);
            REG_USB_INCSR = incsr;
        }
        logf("DMA TX%d %d @%d/%d", number, size, ep->sent, ep->length);
        ep->sent += size;
        ep->use_dma = -1; /* DMA is complete, mark channel as idle */

        EPIN_complete(endpoint);
    } else if (number == USB_INTR_DMA_BULKOUT) {
        /* RX DMA completed */
        logf("DMA RX%d %d @%d/%d", number, size, ep->received, ep->length);
        EPOUT_ready(endpoint);
    } else if (ep) {
        ep->use_dma = -1;
    }
}
#endif

static void setup_endpoint(struct usb_endpoint *ep, bool notify)
{
    int endpoint = EP_NUMBER2(ep);
    unsigned char csr, csrh;

    select_endpoint(endpoint);

    if (ep->busy) {
        if (EP_IS_IN(ep)) {
            if (ep->wait)
                semaphore_release(&ep->complete);
            else if (notify)
                usb_core_transfer_complete(endpoint, USB_DIR_IN, -1, 0);
        } else if (notify) {
             usb_core_transfer_complete(endpoint, USB_DIR_OUT, -1, 0);
        }
    }

    ep->busy = false;
    ep->wait = false;
    ep->sent = 0;
    ep->length = 0;

    if (ep->type != ep_control && ep->fifo_size == 0)
        ep->fifo_size = usb_drv_port_speed() ? 512 : 64;

    ep->config = REG_USB_CONFIGDATA;

    if(EP_IS_IN(ep)) {
        csr = (USB_INCSR_FF | USB_INCSR_CDT);
        csrh = USB_INCSRH_MODE;

        if (ep->type == ep_interrupt)
            csrh |= USB_INCSRH_FRCDATATOG;
        else if (ep->type == ep_isochronous)
            csrh |= USB_INCSRH_ISO;

        REG_USB_INMAXP   = ep->fifo_size;
        REG_USB_INCSR    = csr;
        REG_USB_INCSRH   = csrh;

	logf("IN %d (%x %x %x)", endpoint, ep->fifo_size, csr, csrh);

        if (ep->allocated)
            REG_USB_INTRINE |= USB_INTR_EP(EP_NUMBER2(ep));
    } else {
        csr = (USB_OUTCSR_FF | USB_OUTCSR_CDT);
        csrh = 0;

        if(ep->type == ep_interrupt)
            csrh |= USB_OUTCSRH_DNYT;
        else if (ep->type == ep_isochronous)
            csrh |= USB_OUTCSRH_ISO;

#ifdef FIIO_X5_USB_AUDIO_HS_MICROFRAMES
        if (ep->type == ep_isochronous)
            REG_USB_OUTMAXP = usb_drv_port_speed() ?
                USB_AUDIO_HS_MAX_PACKET_SIZE : USB_AUDIO_FS_MAX_PACKET_SIZE;
        else
#endif
            REG_USB_OUTMAXP = ep->fifo_size;
        REG_USB_OUTCSR    = csr;
        REG_USB_OUTCSRH   = csrh;

	logf("OUT %d (%x %x %x)", endpoint, ep->fifo_size, csr, csrh);

        if (ep->allocated)
            REG_USB_INTROUTE |= USB_INTR_EP(EP_NUMBER2(ep));
    }
}

static void udc_reset(void)
{
#ifdef FIIO_X5_PLL172_DIAGNOSTIC
    x5_usb_reset_generation++;
    fiiox5_pll172_diag_usb_reset();
#endif
    /* From the datasheet:

       When a reset condition is detected on the USB, the controller performs the following actions:
           * Sets FAddr to 0.
           * Sets Index to 0.
           * Flushes all endpoint FIFOs.
           * Clears all control/status registers.
           * Enables all endpoint interrupts.
           * Generates a Reset interrupt.
    */

    logf("%s()", __func__);
    x5_usb_trace(0x60000000, REG_USB_POWER, REG_USB_FADDR, 0);

    /* Queue the bus reset before cancelling stale endpoint work. The USB
     * thread must disconnect the old class configuration before it sees any
     * completion generated while the hardware endpoints are rebuilt. */
    usb_core_bus_reset();

    unsigned int i;

    REG_USB_FADDR = 0;
    ep0_pending_address = -1;
    ep0_ack_pending = false;
    ep0_status_in_pending = false;
    ep0_status_out_pending = false;
    ep0_hw_status = EP0_HW_STATUS_NONE;
    ep0_set_address_request = false;
    REG_USB_INDEX = 0;

    /* Disable interrupts */
    REG_USB_INTRINE  = 0;
    REG_USB_INTROUTE = 0;
    REG_USB_INTRUSBE = 0;

    /* Disable DMA */
    REG_USB_CNTL(USB_INTR_DMA_BULKIN) = 0;
    REG_USB_CNTL(USB_INTR_DMA_BULKOUT) = 0;

    /* Reset EP0 */
    select_endpoint(0);
    REG_USB_CSR0 = (USB_CSR0_SVDOUTPKTRDY | USB_CSR0_SVDSETUPEND | USB_CSR0_FLUSHFIFO);

    endpoints[0].config = REG_USB_CONFIGDATA;
    endpoints[1].config = REG_USB_CONFIGDATA;

    if (endpoints[0].busy) {
        if (endpoints[0].wait) {
            endpoints[0].rc = -1;
            semaphore_release(&endpoints[0].complete);
        }
    }

    endpoints[0].busy = false;
    endpoints[0].wait = false;
    endpoints[0].sent = 0;
    endpoints[0].length = 0;
    endpoints[0].allocated = true;

    endpoints[1].busy = false;
    endpoints[1].wait = false;
    endpoints[1].received = 0;
    endpoints[1].length = 0;
    endpoints[1].allocated = true;

    /* A bus reset returns the device to configuration zero. Leave every
     * non-control endpoint disabled until the next SET_CONFIGURATION instead
     * of restoring MAXP/CSR values from the previous bus generation. */
    for (i=2; i<TOTAL_EP(); i++) {
        if (endpoints[i].busy && endpoints[i].wait) {
            endpoints[i].rc = -1;
            semaphore_release(&endpoints[i].complete);
        }
        endpoints[i].busy = false;
        endpoints[i].wait = false;
        endpoints[i].buf = NULL;
        endpoints[i].sent = 0;
        endpoints[i].received = 0;
        endpoints[i].length = 0;
        endpoints[i].allocated = false;
    }

    ep0_data_supplied = false;
    ep0_data_requested = false;

    /* Enable interrupts */
    REG_USB_INTRINE  = USB_INTR_EP(0);
    REG_USB_INTROUTE = 0;
    REG_USB_INTRUSBE = USB_INTR_RESET;

}

/* Interrupt handler */
void OTG(void)
{
#ifdef HAVE_USB_HOST
    if (fiiox5_host_irq())
        return;
#endif
    /* Read interrupt registers */
    unsigned char    intrUSB = REG_USB_INTRUSB;
    unsigned short   intrIn  = REG_USB_INTRIN;
    unsigned short   intrOut = REG_USB_INTROUT;
#ifdef USE_USB_DMA
    unsigned char    intrDMA = REG_USB_INTR;
#endif

    x5_usb_trace(0x10000000 | intrUSB, intrIn, intrOut, REG_USB_FADDR);

    logf("IRQ %x %x %x %x", intrUSB, intrIn, intrOut, intrDMA);

    /* A bus reset invalidates every endpoint CSR and FIFO. Do not process
     * endpoint interrupt bits sampled in the same IRQ against stale state. */
    if (intrUSB & USB_INTR_RESET) {
        udc_reset();
#ifdef FIIO_X5_USB_LOG
        x5_usb_check_link();
#endif
        return;
    }

    /* EPIN & EPOUT are all handled in DMA */
    if (intrIn & USB_INTR_EP(0))
        EP0_handler();
    if (intrIn & USB_INTR_EP(1))
        EPIN_complete(1);
    if (intrIn & USB_INTR_EP(2))
        EPIN_complete(2);
    if (intrOut & USB_INTR_EP(1))
        EPOUT_ready(1);
    if (intrOut & USB_INTR_EP(2))
        EPOUT_ready(2);
    if (intrUSB & USB_INTR_SUSPEND)
        logf("USB suspend");
    if (intrUSB & USB_INTR_RESUME)
        logf("USB resume");
#ifdef USE_USB_DMA
    if (intrDMA & (1<<USB_INTR_DMA_BULKIN))
        EPDMA_handler(USB_INTR_DMA_BULKIN);
    if (intrDMA & (1<<USB_INTR_DMA_BULKOUT))
        EPDMA_handler(USB_INTR_DMA_BULKOUT);
#endif
}

bool usb_drv_stalled(int endpoint, bool in)
{
    endpoint &= 0x7F;

    logf("%s(%d, %s)", __func__, endpoint, in?"IN":"OUT");

    select_endpoint(endpoint);

    if (endpoint == EP_CONTROL) {
        return (REG_USB_CSR0 & USB_CSR0_SENDSTALL) != 0;
    } else {
        if (in)
            return (REG_USB_INCSR & USB_INCSR_SENDSTALL) != 0;
        else
            return (REG_USB_OUTCSR & USB_OUTCSR_SENDSTALL) != 0;
    }
}

void usb_drv_stall(int endpoint, bool stall, bool in)
{
    endpoint &= 0x7F;

    logf("%s(%d,%s,%s)", __func__, endpoint, stall?"Y":"N", in?"IN":"OUT");

    select_endpoint(endpoint);

    if(endpoint == EP_CONTROL) {
        if(stall) {
            unsigned int command = USB_CSR0_SENDSTALL;
            if (ep0_ack_pending) {
                command |= USB_CSR0_SVDOUTPKTRDY;
                ep0_ack_pending = false;
            }
            /* No data stage after this: the next packet is a SETUP. */
            ep0_data_supplied = false;
            ep0_data_requested = false;
            ep0_hw_status = EP0_HW_STATUS_NONE;
            ep0_csr_command(command);
        }
        else
            REG_USB_CSR0 &= ~USB_CSR0_SENDSTALL;
    } else {
        if(in) {
            if(stall)
                REG_USB_INCSR |= USB_INCSR_SENDSTALL;
            else
                REG_USB_INCSR = (REG_USB_INCSR & ~USB_INCSR_SENDSTALL) | USB_INCSR_CDT;
        } else {
            if(stall)
                REG_USB_OUTCSR |= USB_OUTCSR_SENDSTALL;
            else
                REG_USB_OUTCSR = (REG_USB_OUTCSR & ~USB_OUTCSR_SENDSTALL) | USB_OUTCSR_CDT;
        }
    }
}

int usb_detect(void)
{
#ifdef FIIO_X5
    /* The X5 VBUS-detect GPIO is not mapped yet. RAM-boot diagnostics are
     * launched with USB already connected, so report that known state. */
    return USB_INSERTED;
#else
    return (__gpio_get_pin(PIN_USB_DET) == 1)
        ? USB_INSERTED : USB_EXTRACTED;
#endif
}

void usb_init_device(void)
{
#ifndef FIIO_X5
    __gpio_clear_pin(PIN_USB_DRVVBUS);
    __gpio_as_output(PIN_USB_DRVVBUS);

    __gpio_as_input(PIN_USB_OTG_ID);
    __gpio_as_input(PIN_USB_DET);

    __gpio_disable_pull(PIN_USB_OTG_ID);
    __gpio_disable_pull(PIN_USB_DET);
#endif

#ifdef USB_STATUS_BY_EVENT
#ifndef FIIO_X5
    __gpio_as_irq_rise_edge(PIN_USB_DET);
    system_enable_irq(IRQ_USB_DET);
#endif
#endif

    system_enable_irq(IRQ_OTG);

    for (unsigned i=0; i<TOTAL_EP(); i++)
        semaphore_init(&endpoints[i].complete, 1, 0);
}

#ifdef USB_STATUS_BY_EVENT
#ifndef FIIO_X5
static int usb_oneshot_callback(struct timeout *tmo)
{
    (void)tmo;
    int state = usb_detect();

    /* This is called only if the state was stable for HZ/16 - check state
     * and post appropriate event. */
    usb_status_event(state);

    if (state == USB_EXTRACTED)
        __gpio_as_irq_rise_edge(PIN_USB_DET);
    else
        __gpio_as_irq_fall_edge(PIN_USB_DET);

    return 0;
}

void GPIO_USB_DET(void)
{
    static struct timeout usb_oneshot;
    timeout_register(&usb_oneshot, usb_oneshot_callback, (HZ/16), 0);
}
#endif
#endif

void usb_enable(bool on)
{
    if (on)
        usb_core_init();
    else
        usb_core_exit();
}

void usb_attach(void)
{
    usb_enable(true);
#ifdef FIIO_X5_USB_MODE_SELECTOR
    /* usb_core_init() intentionally leaves the X5 selector disconnected so
     * the mode-specific PID, class and enabled drivers can be committed
     * before the host can issue its first descriptor request. */
    REG_USB_POWER |= USB_POWER_SOFTCONN;
    (void)REG_USB_POWER;
    asm volatile("sync" ::: "memory");
    mdelay(20);
#endif
}

static bool usb_phy_off;

/* What the stock firmware does without a cable, except for the clock of the
 * controller: its registers stay readable. */
void fiiox5_usb_phy(bool on)
{
    if (on == !usb_phy_off)
        return;
    if (on)
    {
        __cpm_resume_otgphy();
        udelay(600);
        usb_phy_off = false;
    }
    else
    {
        usb_phy_off = true;
        __cpm_suspend_otgphy();
    }
}

void usb_drv_init(void)
{
    logf("%s()", __func__);
    fiiox5_usb_phy(true);

#ifdef FIIO_X5_USB_STATE_TRACE
    x5_out_rearm_count = 0;
    x5_out_handler_count = 0;
    x5_out_irq_count = 0;
    x5_out_complete_count = 0;
    x5_out_last_size = 0;
    x5_out_requested_mps = 0;
#endif

#ifdef FIIO_X5_USB_TRACE
#ifdef FIIO_X5_USB_TRACE_APPEND
    if (X5_USB_TRACE_WORDS[0] != 0x58355542) {
        X5_USB_TRACE_WORDS[0] = 0x58355542;
        X5_USB_TRACE_WORDS[1] = 0;
    }
#else
    X5_USB_TRACE_WORDS[0] = 0x58355542;
    X5_USB_TRACE_WORDS[1] = 0;
#endif
    asm volatile("sync" ::: "memory");
#endif

    /* Configure high-speed negotiation while disconnected. A later bus reset
     * preserves POWER; rewriting it from the reset ISR is too late for the
     * current negotiation and can clobber live status bits. */
#ifdef FIIO_X5_USB_LOG
    timeout_cancel(&x5_usb_fallback_timeout);
#endif
    REG_USB_POWER &= ~USB_POWER_SOFTCONN;
    mdelay(20);
    REG_USB_POWER |= USB_POWER_HSENAB;
#ifdef FIIO_X5_USB_LOG
    bool dac = usb_get_mode() == USB_MODE_DAC;

    if (dac && x5_usb_speed == FIIOX5_USB_SPEED_FULL)
        REG_USB_POWER &= ~USB_POWER_HSENAB;
    x5_usb_log_on = false;
#endif
    udc_reset();
#ifdef FIIO_X5_USB_LOG
    if (dac)
    {
        x5_usb_log_count = 0;
        x5_usb_resets = 0;
        x5_usb_setups = 0;
        x5_usb_quiet_resets = 0;
        x5_usb_log_on = true;
    }
#endif
#ifndef FIIO_X5_USB_MODE_SELECTOR
    REG_USB_POWER |= USB_POWER_SOFTCONN;
    mdelay(20);
#endif
}

void usb_drv_exit(void)
{
    logf("%s()", __func__);
    if (usb_phy_off)
        return;

#ifdef FIIO_X5_USB_LOG
    timeout_cancel(&x5_usb_fallback_timeout);
#endif
    REG_USB_FADDR = 0;
    REG_USB_INDEX = 0;

    /* Disable interrupts */
    REG_USB_INTRINE  = 0;
    REG_USB_INTROUTE = 0;
    REG_USB_INTRUSBE = 0;

#ifdef USE_USB_DMA
    select_endpoint(1);

    logf("X DMA RX (%x %x %x %x)", REG_USB_ADDR(USB_INTR_DMA_BULKOUT), REG_USB_COUNT(USB_INTR_DMA_BULKOUT),REG_USB_CNTL(USB_INTR_DMA_BULKOUT), REG_USB_OUTCSR);
    logf("X DMA TX (%x %x %x %x)", REG_USB_ADDR(USB_INTR_DMA_BULKIN), REG_USB_COUNT(USB_INTR_DMA_BULKIN),REG_USB_CNTL(USB_INTR_DMA_BULKIN), REG_USB_INCSR);

    /* Disable DMA */
    REG_USB_CNTL(USB_INTR_DMA_BULKIN) = 0;
    REG_USB_CNTL(USB_INTR_DMA_BULKOUT) = 0;
#endif

    /* Disconnect from USB */
    REG_USB_POWER &= ~USB_POWER_SOFTCONN;
    (void)REG_USB_POWER;
    asm volatile("sync" ::: "memory");
    mdelay(20);
}

void usb_drv_set_address(int address)
{
    bool complete_status = false;
    int flags;

    logf("%s(%d)", __func__, address);

    flags = disable_irq_save();
    select_endpoint(0);
    x5_usb_trace(0x50000000 | address, REG_USB_CSR0,
                 REG_USB_FADDR, ep0_pending_address);
    ep0_pending_address = address;
    x5_usb_trace(0x54000000 | ((uint32_t)ep0_hw_status << 8) |
                 (ep0_status_in_pending ? 2 : 0) |
                 (ep0_set_address_request ? 1 : 0),
                 REG_USB_CSR0, ep0_pending_address, REG_USB_FADDR);
    complete_status = ep0_finish_status_in();
    x5_usb_trace(0x55000000 | (complete_status ? 1 : 0),
                 ep0_hw_status, ep0_pending_address, REG_USB_FADDR);
    restore_irq(flags);

    if (complete_status) {
        x5_usb_trace(0x52000080, REG_USB_CSR0, REG_USB_FADDR, 1);
        usb_core_transfer_complete(EP_CONTROL, USB_DIR_IN, 0, 0);
        x5_finish_recovery_request();
    }
}

static void usb_drv_send_internal(struct usb_endpoint* ep, void* ptr, int length, bool blocking)
{
    int flags = disable_irq_save();

    if (ep->type == ep_control) {
        select_endpoint(0);
        if (ptr == NULL && length == 0) {
            bool complete_status;

            ep0_status_in_pending = true;
            if (ep0_ack_pending) {
                ep0_ack_pending = false;
                ep0_hw_status = EP0_HW_STATUS_IN_ACTIVE;
                ep0_csr_command(USB_CSR0_SVDOUTPKTRDY |
                                USB_CSR0_DATAEND);
            }
            complete_status = ep0_finish_status_in();
            x5_usb_trace(0x53000080, REG_USB_CSR0, REG_USB_FADDR, 0);
            restore_irq(flags);
            if (complete_status) {
                x5_usb_trace(0x52000080, REG_USB_CSR0,
                             REG_USB_FADDR, 2);
                usb_core_transfer_complete(EP_CONTROL, USB_DIR_IN, 0, 0);
                x5_finish_recovery_request();
            }
            return;
        }
        if (!ep0_data_requested) {
            restore_irq(flags);
            return;
        }
        ep0_data_requested = false;
    }

    ep->buf = ptr;
    ep->sent = 0;
    ep->length = length;
    ep->busy = true;
    if (blocking) {
        ep->rc = -1;
        ep->wait = true;
    } else {
        ep->rc = 0;
    }

    if (ep->type == ep_control) {
        EP0_send();
    } else {
        EPIN_send(EP_NUMBER2(ep));
    }

    restore_irq(flags);

    if (blocking) {
        semaphore_wait(&ep->complete, HZ);
        ep->wait = false;
    }
}

int usb_drv_send_nonblocking(int endpoint, void* ptr, int length)
{
    struct usb_endpoint *ep = &endpoints[(endpoint & 0x7F)*2];

    logf("%s(%d, 0x%x, %d)", __func__, endpoint, (int)ptr, length);

    if (ep->allocated) {
        usb_drv_send_internal(ep, ptr, length, false);
        return 0;
    }

    return -1;
}

int usb_drv_send(int endpoint, void* ptr, int length)
{
    struct usb_endpoint *ep = &endpoints[(endpoint & 0x7F)*2];

    logf("%s(%d, 0x%x, %d)", __func__, endpoint, (int)ptr, length);

    if (ep->allocated) {
        usb_drv_send_internal(ep, ptr, length, true);
        return ep->rc;
    }

    return -1;
}

int usb_drv_recv_nonblocking(int endpoint, void* ptr, int length)
{
    int flags;
    struct usb_endpoint *ep;
    endpoint &= 0x7F;

    logf("%s(%d, 0x%x, %d)", __func__, endpoint, (int)ptr, length);

    if (ptr == NULL || length == 0) {
        if (endpoint == EP_CONTROL) {
            bool complete_status;

            flags = disable_irq_save();
            select_endpoint(0);
            ep0_status_out_pending = true;
            /* For a control-IN data transfer the shared core arms status-OUT
             * before it queues the IN descriptor. Leave the SETUP pending for
             * EP0_send(); DATAEND on the final IN packet starts status-OUT.
             * Only a genuinely data-less control-IN request starts here. */
            if (ep0_ack_pending && !ep0_data_requested) {
                ep0_ack_pending = false;
                ep0_hw_status = EP0_HW_STATUS_OUT_ACTIVE;
                ep0_csr_command(USB_CSR0_SVDOUTPKTRDY |
                                USB_CSR0_DATAEND);
            }
            complete_status = ep0_finish_status_out();
            x5_usb_trace(0x53000000, REG_USB_CSR0, REG_USB_FADDR, 0);
            restore_irq(flags);
            if (complete_status) {
                x5_usb_trace(0x52000000, REG_USB_CSR0,
                             REG_USB_FADDR, 2);
                usb_core_transfer_complete(EP_CONTROL, USB_DIR_OUT, 0, 0);
            }
        }
        return 0;
    }

    ep = &endpoints[endpoint*2+1];

    if (!ep->allocated)
        return -1;

#if defined(FIIO_X5_USB_STATE_TRACE) || defined(FIIO_X5_USB_MODE_SELECTOR)
    if (endpoint == 1)
        x5_out_rearm_count++;
#endif

    flags = disable_irq_save();

    if (endpoint == EP_CONTROL)
        select_endpoint(0);

    ep->buf = ptr;
    ep->received = 0;
    ep->length = length;
    ep->busy = true;

    /* Accept a pending SETUP only after the core has supplied the OUT buffer.
     * The host cannot send the first data packet before this acknowledgement. */
    bool accepted_setup = endpoint == EP_CONTROL && ep0_ack_pending;
    if (accepted_setup) {
        ep0_ack_pending = false;
        ep0_csr_command(USB_CSR0_SVDOUTPKTRDY);
    }

#ifdef FIIO_X5_USB_AUDIO_BRINGUP
    if (ep->type == ep_isochronous) {
        select_endpoint(endpoint);
#ifdef FIIO_X5_USB_AUDIO_HS_MICROFRAMES
        REG_USB_OUTMAXP = usb_drv_port_speed() ?
            USB_AUDIO_HS_MAX_PACKET_SIZE : USB_AUDIO_FS_MAX_PACKET_SIZE;
#else
        ep->fifo_size = USB_AUDIO_EP_ALLOC_MAX_PACKET_SIZE;
        REG_USB_OUTMAXP = ep->fifo_size;
#endif
        REG_USB_OUTCSRH |= USB_OUTCSRH_ISO;
    }
#endif

    if (endpoint == EP_CONTROL) {
        ep0_data_supplied = false;
        if (!accepted_setup)
            EP0_handler();
    } else {
        EPOUT_handler(endpoint);
    }

    restore_irq(flags);
    return 0;
}

void usb_drv_set_test_mode(int mode)
{
    logf("%s(%d)", __func__, mode);

    switch(mode)
    {
        case 0:
            REG_USB_TESTMODE &= ~USB_TEST_ALL;
            break;
        case 1:
            REG_USB_TESTMODE |= USB_TEST_J;
            break;
        case 2:
            REG_USB_TESTMODE |= USB_TEST_K;
            break;
        case 3:
            REG_USB_TESTMODE |= USB_TEST_SE0NAK;
            break;
        case 4:
            REG_USB_TESTMODE |= USB_TEST_PACKET;
            break;
    }
}

int usb_drv_port_speed(void)
{
    return (REG_USB_POWER & USB_POWER_HSMODE) ? 1 : 0;
}

#ifdef USB_HAS_ISOCHRONOUS
int usb_drv_get_frame_number(void)
{
    return REG_USB_FRAME & 0x7ff;
}
#endif

void usb_drv_cancel_all_transfers(void)
{
    logf("%s()", __func__);

    unsigned int i;
    unsigned int flags = disable_irq_save();
    bool preserve_setup_ack = ep0_ack_pending;
    bool preserve_set_address = ep0_set_address_request;
    enum ep0_hw_status preserve_hw_status = ep0_hw_status;

#ifdef USE_USB_DMA
    /* Disable DMA */
    REG_USB_CNTL(USB_INTR_DMA_BULKIN) = 0;
    REG_USB_CNTL(USB_INTR_DMA_BULKOUT) = 0;
#endif

    ep0_status_in_pending = false;
    ep0_status_out_pending = false;
    ep0_ack_pending = false;
    ep0_hw_status = EP0_HW_STATUS_NONE;
    ep0_set_address_request = false;
    ep0_pending_address = -1;

    for(i=0; i<TOTAL_EP(); i++)
    {
        bool was_busy = endpoints[i].busy;
        bool was_waiting = endpoints[i].wait;

        endpoints[i].busy = false;
        endpoints[i].wait = false;
        if(i != 1) /* ep0 out owns the permanent SETUP buffer */
            endpoints[i].buf = NULL;
        endpoints[i].sent = 0;
        endpoints[i].received = 0;
        endpoints[i].length = 0;

        select_endpoint(i/2);
        flushFIFO(&endpoints[i]);

        /* All state is idle before callbacks can synchronously re-arm. */
        if (was_busy) {
            if (was_waiting)
                semaphore_release(&endpoints[i].complete);
            else
                usb_core_transfer_complete(i >> 1,
                    (i & 1) ? USB_DIR_OUT : USB_DIR_IN, -1, 0);
        }
    }

    select_endpoint(0);

    /* SET_ADDRESS and SET_CONFIGURATION deliberately cancel stale endpoint
     * work before responding. Their current EP0 SETUP is not stale: keep its
     * deferred acknowledgement (and address identity) for the status stage. */
    ep0_ack_pending = preserve_setup_ack;
    ep0_set_address_request = preserve_set_address;
    if (preserve_set_address)
        ep0_hw_status = preserve_hw_status;

    restore_irq(flags);
}

void usb_drv_ep_init(const struct usb_drv_ep_alloc_ctx* ctx, int ep)
{
    int num = EP_NUM(ep);
    int dir = EP_DIR(ep);
    int index = num * 2 + (dir == DIR_OUT ? 1 : 0);
    int type = ctx->type[num][dir];
    int mps = ctx->max_packet_size[num][dir];

#ifdef FIIO_X5_USB_STATE_TRACE
    if (dir == DIR_OUT && type == USB_ENDPOINT_XFER_ISOC)
        x5_out_requested_mps = mps;
#endif
#ifdef FIIO_X5_USB_AUDIO_BRINGUP
    if (dir == DIR_OUT && type == USB_ENDPOINT_XFER_ISOC)
        mps = USB_AUDIO_EP_ALLOC_MAX_PACKET_SIZE;
#endif

    switch (type) {
    case USB_ENDPOINT_XFER_CONTROL:
        endpoints[index].type = ep_control;
        break;
    case USB_ENDPOINT_XFER_BULK:
        endpoints[index].type = ep_bulk;
        break;
    case USB_ENDPOINT_XFER_INT:
        endpoints[index].type = ep_interrupt;
        break;
    case USB_ENDPOINT_XFER_ISOC:
        endpoints[index].type = ep_isochronous;
        break;
    default:
        panicf("invalid USB endpoint type %d", type);
    }

    if (mps < 0)
        mps = endpoints[index].type == ep_isochronous ? 1023 :
              (usb_drv_port_speed() ? 512 : 64);
    endpoints[index].fifo_size = mps;
    endpoints[index].allocated = true;

    setup_endpoint(&endpoints[index], true);
    if(dir == DIR_IN)
        REG_USB_INTRINE |= USB_INTR_EP(num);
    else
        REG_USB_INTROUTE |= USB_INTR_EP(num);
}

void usb_drv_ep_deinit(const struct usb_drv_ep_alloc_ctx* ctx, int ep)
{
    (void)ctx;
    int num = EP_NUM(ep);
    int dir = EP_DIR(ep);
    int index = num * 2 + (dir == DIR_OUT ? 1 : 0);
    endpoints[index].allocated = false;
    if(dir == DIR_IN)
        REG_USB_INTRINE &= ~USB_INTR_EP(num);
    else
        REG_USB_INTROUTE &= ~USB_INTR_EP(num);
}
