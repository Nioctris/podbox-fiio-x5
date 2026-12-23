/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The first FiiO X5 as a USB host, see usb-host-fiio_x5.c.
 ****************************************************************************/

#ifndef USB_HOST_FIIO_X5_H
#define USB_HOST_FIIO_X5_H

#include <stdbool.h>
#include <stddef.h>
#include "gcc_extensions.h"

struct fiiox5_host_info
{
    const char *state;
    const char *board;
    bool adapter;
    int vbus_mv, acin_mv;       /* on the power chip's inputs, < 0: unknown */
    int drain_ma;
};

void fiiox5_host_get_info(struct fiiox5_host_info *info);
void fiiox5_host_init(void);
void fiiox5_host_note(const char *fmt, ...) ATTRIBUTE_PRINTF(1, 2);
const char *fiiox5_host_journal(size_t *len);
void fiiox5_host_journal_clear(void);
/* How the sound went, to the journal */
void fiiox5_host_audio_note(void);

bool fiiox5_host_adapter(void);

/* From the controller's interrupt: true when the port is a host */
bool fiiox5_host_irq(void);
/* Refills the stream, where it could not be done from the interrupt */
void fiiox5_host_iso_kick(void);

/* Bulk transfers to one device at a time. The endpoint numbers are without
 * the direction bit. */
#define FIIOX5_BULK_ERROR   (-1)
#define FIIOX5_BULK_STALL   (-2)
struct fiiox5_host_bulk
{
    int ep_in, ep_out;
    int mps_in, mps_out;
};
void fiiox5_host_bulk_open(int addr, const struct fiiox5_host_bulk *b);
void fiiox5_host_bulk_toggle(bool in);
int fiiox5_host_bulk(bool in, void *data, int len, long timeout);

/* The player feeds the socket: external power then is its own */
extern volatile bool fiiox5_usb_supply_on;

#endif /* USB_HOST_FIIO_X5_H */
