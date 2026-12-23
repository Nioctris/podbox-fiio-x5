/***************************************************************************
 * The player's turning record, see vinyl.c.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 ****************************************************************************/
#ifndef VINYL_H
#define VINYL_H

#include <stdbool.h>
#include "lcd.h"

/* A %Cl with this label is the record's: only its label's cover is asked for,
 * the record has its own place on the screen. */
#define VINYL_LABEL "vinyl"

/* Draws the record over the current viewport, a whole screen, as it stands.
 * pixels is the cover, or NULL for a plain label. */
void vinyl_draw(struct screen *display, const fb_data *pixels,
                int width, int height);

/* False once the record has stopped and the arm is at rest. */
bool vinyl_moving(void);

/* Sends the next picture if the panel has started another scan. What others
 * draw meanwhile goes out with it: a picture of theirs would take a scan from
 * the record, which would stand still for it. */
void vinyl_step(void);

/* Ends that, for whoever draws next. */
void vinyl_rest(void);

#endif /* VINYL_H */
