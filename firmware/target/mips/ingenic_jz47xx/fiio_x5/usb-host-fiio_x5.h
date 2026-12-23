/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The first FiiO X5 as a USB host, see usb-host-fiio_x5.c.
 ****************************************************************************/

#ifndef USB_HOST_FIIO_X5_H
#define USB_HOST_FIIO_X5_H

#include <stdbool.h>
#include <stddef.h>

struct fiiox5_host_info
{
    const char *state;
    const char *board;
    bool adapter;
    int vbus_mv, acin_mv;       /* on the power chip's inputs, < 0: unknown */
    int drain_ma;
};

void fiiox5_host_get_info(struct fiiox5_host_info *info);
void fiiox5_host_retry(void);
void fiiox5_host_note_device(void);
const char *fiiox5_host_journal(size_t *len);
void fiiox5_host_journal_clear(void);

/* After the test: 5V off, then usb_set_host_probe(false) takes one of these
 * ways back to a device */
#define FIIOX5_HOST_BACKS 4
const char *fiiox5_host_set_back(int way);
void fiiox5_host_power_off(void);
bool fiiox5_host_adapter(void);
bool fiiox5_host_computer(void);

/* The player feeds the socket: external power then is its own */
extern volatile bool fiiox5_usb_supply_on;

#endif /* USB_HOST_FIIO_X5_H */
