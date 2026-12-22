#ifndef FIIOX5_LOOK_H
#define FIIOX5_LOOK_H

/* The theme's look for the USB screens of the first-generation FiiO X5, which
 * are drawn with the theme off: its background with the bar, the panels like
 * those of its Quick Settings and its colours. */

#include <stdbool.h>
#include <stddef.h>
#include "lcd.h"

#define LOOK_BAR_H        35
#define LOOK_PANEL_RADIUS 10
#define LOOK_PANEL_BLEND  3  /* of LCD_BLEND_OPAQUE, as the theme's */

struct look_rect { short x, y, width, height; };

extern struct fiiox5_look
{
    unsigned bar_text;
    unsigned bright, soft, dim;
    bool own_bar; /* the theme has no background to take the bar from */
} look;

/* Draws the background; the theme has to be off already */
void look_open(void);
void look_close(void);
/* A part of the screen, made the current viewport */
void look_viewport(struct viewport *vp, int x, int y, int width, int height);
/* Puts the background back in the current viewport */
void look_behind(struct viewport *vp);
/* The columns from..to of a panel in the current foreground, as far as the
 * viewport has them */
void look_panel(struct viewport *vp, const struct look_rect *panel, int from,
                int to, int blend);
/* The end of the bar: time, and the battery's glyph in the icon font */
void look_clock(char *text, size_t size, bool percent);
const char *look_battery(void);

#endif
