/***************************************************************************
 * The USB Files screen of the first-generation FiiO X5: what the computer
 * does with the cards while it owns them.
 *
 * It looks like the menus: the background and the top bar are the theme's own
 * background layer, the panels like those of its Quick Settings. The theme
 * itself is off, see usb_screen_fix_viewports(). Everything drawn here has to be in
 * the font cache before the cards are handed over, see cache_glyphs().
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 ****************************************************************************/

#include "config.h"

#ifdef FIIO_X5_USB_MODE_SELECTOR

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "string-extra.h"
#include "audio.h"
#include "backlight.h"
#include "button.h"
#include "draw/color.h"
#include "draw/round_rect.h"
#include "draw/screen_access.h"
#include "draw/transition.h"
#include "draw/viewport.h"
#include "fat.h"
#include "fiiox5_usb_ui.h"
#include "font.h"
#include "kernel.h"
#include "mv.h"
#include "lang.h"
#include "lcd.h"
#include "powermgmt.h"
#include "power.h"
#include "rbpaths.h"
#include "settings/settings.h"
#include "skin/skin_albumart_color.h"
#include "skin/skin_engine.h"
#include "skin/statusbar_skinned.h"
#include "storage.h"
#include "system/shutdown.h"
#include "timefuncs.h"
#include "usb.h"
#include "usb-fiio_x5.h"

#define WRITE_PENDING (10 * HZ) /* a computer may still hold data back */
#define ASK_TIME      (5 * HZ)
#define WAIT_TIME     (6 * HZ) /* for a computer, once Files is chosen */
#define FRAME_TIME    (HZ / 25) /* while a number or a panel moves */
#define IDLE_TIME     (HZ / 10)
#define SPEED_SAMPLES 10        /* one each HZ / 10: the speed is of 1 s */

#define BAR_H        35
#define PANEL_X      12
#define PANEL_W      (LCD_WIDTH - 2 * PANEL_X)
#define PANEL_H      50
#define PANEL_Y(n)   (132 + (n) * (PANEL_H + 8))
#define PANEL_RADIUS 10
#define PANEL_BLEND  3  /* of LCD_BLEND_OPAQUE, as the theme's */
#define BAR_BLEND    12
#define MARK_X       (PANEL_X + 12)
#define MARK_H       26

enum files_font { FONT_TITLE, FONT_TEXT, FONT_STATE, FONT_ICONS, NUM_FONTS };

enum files_field
{
    F_BAR_TITLE, F_BAR_CLOCK, F_BAR_BATTERY,
    F_STATE, F_DETAIL,
    F_CARD_1, F_CARD_2, F_SIZE_1, F_SIZE_2, /* on the panels */
    F_READ_LABEL, F_READ, F_WRITTEN_LABEL, F_WRITTEN,
    F_HINT,
    NUM_FIELDS,
};

static const struct
{
    short x, y, width, height;
    unsigned char font;
    bool right;
} fields[NUM_FIELDS] =
{
    [F_BAR_TITLE]     = { 10, 7, 226, 26, FONT_TITLE, false },
    [F_BAR_CLOCK]     = { 238, 7, 124, 26, FONT_TEXT, true },
    [F_BAR_BATTERY]   = { 367, 4, 26, 26, FONT_ICONS, true },
    [F_STATE]         = { 14, 50, LCD_WIDTH - 28, 36, FONT_STATE, false },
    [F_DETAIL]        = { 14, 92, LCD_WIDTH - 28, 26, FONT_TEXT, false },
    [F_CARD_1]        = { 40, PANEL_Y(0) + 14, 60, 26, FONT_TEXT, false },
    [F_CARD_2]        = { 40, PANEL_Y(1) + 14, 60, 26, FONT_TEXT, false },
    [F_SIZE_1]        = { 120, PANEL_Y(0) + 14, 254, 26, FONT_TEXT, true },
    [F_SIZE_2]        = { 120, PANEL_Y(1) + 14, 254, 26, FONT_TEXT, true },
    [F_READ_LABEL]    = { 14, 262, 80, 26, FONT_TEXT, false },
    [F_READ]          = { 94, 262, 92, 26, FONT_TEXT, true },
    [F_WRITTEN_LABEL] = { 214, 262, 80, 26, FONT_TEXT, false },
    [F_WRITTEN]       = { 294, 262, 92, 26, FONT_TEXT, true },
    [F_HINT]          = { 14, 316, LCD_WIDTH - 28, 26, FONT_TEXT, false },
};

static struct
{
    int font[NUM_FONTS];
    char text[NUM_FIELDS][64];
    unsigned colour[NUM_FIELDS];
    unsigned bar_text, bright, soft, dim;
    bool own_bar;            /* the theme has no background to take it from */
    bool present[2];
    unsigned long size_kb[2];
    unsigned int cluster[2]; /* bytes, 0: not a card the player can read */
    uint32_t free[2];        /* clusters */
    int used_width[2];       /* of the panel, in pixels */
    int marked;              /* the card with the mark, -1: none */
    uint32_t samples[SPEED_SAMPLES]; /* KB in all, the oldest at next_sample */
    int next_sample;
    uint32_t speed;          /* KB/s */
    uint32_t shown_speed, shown_read, shown_written; /* on their way there */
    bool moving;
    long sample_tick, frame_tick, ask_until;
    bool asking, leaving;
    bool waiting;            /* no computer yet: the cards are the player's */
    int dirty_top, dirty_bottom;
} files;

/* In KB, on its way to what is in use. Outside, as the screen is opened anew
 * when the computer comes and goes on from there. */
static uint32_t shown_used[2];
static bool shown_used_valid;

static int return_mode = USB_MODE_CHARGE;
static bool return_wanted;

/* The mode to go back to when Files is left */
void fiiox5_usb_files_entered_from(int mode)
{
    return_mode = mode == USB_MODE_MASS_STORAGE ? USB_MODE_CHARGE : mode;
}

static void dirty(int y, int height)
{
    files.dirty_top = MIN(files.dirty_top, y);
    files.dirty_bottom = MAX(files.dirty_bottom, y + height);
}

/* One update for all that changed: each takes a frame of its own */
static void flush(void)
{
    if (files.dirty_bottom > files.dirty_top)
        lcd_update_rect(0, files.dirty_top, LCD_WIDTH,
                        files.dirty_bottom - files.dirty_top);
    files.dirty_top = LCD_HEIGHT;
    files.dirty_bottom = 0;
}

static void open_viewport(struct viewport *vp, int x, int y, int width,
                          int height)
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

/* The columns x to end of a card's panel, as far as the viewport has them */
static void blend_panel(struct viewport *vp, int card, int x, int end,
                        const unsigned char *mask, int blend)
{
    int vp_x = vp->x, vp_width = vp->width;

    vp->x = MAX(vp_x, PANEL_X + x);
    vp->width = MIN(vp_x + vp_width, PANEL_X + end) - vp->x;
    if (vp->width > 0)
        fill_round_rect_aa(&screens[SCREEN_MAIN], PANEL_X - vp->x,
                           PANEL_Y(card) - vp->y, PANEL_W, PANEL_H,
                           PANEL_RADIUS, mask, blend);
    vp->x = vp_x;
    vp->width = vp_width;
}

/* From green over yellow to red along the panel, all dark enough for white
 * text. An ordered dither hides the steps of the panel's 16-bit colours. */
static fb_data used_colour(int x, int y)
{
    static const unsigned char stops[3][3] =
        { { 24, 128, 60 }, { 142, 108, 0 }, { 172, 36, 32 } };
    static const unsigned char dither[4][4] =
        { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    int at = x * 2 * 256 / PANEL_W;
    const unsigned char *from = stops[at >> 8], *to = stops[(at >> 8) + 1];
    int step = dither[y & 3][x & 3];
    int mixed[3];

    for (int i = 0; i < 3; ++i)
        mixed[i] = from[i] + (to[i] - from[i]) * (at & 255) / 256;
    return FB_RGBPACK_LCD((mixed[0] + step / 2) >> 3, (mixed[1] + step / 4) >> 2,
                          (mixed[2] + step / 2) >> 3);
}

static void draw_used(struct viewport *vp, int card, const unsigned char *mask)
{
    int end = MIN(files.used_width[card], vp->x + vp->width - PANEL_X);

    for (int x = MAX(0, vp->x - PANEL_X); x < end; ++x)
    {
        fb_data column[4];

        for (int i = 0; i < 4; ++i)
            column[i] = used_colour(x, i);
        if (x < PANEL_RADIUS || x >= PANEL_W - PANEL_RADIUS)
        {
            lcd_set_foreground(FB_UNPACK_SCALAR_LCD(column[0]));
            blend_panel(vp, card, x, x + 1, mask, LCD_BLEND_OPAQUE);
            continue;
        }
        for (int y = MAX(vp->y, PANEL_Y(card));
             y < MIN(vp->y + vp->height, PANEL_Y(card) + PANEL_H); ++y)
            *FBADDR(PANEL_X + x, y) = column[y & 3];
    }
}

static void draw_panel(struct viewport *vp, int card)
{
    static unsigned char mask[4 * PANEL_RADIUS * PANEL_RADIUS];

    if (round_rect_mask_size(PANEL_RADIUS) > (int)sizeof(mask))
        return;
    /* White, not the album's colour as in the theme: that is hard to see on
     * art of the same colour. The theme keeps the art dark enough for it. */
    round_rect_build_mask(mask, PANEL_RADIUS, PANEL_BLEND);
    blend_panel(vp, card, 0, PANEL_W, mask, PANEL_BLEND);
    round_rect_build_mask(mask, PANEL_RADIUS, LCD_BLEND_OPAQUE);
    draw_used(vp, card, mask);
}

/* Puts back what is behind a part of the screen: the theme's background and
 * what is there of a panel. */
static void draw_behind(struct viewport *vp)
{
    lcd_clear_viewport();
    lcd_set_foreground(LCD_WHITE);
    lcd_set_drawmode(DRMODE_FG);
    if (vp->y < BAR_H && files.own_bar)
        lcd_blendrect(0, 0, vp->width, vp->height, BAR_BLEND);
    for (int i = 0; i < 2; ++i)
    {
        if (vp->y < PANEL_Y(i) || vp->y >= PANEL_Y(i) + PANEL_H)
            continue;
        draw_panel(vp, i);
    }
    lcd_set_drawmode(DRMODE_SOLID);
}

static void set_text(enum files_field id, unsigned colour, const char *text)
{
    struct viewport vp;
    int width;

    if (files.colour[id] == colour && !strcmp(files.text[id], text))
        return;
    strmemccpy(files.text[id], text, sizeof(files.text[id]));
    files.colour[id] = colour;

    open_viewport(&vp, fields[id].x, fields[id].y, fields[id].width,
                  fields[id].height);
    draw_behind(&vp);
    if (files.font[fields[id].font] >= 0)
        lcd_setfont(files.font[fields[id].font]);
    lcd_set_foreground(colour);
    lcd_set_drawmode(DRMODE_FG);
    lcd_getstringsize((const unsigned char *)files.text[id], &width, NULL);
    lcd_putsxy(fields[id].right ? MAX(0, vp.width - width) : 0, 0,
               (const unsigned char *)files.text[id]);
    lcd_set_viewport(NULL);
    dirty(vp.y, vp.height);
}

static void set_textf(enum files_field id, unsigned colour,
                      const char *format, ...) ATTRIBUTE_PRINTF(3, 4);
static void set_textf(enum files_field id, unsigned colour,
                      const char *format, ...)
{
    char text[sizeof(files.text[0])];
    va_list ap;

    va_start(ap, format);
    vsnprintf(text, sizeof(text), format, ap);
    va_end(ap);
    set_text(id, colour, text);
}

/* The bar the theme has at the selected row, here at the card in use */
static void set_mark(int card)
{
    if (files.marked == card)
        return;
    for (int i = 0; i < 2; ++i)
    {
        struct viewport vp;

        if (i != card && i != files.marked)
            continue;
        open_viewport(&vp, MARK_X, PANEL_Y(i) + (PANEL_H - MARK_H) / 2, 3,
                      MARK_H);
        draw_behind(&vp);
        if (i == card)
        {
            lcd_set_foreground(LCD_WHITE);
            lcd_fillrect(0, 0, 3, MARK_H);
        }
        lcd_set_viewport(NULL);
        dirty(vp.y, vp.height);
    }
    files.marked = card;
}

static unsigned long used_kb(int card)
{
    uint64_t free = (uint64_t)files.free[card] * files.cluster[card] / 1024;

    return files.size_kb[card] - MIN(free, files.size_kb[card]);
}

/* A panel is filled as far as its card is. Redraws it if that changed. */
static void set_used(int card, bool redraw)
{
    int width = 0;

    if (files.cluster[card] && files.size_kb[card])
    {
        uint32_t used = shown_used[card];

        width = (uint64_t)used * PANEL_W / files.size_kb[card];
        if (used && !width)
            width = 1;
    }
    if (width == files.used_width[card] && !redraw)
        return;
    files.used_width[card] = width;

    struct viewport vp;

    open_viewport(&vp, PANEL_X, PANEL_Y(card), PANEL_W, PANEL_H);
    draw_behind(&vp);
    lcd_set_viewport(NULL);
    dirty(vp.y, vp.height);
    files.text[F_CARD_1 + card][0] = files.text[F_SIZE_1 + card][0] = 0;
    if (files.marked == card)
        files.marked = -1;
}

static void draw_bar(void)
{
    /* The icon font's glyphs, as the theme uses them */
    static const char * const level[] =
        { "1", "2", "3", "4", "5", "6", "7" };
    static const char * const charging[] =
        { "·", "¸", "¸", "¸", "¸", "¹", "º" };
    struct tm *now = get_time();
    int battery = MAX(0, MIN(battery_level(), 100));
    int hour = now->tm_hour;
    char clock[16] = "";

    if (global_settings.timeformat)
        hour = hour % 12 ? hour % 12 : 12;
    if (valid_time(now))
        snprintf(clock, sizeof(clock), global_settings.timeformat ?
                 "%d:%02d%s" : "%02d:%02d%s", hour, now->tm_min,
                 !global_settings.timeformat ? "" :
                 now->tm_hour < 12 ? " AM" : " PM");
    if (global_settings.battery_display || files.font[FONT_ICONS] < 0)
        set_textf(F_BAR_CLOCK, files.bar_text, "%s  %d%%", clock, battery);
    else
        set_text(F_BAR_CLOCK, files.bar_text, clock);
    if (files.font[FONT_ICONS] >= 0)
        set_text(F_BAR_BATTERY, files.bar_text,
                 (charging_state() ? charging : level)[battery * 6 / 100]);
    set_text(F_BAR_TITLE, files.bar_text, str(LANG_FIIOX5_FILES_TITLE));
}

static void set_amount(enum files_field id, uint32_t kb)
{
    if (kb < 100 * 1024)
        set_textf(id, files.bright, "%lu.%02lu MB", (unsigned long)kb / 1024,
                  (unsigned long)(kb % 1024) * 100 / 1024);
    else if (kb < 1024 * 1024)
        set_textf(id, files.bright, "%lu.%lu MB", (unsigned long)kb / 1024,
                  (unsigned long)(kb % 1024) * 10 / 1024);
    else
        set_textf(id, files.bright, "%lu.%02lu GB",
                  (unsigned long)kb / (1024 * 1024),
                  (unsigned long)(kb / 1024 % 1024) * 100 / 1024);
}

static unsigned long tenths(unsigned long kb) /* of a GB */
{
    return ((uint64_t)kb * 10 + 512 * 1024) / (1024 * 1024);
}

static bool recent(uint32_t total, long tick, long time)
{
    return total != 0 && TIME_BEFORE(current_tick, tick + time);
}

static void get_activity(struct fiiox5_files_activity *a)
{
    fiiox5_usb_files_activity(a);
    if (!files.waiting)
        return;
    /* That was the session before */
    memset(a, 0, sizeof(*a));
    a->free_clusters[0] = a->free_clusters[1] = FIIOX5_FREE_UNKNOWN;
}

static bool all_ejected(const struct fiiox5_files_activity *a)
{
    bool any = false;

    for (int i = 0; i < 2; ++i)
    {
        if (files.present[i] && !a->ejected[i])
            return false;
        any |= files.present[i];
    }
    return any;
}

/* The speed over the last second, anew ten times in it */
static void measure_speed(uint32_t kb)
{
    if (TIME_BEFORE(current_tick, files.sample_tick))
        return;
    files.sample_tick = current_tick + HZ / SPEED_SAMPLES;
    files.speed = kb - files.samples[files.next_sample];
    files.samples[files.next_sample] = kb;
    files.next_sample = (files.next_sample + 1) % SPEED_SAMPLES;
}

/* A step of a number on the screen to what it is */
static void approach(uint32_t *shown, uint32_t value, int part)
{
    if (*shown < value)
        *shown += (value - *shown + part - 1) / part;
    else
        *shown -= (*shown - value + part - 1) / part;
    if (*shown != value)
        files.moving = true;
}

static void move_numbers(const struct fiiox5_files_activity *a)
{
    if (TIME_BEFORE(current_tick, files.frame_tick))
        return;
    files.frame_tick = current_tick + FRAME_TIME;
    files.moving = false;
    approach(&files.shown_speed, files.speed, 4);
    approach(&files.shown_read, a->read_kb, 4);
    approach(&files.shown_written, a->written_kb, 4);
    for (int i = 0; i < 2; ++i)
        approach(&shown_used[i], files.cluster[i] ? used_kb(i) : 0, 6);
}

int fiiox5_usb_files_pace(void)
{
    return files.moving ? FRAME_TIME : IDLE_TIME;
}

void fiiox5_usb_files_update(void)
{
    struct fiiox5_files_activity a;

    get_activity(&a);
    bool writing = recent(a.written_kb, a.last_write, HZ);
    bool busy = writing || recent(a.read_kb, a.last_read, HZ);
    bool ejected = all_ejected(&a);
    int state = files.leaving ? LANG_FIIOX5_FILES_LEAVING :
                !a.used ? LANG_FIIOX5_FILES_WAITING :
                writing ? LANG_FIIOX5_FILES_WRITING :
                ejected ? LANG_FIIOX5_FILES_EJECTED :
                busy ? LANG_FIIOX5_FILES_READING :
                LANG_FIIOX5_FILES_READY;

    for (int i = 0; i < 2; ++i)
        if (a.free_clusters[i] != FIIOX5_FREE_UNKNOWN)
            files.free[i] = a.free_clusters[i];
    measure_speed(a.read_kb + a.written_kb);
    move_numbers(&a);

    draw_bar();
    set_text(F_STATE, files.bright, str(state));
    if (files.leaving || !a.used || (ejected && !writing))
        set_text(F_DETAIL, files.soft, "");
    else if (busy)
        set_textf(F_DETAIL, files.soft, "%lu.%lu MB/s",
                  (unsigned long)files.shown_speed / 1024,
                  (unsigned long)files.shown_speed % 1024 * 10 / 1024);
    else
        set_text(F_DETAIL, files.soft, str(LANG_USB_EJECT_BEFORE_DISCONNECT));

    for (int i = 0; i < 2; ++i)
    {
        set_used(i, false);

        bool here = files.present[i] && !a.ejected[i];
        unsigned colour = here ? files.bright : files.dim;

        set_textf(F_CARD_1 + i, colour, "TF%d", i + 1);
        unsigned long size = tenths(files.size_kb[i]);
        unsigned long used = tenths(shown_used[i]);
        if (here && files.cluster[i])
            set_textf(F_SIZE_1 + i, colour, "%lu.%lu / %lu.%lu GB",
                      used / 10, used % 10, size / 10, size % 10);
        else if (here)
            set_textf(F_SIZE_1 + i, colour, "%lu.%lu GB",
                      size / 10, size % 10);
        else
            set_text(F_SIZE_1 + i, colour,
                     str(files.present[i] ? LANG_FIIOX5_FILES_CARD_EJECTED :
                                            LANG_FIIOX5_FILES_NO_CARD));
    }
    set_mark(busy && !files.leaving ? a.last_card : -1);

    set_text(F_READ_LABEL, files.soft, str(LANG_FIIOX5_FILES_READ));
    set_text(F_WRITTEN_LABEL, files.soft, str(LANG_FIIOX5_FILES_WRITTEN));
    set_amount(F_READ, files.shown_read);
    set_amount(F_WRITTEN, files.shown_written);

    if (files.asking && TIME_AFTER(current_tick, files.ask_until))
        files.asking = false;
    if (files.leaving)
        set_text(F_HINT, files.soft, "");
    else if (files.asking)
        set_text(F_HINT, files.bright, str(LANG_FIIOX5_FILES_ASK));
    else
        set_text(F_HINT, files.soft, str(LANG_FIIOX5_FILES_EXIT));
    flush();
}

static void cache_glyphs(void)
{
    static const struct { short lang; unsigned char font; } texts[] =
    {
        { LANG_FIIOX5_FILES_TITLE, FONT_TITLE },
        { LANG_FIIOX5_FILES_WAITING, FONT_STATE },
        { LANG_FIIOX5_FILES_READY, FONT_STATE },
        { LANG_FIIOX5_FILES_READING, FONT_STATE },
        { LANG_FIIOX5_FILES_WRITING, FONT_STATE },
        { LANG_FIIOX5_FILES_EJECTED, FONT_STATE },
        { LANG_FIIOX5_FILES_LEAVING, FONT_STATE },
        { LANG_USB_EJECT_BEFORE_DISCONNECT, FONT_TEXT },
        { LANG_FIIOX5_FILES_EXIT, FONT_TEXT },
        { LANG_FIIOX5_FILES_ASK, FONT_TEXT },
        { LANG_FIIOX5_FILES_NO_CARD, FONT_TEXT },
        { LANG_FIIOX5_FILES_CARD_EJECTED, FONT_TEXT },
        { LANG_FIIOX5_FILES_READ, FONT_TEXT },
        { LANG_FIIOX5_FILES_WRITTEN, FONT_TEXT },
    };

    for (unsigned int i = 0; i < ARRAYLEN(texts); ++i)
    {
        if (files.font[texts[i].font] >= 0)
            font_getstringsize((const unsigned char *)str(texts[i].lang),
                               NULL, NULL, files.font[texts[i].font]);
        yield(); /* the USB thread has a computer waiting */
    }
    if (files.font[FONT_TEXT] >= 0)
        font_getstringsize((const unsigned char *)"0123456789.:%/ KMGBTFAPs",
                           NULL, NULL, files.font[FONT_TEXT]);
    if (files.font[FONT_ICONS] >= 0)
        font_getstringsize((const unsigned char *)"1234567·¸¹º", NULL, NULL,
                           files.font[FONT_ICONS]);
}

static unsigned theme_colour(const char *text)
{
    char word[24];
    int colour;

    strmemccpy(word, text, sizeof(word));
    if (!parse_color(SCREEN_MAIN, word, &colour))
        return LCD_WHITE;
    return dynamic_colors_resolve(colour);
}

/* The size of a card and what is free, from its first volume. That goes on
 * from the free count the computer writes. */
static void measure_card(int card)
{
    struct storage_info info;

    fiiox5_usb_files_watch(card, 0);
    files.present[card] = storage_present(card);
    if (!files.present[card])
        return;
    storage_get_info(card, &info);
    files.size_kb[card] = (uint64_t)info.num_sectors * info.sector_size / 1024;

    for (int volume = 0; volume < NUM_VOLUMES; ++volume)
    {
        sector_t size, free;

        if (volume_drive(volume) != card)
            continue;
        volume_size(volume, &size, &free);
        if (!size)
            continue;
        files.size_kb[card] = size;
        files.cluster[card] = fat_get_cluster_size(volume);
        files.free[card] = (uint64_t)free * 1024 / files.cluster[card];
        fiiox5_usb_files_watch(card, fat_get_fsinfo_sector(volume));
        break;
    }
}

static void open_screen(bool waiting)
{
    static const char * const names[NUM_FONTS] =
    {
        [FONT_TITLE] = FONT_DIR "/19-noto-sans-bold.fnt",
        [FONT_TEXT]  = FONT_DIR "/19-noto-sans.fnt",
        [FONT_STATE] = FONT_DIR "/28-noto-sans-medium.fnt",
        [FONT_ICONS] = FONT_DIR "/26x26-icons.fnt",
    };
    struct viewport vp;

    memset(&files, 0, sizeof(files));
    files.waiting = waiting;
    files.marked = -1;
    files.sample_tick = files.frame_tick = current_tick;
    if (!shown_used_valid)
        shown_used[0] = shown_used[1] = 0;
    shown_used_valid = false;
    return_wanted = false;
    for (int i = 0; i < 2; ++i)
        measure_card(i);
    for (int i = 0; i < NUM_FONTS; ++i)
        files.font[i] = font_load(names[i]);
    cache_glyphs();

    files.bright = LCD_WHITE;
    files.soft = theme_colour("vivid>85:bdbdbd");
    files.dim = LCD_RGBPACK(0xb0, 0xb0, 0xb0);

    skin_backdrop_show(sb_get_backdrop(SCREEN_MAIN));
    files.own_bar = lcd_get_backdrop() == NULL;
    lcd_scroll_stop();
    open_viewport(&vp, 0, 0, LCD_WIDTH, BAR_H);
    draw_behind(&vp);
    /* Dark text on a light bar, light on a dark one */
    unsigned bar = *FBADDR(LCD_WIDTH / 2, BAR_H / 2);
    files.bar_text = RGB_UNPACK_GREEN(bar) >= 0x80 ?
                     dynamic_colors_resolve(LCD_BLACK) : LCD_WHITE;

    open_viewport(&vp, 0, BAR_H, LCD_WIDTH, LCD_HEIGHT - BAR_H);
    lcd_clear_viewport();
    lcd_set_viewport(NULL);
    for (int i = 0; i < 2; ++i)
        set_used(i, true);
    dirty(0, LCD_HEIGHT);
    fiiox5_usb_files_update();
}

/* Before the cards are handed over */
void fiiox5_usb_files_open(void)
{
    open_screen(false);
}

/* With the cards back and the fonts enabled again */
void fiiox5_usb_files_close(void)
{
    for (int i = 0; i < NUM_FONTS; ++i)
        if (files.font[i] >= 0)
            font_unload(files.font[i]);
    lcd_set_viewport(NULL);
    skin_backdrop_show(-1);
}

/* Takes the cards back with the cable still in. Asks first if the computer
 * wrote a moment ago and did not eject them. */
void fiiox5_usb_files_back(void)
{
    struct fiiox5_files_activity a;

    if (files.leaving)
        return;
    get_activity(&a);
    if (!files.asking && !all_ejected(&a) &&
        recent(a.written_kb, a.last_write, WRITE_PENDING))
    {
        files.asking = true;
        files.ask_until = current_tick + ASK_TIME;
    }
    else
    {
        files.leaving = return_wanted = true;
        global_settings.usb_mode = USB_MODE_CHARGE;
        usb_set_mode(USB_MODE_CHARGE);
    }
    fiiox5_usb_files_update();
}

/* Files was chosen: the player leaves the bus and the computer finds it again,
 * which takes a second or two. Shows the screen meanwhile. Returns whether
 * the computer came and had the cards. */
static bool wait_for_computer(void)
{
    long end = current_tick + WAIT_TIME;
    bool done = false;
    bool attached = false;

    backlight_on();
    transition_begin(TRANSITION_FORWARD);
    transition_below(BAR_H);
    viewportmanager_theme_enable(SCREEN_MAIN, false, NULL);
    open_screen(true);
    transition_run();
    while (!done && TIME_BEFORE(current_tick, end))
    {
        int button = button_get_w_tmo(fiiox5_usb_files_pace());

        fiiox5_usb_files_update();
        switch (button)
        {
        case BUTTON_BACK|BUTTON_REL:
            fiiox5_usb_files_back();
            done = true;
            break;
        case SYS_USB_CONNECTED:
        case SYS_POWEROFF:
        case SYS_REBOOT:
            /* These have screens of their own. The theme stays off, or the
             * menu would show for a moment. */
            fiiox5_usb_files_close();
            shown_used_valid = true;
            attached = default_event_handler(button) == SYS_USB_CONNECTED;
            viewportmanager_theme_undo(SCREEN_MAIN, false);
            return attached;
        case SYS_TIMEOUT:
            break;
        default:
            if (button & SYS_EVENT)
                default_event_handler(button);
            break;
        }
    }
    fiiox5_usb_files_close();
    transition_begin(TRANSITION_BACK);
    transition_below(BAR_H);
    viewportmanager_theme_undo(SCREEN_MAIN, false);
    fiiox5_usb_files_return();
    return false;
}

/* The screen of a mode just taken, and that of the mode chosen there. Returns
 * whether a computer had the cards, after which the menus are new. */
bool fiiox5_usb_mode_screen(void)
{
    if (usb_get_mode() == USB_MODE_DAC)
        fiiox5_usb_dac_screen();
    return usb_get_mode() == USB_MODE_MASS_STORAGE && wait_for_computer();
}

/* Back to the mode before Files, once nothing needs the cards any more. */
void fiiox5_usb_files_return(void)
{
    static bool returning;

    /* From Files chosen on the DAC screen below: the loop there goes on,
     * rather than one more on the stack each time */
    if (returning)
        return;
    returning = true;
    while (return_wanted)
    {
        return_wanted = false;
        if (return_mode == USB_MODE_DAC)
            audio_stop();
        global_settings.usb_mode = return_mode;
        usb_set_mode(return_mode);
        settings_save();
        fiiox5_usb_mode_screen();
    }
    returning = false;
}

#endif /* FIIO_X5_USB_MODE_SELECTOR */
