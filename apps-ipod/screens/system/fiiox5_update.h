/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Updates of the first-generation FiiO X5 from a drive on its USB socket, see
 * fiiox5_update.c.
 ****************************************************************************/

#ifndef FIIOX5_UPDATE_H
#define FIIOX5_UPDATE_H

#include <stdbool.h>

/* The number of this build: podboxN. An update is offered when its is higher */
#define FIIOX5_BUILD 39

/* At boot, once the cards are mounted and before a file of the program is
 * read: puts the files of an update in their places and restarts */
void fiiox5_update_finish(void);

/* From the main menu while nobody presses a button: asks once about an update
 * that is newer. True when something was drawn over the menu. */
bool fiiox5_update_poll(void);

/* System > Update. True when USB was connected. */
bool fiiox5_update_screen(void);

/* System > Restart PodBox: without a reset, so that the boot loader does not
 * start the stock firmware. Reboot does. */
void fiiox5_restart_player(void);

#endif
