/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Where the game's 160x120 screen lies on the panel: as wide as the panel
 * is, in the middle of its height. Twice the size on an iPod's 320x240, two
 * and a half times on the FiiO X5's 400x360, with a bar above and below.
 ****************************************************************************/
#ifndef ARCADE_PANEL_H
#define ARCADE_PANEL_H

#define PANEL_W     160
#define PANEL_H     120
/* lengths and places in the game's pixels, in the panel's */
#define PANEL_LEN(n) ((n) * LCD_WIDTH / PANEL_W)
#define PANEL_TOP   ((LCD_HEIGHT - PANEL_LEN(PANEL_H)) / 2)
#define PANEL_X(x)  PANEL_LEN(x)
#define PANEL_Y(y)  (PANEL_TOP + PANEL_LEN(y))

#if LCD_WIDTH * 2 == PANEL_W * 5
#define PANEL_FIVE_HALVES
#elif LCD_WIDTH != PANEL_W * 2
#error "The Arcade has no way to fill this panel's width"
#endif

#endif /* ARCADE_PANEL_H */
