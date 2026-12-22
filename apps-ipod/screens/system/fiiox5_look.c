/***************************************************************************
 * The theme's look for screens drawn without it, see fiiox5_look.h.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 ****************************************************************************/

#include "config.h"
#include <stdio.h>
#include "string-extra.h"
#include "draw/color.h"
#include "draw/round_rect.h"
#include "draw/screen_access.h"
#include "draw/viewport.h"
#include "fiiox5_look.h"
#include "power.h"
#include "powermgmt.h"
#include "settings/settings.h"
#include "skin/skin_albumart_color.h"
#include "skin/skin_engine.h"
#include "skin/statusbar_skinned.h"
#include "timefuncs.h"

#define BAR_BLEND 12

struct fiiox5_look look;

static unsigned theme_colour(const char *text)
{
    char word[24];
    int colour;

    strmemccpy(word, text, sizeof(word));
    if (!parse_color(SCREEN_MAIN, word, &colour))
        return LCD_WHITE;
    return dynamic_colors_resolve(colour);
}

void look_viewport(struct viewport *vp, int x, int y, int width, int height)
{
    vp->buffer = NULL; /* the default one */
    viewport_set_fullscreen(vp, SCREEN_MAIN);
    vp->x = x;
    vp->y = y;
    vp->width = width;
    vp->height = height;
    vp->bg_pattern = global_settings.bg_color;
    vp->drawmode = DRMODE_SOLID;
    lcd_set_viewport(vp);
}

void look_behind(struct viewport *vp)
{
    lcd_clear_viewport();
    if (!look.own_bar)
        return;
    lcd_set_foreground(LCD_WHITE);
    lcd_blendrect(0, -vp->y, vp->width, LOOK_BAR_H, BAR_BLEND);
}

void look_open(void)
{
    struct viewport vp;

    look.bright = LCD_WHITE;
    look.soft = theme_colour("vivid>85:bdbdbd");
    look.dim = LCD_RGBPACK(0xb0, 0xb0, 0xb0);

    lcd_scroll_stop();
    skin_backdrop_show(sb_get_backdrop(SCREEN_MAIN));
    look.own_bar = lcd_get_backdrop() == NULL;
    look_viewport(&vp, 0, 0, LCD_WIDTH, LCD_HEIGHT);
    look_behind(&vp);
    /* Dark text on a light bar, light on a dark one */
    unsigned bar = *FBADDR(LCD_WIDTH / 2, LOOK_BAR_H / 2);
    look.bar_text = RGB_UNPACK_GREEN(bar) >= 0x80 ?
                    dynamic_colors_resolve(LCD_BLACK) : LCD_WHITE;
    lcd_set_viewport(NULL);
}

void look_close(void)
{
    lcd_set_viewport(NULL);
    skin_backdrop_show(-1);
}

void look_panel(struct viewport *vp, const struct look_rect *panel, int from,
                int to, int blend)
{
    static unsigned char mask[4 * LOOK_PANEL_RADIUS * LOOK_PANEL_RADIUS];
    static int mask_blend;
    int x = vp->x, width = vp->width, mode = vp->drawmode;

    if (round_rect_mask_size(LOOK_PANEL_RADIUS) > (int)sizeof(mask))
        return;
    if (mask_blend != blend)
        round_rect_build_mask(mask, LOOK_PANEL_RADIUS, blend);
    mask_blend = blend;

    vp->x = MAX(x, panel->x + from);
    vp->width = MIN(x + width, panel->x + to) - vp->x;
    vp->drawmode = DRMODE_FG;
    if (vp->width > 0)
        fill_round_rect_aa(&screens[SCREEN_MAIN], panel->x - vp->x,
                           panel->y - vp->y, panel->width, panel->height,
                           LOOK_PANEL_RADIUS, mask, blend);
    vp->x = x;
    vp->width = width;
    vp->drawmode = mode;
}

void look_clock(char *text, size_t size, bool percent)
{
    struct tm *now = get_time();
    bool half = global_settings.timeformat;
    int hour = now->tm_hour;
    char clock[16] = "";

    if (half)
        hour = hour % 12 ? hour % 12 : 12;
    if (valid_time(now))
        snprintf(clock, sizeof(clock), half ? "%d:%02d%s" : "%02d:%02d%s",
                 hour, now->tm_min,
                 !half ? "" : now->tm_hour < 12 ? " AM" : " PM");
    percent = percent || global_settings.battery_display;
    if (percent && half) /* no room for all three */
        clock[strcspn(clock, " ")] = '\0';
    if (percent)
        snprintf(text, size, "%s  %d%%", clock, battery_level());
    else
        strmemccpy(text, clock, size);
}

const char *look_battery(void)
{
    /* As the theme uses them */
    static const char * const level[] =
        { "1", "2", "3", "4", "5", "6", "7" };
    static const char * const charging[] =
        { "·", "¸", "¸", "¸", "¸", "¹", "º" };
    int battery = MAX(0, MIN(battery_level(), 100));

    return (charging_state() ? charging : level)[battery * 6 / 100];
}
