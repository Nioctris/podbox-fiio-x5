/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The buttons of a USB headphone adapter: its HID interface's report
 * descriptor is searched for the consumer controls the player knows, and
 * they go to the button queue as multimedia keys.
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "button.h"
#include "usb_ch9.h"
#include "usb_drv.h"
#include "usb-host-fiio_x5.h"
#include "usb-keys-fiio_x5.h"

#define DT_HID              0x21
#define DT_REPORT           0x22
#define HID_SET_IDLE        0x0a

#define PAGE_CONSUMER       0x0c

#define REPEAT_START        (HZ*4/10)
#define REPEAT_NEXT         (HZ/5)

static const struct { uint32_t usage; long key; } known[] =
{
    { PAGE_CONSUMER << 16 | 0xe9, BUTTON_MULTIMEDIA_VOLUME_UP },
    { PAGE_CONSUMER << 16 | 0xea, BUTTON_MULTIMEDIA_VOLUME_DOWN },
    { PAGE_CONSUMER << 16 | 0xcd, BUTTON_MULTIMEDIA_PLAYPAUSE },
    { PAGE_CONSUMER << 16 | 0xb0, BUTTON_MULTIMEDIA_PLAYPAUSE },
    { PAGE_CONSUMER << 16 | 0xb1, BUTTON_MULTIMEDIA_PLAYPAUSE },
    { PAGE_CONSUMER << 16 | 0xb5, BUTTON_MULTIMEDIA_NEXT },
    { PAGE_CONSUMER << 16 | 0xb6, BUTTON_MULTIMEDIA_PREV },
    { PAGE_CONSUMER << 16 | 0xb7, BUTTON_MULTIMEDIA_STOP },
};

/* Where in the reports the keys are: a field per key, or one that holds the
 * number of the key pressed */
static struct field
{
    uint8_t id, size;           /* the report's, 0 for none; bits */
    uint16_t bit;               /* behind the id */
    long key;                   /* 0: a number */
    int32_t first;              /* the number of the usage below */
    uint32_t usage;
} fields[24];
static int nfields;
static bool with_ids;

static long pressed;            /* the keys down, as bits */
static long repeat_tick;

/* The last reports, for the journal */
#define KEPT 8
static struct { uint8_t len, data[8]; } kept[KEPT];
static volatile unsigned kept_in;
static unsigned kept_out;

static long key_of(uint32_t usage)
{
    for (unsigned i = 0; i < ARRAYLEN(known); i++)
        if (known[i].usage == usage)
            return known[i].key;
    return 0;
}

static void add_field(int id, int bit, int size, long key, int32_t first,
                      uint32_t usage)
{
    if (nfields == ARRAYLEN(fields) || size < 1 || size > 32)
        return;
    fields[nfields++] = (struct field){ .id = id, .size = size, .bit = bit,
                                        .key = key, .first = first,
                                        .usage = usage };
}

static void parse(const uint8_t *d, int len)
{
    uint32_t page = 0, usages[16], umin = 0, umax = 0;
    int nusages = 0, size = 0, count = 0, id = 0, bits = 0;
    int32_t lmin = 0;
    bool range = false;

    nfields = 0;
    with_ids = false;
    for (int i = 0; i < len; )
    {
        int item = d[i] & 0xfc, n = d[i] & 3;
        uint32_t v = 0;

        if (d[i] == 0xfe)       /* a long item, never used */
        {
            if (i + 1 >= len)
                break;
            i += 3 + d[i + 1];
            continue;
        }
        n = n == 3 ? 4 : n;
        if (i + 1 + n > len)
            break;
        for (int b = 0; b < n; b++)
            v |= (uint32_t)d[i + 1 + b] << (8 * b);
        i += 1 + n;

        switch (item)
        {
        case 0x04: page = v << 16; break;
        case 0x14: lmin = n == 1 ? (int8_t)v : n == 2 ? (int16_t)v :
                          (int32_t)v; break;
        case 0x74: size = v & 0xff; break;
        case 0x94: count = MIN(v, 1024); break;
        case 0x84: id = v; bits = 0; with_ids = true; break;
        case 0x08:
            if (nusages < (int)ARRAYLEN(usages))
                usages[nusages++] = n == 4 ? v : page | v;
            break;
        case 0x18: umin = n == 4 ? v : page | v; range = true; break;
        case 0x28: umax = n == 4 ? v : page | v; range = true; break;
        case 0x80:              /* Input */
            for (int k = 0; k < count && !(v & 1); k++)
            {
                int bit = bits + k * size;

                if (v & 2)      /* a field for each usage */
                {
                    uint32_t u = range ? MIN(umin + k, umax) :
                                 nusages ? usages[MIN(k, nusages - 1)] : 0;
                    long key = key_of(u);

                    /* The last usage stands for the rest, once is enough */
                    if (key && (range || k < nusages))
                        add_field(id, bit, size, key, 0, 0);
                }
                else if (range)
                    add_field(id, bit, size, 0, lmin, umin);
                else
                    for (int u = 0; u < nusages; u++)
                        if (key_of(usages[u]))
                            add_field(id, bit, size, 0, lmin + u, usages[u]);
            }
            bits += count * size;
            /* fall through */
        case 0x90: case 0xb0: case 0xa0: case 0xc0:
            nusages = 0;
            range = false;
            umin = umax = 0;
            break;
        }
    }
}

static uint32_t get_bits(const uint8_t *p, int len, int bit, int size)
{
    uint32_t v = 0;

    for (int i = 0; i < size; i++, bit++)
        if (bit / 8 < len && (p[bit / 8] >> (bit % 8)) & 1)
            v |= 1u << i;
    return v;
}

void fiiox5_keys_report(const uint8_t *p, int len)
{
    long now = pressed, went;
    int id = 0;

    if (len <= 0)
        return;
    if (kept_in - kept_out < KEPT)
    {
        kept[kept_in % KEPT].len = len;
        memcpy(kept[kept_in % KEPT].data, p, MIN(len, 8));
        kept_in++;
    }
    if (with_ids)
    {
        id = *p++;
        len--;
    }
    /* First all that are in this report are up */
    for (int i = 0; i < nfields; i++)
        if (fields[i].id == id)
            now &= fields[i].key ? ~fields[i].key : 0;
    for (int i = 0; i < nfields; i++)
    {
        const struct field *f = &fields[i];
        uint32_t v;

        if (f->id != id)
            continue;
        v = get_bits(p, len, f->bit, f->size);
        if (f->key)
            now |= v ? f->key : 0;
        else if ((int32_t)v >= f->first)
        {
            /* A list of usages has an entry for each */
            long key = key_of(f->usage + (v - f->first));
            now |= key;
        }
    }
    now &= ~BUTTON_MULTIMEDIA;
    went = now & ~pressed;
    pressed = now;
    for (long k = 1; k < BUTTON_MULTIMEDIA && k <= went; k <<= 1)
        if (went & k)
            button_queue_post(BUTTON_MULTIMEDIA | k, 0);
    if (went)
        repeat_tick = current_tick + REPEAT_START;
}

void fiiox5_keys_tick(void)
{
    long volume = pressed & (BUTTON_MULTIMEDIA_VOLUME_UP |
                             BUTTON_MULTIMEDIA_VOLUME_DOWN);

    if (volume && !TIME_BEFORE(current_tick, repeat_tick))
    {
        repeat_tick = current_tick + REPEAT_NEXT;
        /* Not while the last one waits */
        if (button_queue_empty())
            button_queue_post(BUTTON_MULTIMEDIA | volume | BUTTON_REPEAT, 0);
    }
}

void fiiox5_keys_release(void)
{
    pressed = 0;
}

static void note_hex(const char *what, const uint8_t *p, int len)
{
    char line[2 * 40 + 1];

    for (int i = 0; i < len; i += 40)
    {
        for (int k = 0; k < MIN(len - i, 40); k++)
            snprintf(line + 2 * k, 3, "%02x", p[i + k]);
        fiiox5_host_note("%s %s", what, line);
    }
}

void fiiox5_keys_note(void)
{
    while (kept_out != kept_in)
    {
        note_hex("  report", kept[kept_out % KEPT].data,
                 MIN(kept[kept_out % KEPT].len, 8));
        kept_out++;
    }
}

bool fiiox5_keys_open(int *ep, int *mps, int *interval)
{
    static uint8_t desc[512];
    const struct usb_drv_host_enum *e = usb_host_get_enum();
    int iface = -1, len = 0;

    pressed = 0;
    nfields = 0;
    if (e->result != 1)
        return false;
    for (int i = 0; i + 2 <= e->cfg_len && e->cfg[i] >= 2; i += e->cfg[i])
    {
        const uint8_t *c = &e->cfg[i];

        if (i + c[0] > e->cfg_len)
            break;
        if (c[1] == USB_DT_INTERFACE && c[0] >= 9)
        {
            iface = c[5] == USB_CLASS_HID ? c[2] : -1;
            len = 0;
        }
        else if (c[1] == DT_HID && c[0] >= 9 && iface >= 0 &&
                 c[6] == DT_REPORT)
            len = MIN(c[7] | c[8] << 8, (int)sizeof(desc));
        else if (c[1] == USB_DT_ENDPOINT && c[0] >= 7 && iface >= 0 && len &&
                 (c[2] & USB_DIR_IN) &&
                 (c[3] & 3) == USB_ENDPOINT_XFER_INT)
        {
            int n = usb_drv_host_control(e->addr, USB_DIR_IN |
                                         USB_RECIP_INTERFACE,
                                         USB_REQ_GET_DESCRIPTOR,
                                         DT_REPORT << 8, iface, desc, len);

            fiiox5_host_note("keys: interface %d, endpoint %02x, %d of %d "
                             "bytes", iface, c[2], n, len);
            if (n <= 0)
                continue;
            note_hex(" ", desc, MIN(n, 240));
            parse(desc, n);
            fiiox5_host_note("keys: %d found", nfields);
            if (nfields == 0)
                continue;
            *ep = c[2] & 0xf;
            *mps = MIN((c[4] | c[5] << 8) & 0x7ff, 64);
            *interval = c[6];
            /* Reports only when something changes. Not all know this one. */
            usb_drv_host_control(e->addr, USB_DIR_OUT | USB_TYPE_CLASS |
                                 USB_RECIP_INTERFACE, HID_SET_IDLE, 0, iface,
                                 NULL, 0);
            return true;
        }
    }
    return false;
}
