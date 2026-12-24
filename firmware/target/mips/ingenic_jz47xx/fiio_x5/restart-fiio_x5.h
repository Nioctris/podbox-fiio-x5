/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Starting factory.x5 from the running player, see restart-fiio_x5.c.
 ****************************************************************************/

#ifndef RESTART_FIIO_X5_H
#define RESTART_FIIO_X5_H

#include <stdbool.h>
#include "gcc_extensions.h"

/* What the boot loader does with /factory.x5: to this address, and start it.
 * The file always has this size, see tools/x5_factory. */
#define FIIOX5_FACTORY_ADDRESS  0x80001000u
#define FIIOX5_FACTORY_SIZE     0x00302194u
#define FIIOX5_FACTORY_STUB     0x002ff000u     /* place of the recovery stub */

/* RAM that nothing uses: above the recovery stub, below the codec's buffer */
#define FIIOX5_RESTART_IMAGE    ((unsigned char *)0x82400000u)
#define FIIOX5_RESTART_CODE     0x83000000u
#define FIIOX5_RESTART_STACK    0x83100000u

/* The decoded file is at FIIOX5_RESTART_IMAGE: the next reboot starts it */
void fiiox5_restart_arm(bool on);
bool fiiox5_restart_armed(void);

/* Stops the hardware and starts it. From a thread, after audiohw_close() and
 * with nothing left to write. */
void fiiox5_restart(void) NORETURN_ATTR;

/* The parts of the drivers. All of them leave something locked or off. */
void fiiox5_lcd_quiet(void);
void fiiox5_power_hold(void);
void fiiox5_sd_hold(void);
void fiiox5_sd_quiet(void);

#endif /* RESTART_FIIO_X5_H */
