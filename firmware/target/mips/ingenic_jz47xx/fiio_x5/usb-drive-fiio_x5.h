/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * A drive on the USB socket of the first FiiO X5, see usb-drive-fiio_x5.c.
 ****************************************************************************/

#ifndef USB_DRIVE_FIIO_X5_H
#define USB_DRIVE_FIIO_X5_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "mv.h"

struct storage_info;

int usbdrive_read_sectors(int drive, sector_t start, int count, void *buf);
int usbdrive_write_sectors(int drive, sector_t start, int count,
                           const void *buf);
int usbdrive_event(long id, intptr_t data);
bool usbdrive_present(int drive);
void usbdrive_get_info(int drive, struct storage_info *info);

/* For the host driver: which device is plugged in, 0 for none */
void fiiox5_drive_init(void);
void fiiox5_drive_update(int device);

/* In words */
const char *fiiox5_drive_state(void);
/* What was read since it was plugged in */
void fiiox5_drive_speed(unsigned long *kb, unsigned long *ticks, int *errors);

#endif /* USB_DRIVE_FIIO_X5_H */
