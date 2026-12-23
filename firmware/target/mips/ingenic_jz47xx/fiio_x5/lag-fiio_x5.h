/***************************************************************************
 * Who keeps the processor, see lag-fiio_x5.c.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 ****************************************************************************/
#ifndef LAG_FIIO_X5_H
#define LAG_FIIO_X5_H

#include <stddef.h>

/* From switch_thread() */
void fiiox5_lag_started(void);
void fiiox5_lag_stopped(unsigned int slot);

/* What an animation does in each scan of the panel */
enum { LAG_WAKE, LAG_DRAW, LAG_SEND, LAG_REST, LAG_STAGES };
void fiiox5_lag_stage(int stage, unsigned int usec);

/* From the tick: notes where a thread is that has run for long. */
void fiiox5_lag_tick(void);
/* Writes the places it was found at most, address/caller=times. What does not
 * fit comes with the next call. */
void fiiox5_lag_places(char *text, size_t size);

/* Writes everything since the last call as text and starts anew. */
void fiiox5_lag_report(char *text, size_t size);

#endif /* LAG_FIIO_X5_H */
