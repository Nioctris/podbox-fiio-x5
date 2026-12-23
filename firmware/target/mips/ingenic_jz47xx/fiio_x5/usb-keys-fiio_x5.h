/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The buttons of a USB headphone adapter, see usb-keys-fiio_x5.c.
 ****************************************************************************/

#ifndef USB_KEYS_FIIO_X5_H
#define USB_KEYS_FIIO_X5_H

#include <stdbool.h>
#include <stdint.h>

/* Looks for the keys; true with the endpoint to read. From a thread */
bool fiiox5_keys_open(int *ep, int *mps, int *interval);
/* With interrupts off: a report, and every now and then */
void fiiox5_keys_report(const uint8_t *p, int len);
void fiiox5_keys_tick(void);
void fiiox5_keys_release(void);
/* The latest reports to the journal, from a thread */
void fiiox5_keys_note(void);

#endif /* USB_KEYS_FIIO_X5_H */
