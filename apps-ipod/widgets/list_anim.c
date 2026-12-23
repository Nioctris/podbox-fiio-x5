/***************************************************************************
 * Smooth movement of a skinned list: the rows glide to their new place and
 * the selection bar to its row.
 *
 * A list is still drawn once for each step, by its skin. The rows are then
 * taken from the framebuffer, without the background, and every frame of the
 * movement is put together from those pixels, so a frame costs a copy and the
 * background, often a cover, stays where it is. The bar is drawn apart from
 * the rows: a skin labels its viewports as the rows' with "Bar" added.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/
#include "config.h"
#ifdef HAVE_LIST_ANIMATION
#include <stdlib.h>
#include <string.h>
#include "system.h"
#include "kernel.h"
#include "button.h"
#include "lcd.h"
#include "lcd-slide.h"
#include "draw/screen_access.h"
#include "list.h"
#include "list_anim.h"

#define STRIP_HEIGHT (LCD_HEIGHT * 2)   /* the rows in view and as many again */
#define BAR_WIDTH    16
#define BAR_HEIGHT   96
#define CLEAR        ((fb_data)0x0821)  /* no row pixel here */
#define NOT_CLEAR    ((fb_data)0x0841)

static fb_data background[LCD_HEIGHT][LCD_WIDTH];
/* Rows by their distance from the top of item 0, modulo the height */
static fb_data strip[STRIP_HEIGHT][LCD_WIDTH];
static int strip_line[STRIP_HEIGHT];
static fb_data bar_image[BAR_HEIGHT][BAR_WIDTH];

/* Of the last draw */
static struct viewport area;
static int row_height, rows_top, rows_shown;
static int bar_x, bar_width;
static bool captured, moving;

/* The movement, if any. Positions are pixels from item 0, 24.8. */
static struct
{
    struct gui_synclist *list;
    int view, bar;
    unsigned int tick;
    int drawn_view, drawn_bar;  /* in pixels; -1 before the first frame */
} anim;

#ifdef SIMULATOR
unsigned int lcd_anim_clock(void)
{
    return (unsigned long)current_tick * 62 / HZ;
}

void lcd_anim_wait(unsigned int scan)
{
    (void)scan;
    sleep(0);
}
#endif

void list_anim_background(const struct viewport *vp)
{
    captured = false;
    area = *vp;
    for (int y = 0; y < area.height; y++)
        memcpy(background[y], FBADDR(area.x, area.y + y),
               area.width * sizeof(fb_data));
}

void list_anim_rows(struct gui_synclist *list, int top, int height, int count)
{
    int line = list->start_item[SCREEN_MAIN] * height;

    if (!moving)
    {
        anim.list = NULL;
        for (int i = 0; i < STRIP_HEIGHT; i++)
            strip_line[i] = -1;
    }
    row_height = height;
    rows_top = top;
    rows_shown = MIN(count * height, area.height - top);
    for (int y = 0; y < rows_shown; y++, line++)
    {
        const fb_data *from = FBADDR(area.x, area.y + top + y);
        const fb_data *back = background[top + y];
        fb_data *to = strip[line % STRIP_HEIGHT];

        strip_line[line % STRIP_HEIGHT] = line;
        for (int x = 0; x < area.width; x++)
            to[x] = from[x] == back[x] ? CLEAR :
                    from[x] == CLEAR ? NOT_CLEAR : from[x];
    }
    bar_width = 0;
    captured = true;
}

/* Before the bar is drawn on its row, for list_anim_bar() to find it */
void list_anim_clear_row(int top)
{
    if (!moving)
        return;
    for (int y = top; y < top + row_height && y < area.height; y++)
        memcpy(FBADDR(area.x, area.y + y), background[y],
               area.width * sizeof(fb_data));
}

void list_anim_bar(int top)
{
    int left = area.width, right = 0;
    int height = MIN(row_height, area.height - top);

    if (!moving || height > BAR_HEIGHT)
        return;
    for (int y = top; y < top + height; y++)
    {
        const fb_data *from = FBADDR(area.x, area.y + y);

        for (int x = 0; x < area.width; x++)
        {
            if (from[x] != background[y][x])
            {
                left = MIN(left, x);
                right = MAX(right, x + 1);
            }
        }
    }
    if (right <= left || right - left > BAR_WIDTH)
        return;
    bar_x = left;
    bar_width = right - left;
    for (int y = 0; y < height; y++)
    {
        const fb_data *from = FBADDR(area.x + left, area.y + top + y);

        for (int x = 0; x < bar_width; x++)
            bar_image[y][x] = from[x] == background[top + y][left + x] ? CLEAR :
                              from[x] == CLEAR ? NOT_CLEAR : from[x];
    }
}

/* Put the columns from x on together, with the list `view` pixels in. */
static void compose(int view, int bar, int x0, int x1)
{
    for (int y = 0; y < rows_shown; y++)
    {
        int line = view + y;
        fb_data *to = FBADDR(area.x, area.y + rows_top + y);
        const fb_data *back = background[rows_top + y];
        const fb_data *row = strip[line % STRIP_HEIGHT];

        if (strip_line[line % STRIP_HEIGHT] != line)
            memcpy(to + x0, back + x0, (x1 - x0) * sizeof(*to));
        else
            for (int x = x0; x < x1; x++)
                to[x] = row[x] == CLEAR ? back[x] : row[x];

        if (bar_width && line >= bar && line < bar + row_height)
        {
            row = bar_image[line - bar];
            for (int x = 0; x < bar_width; x++)
                if (row[x] != CLEAR)
                    to[bar_x + x] = row[x];
        }
    }
}

static void show(struct screen *display, int view, int bar)
{
    if (view == anim.drawn_view && bar == anim.drawn_bar)
        return;
    if (anim.drawn_view < 0)
    {
        compose(view, bar, 0, area.width);
        list_flush(display, &area);
    }
    else if (view != anim.drawn_view)
    {
        compose(view, bar, 0, area.width);
        display->update_rect(area.x, area.y + rows_top, area.width, rows_shown);
    }
    else if (bar_width)
    {
        int top = MAX(0, MIN(bar, anim.drawn_bar) - view);
        int end = MIN(rows_shown, MAX(bar, anim.drawn_bar) + row_height - view);

        compose(view, bar, bar_x, bar_x + bar_width);
        if (end > top)
            display->update_rect(area.x + bar_x, area.y + rows_top + top,
                                 bar_width, end - top);
    }
    anim.drawn_view = view;
    anim.drawn_bar = bar;
}

/* Cover a quarter of the way in each scan of the panel, at least 0.4 pixels. */
static int step(int from, int to, int ticks)
{
    while (ticks-- > 0 && from != to)
    {
        int by = (to - from) / 4;

        if (abs(by) < 102)
            by = to > from ? MIN(102, to - from) : MAX(-102, to - from);
        from += by;
    }
    return from;
}

/* Move until the list has arrived or a button needs attention. */
static void run(struct gui_synclist *list)
{
    struct screen *display = &screens[SCREEN_MAIN];
    const int view = (list->start_item[SCREEN_MAIN] * row_height) << 8;
    const int bar = (list->selected_item * row_height) << 8;
    struct viewport *last = display->set_viewport(NULL);

    while (1)
    {
        unsigned int now = lcd_anim_clock();
        int ticks = MIN(now - anim.tick, 3u);

        if (ticks > 0)
        {
            anim.tick = now;
            anim.view = step(anim.view, view, ticks);
            anim.bar = step(anim.bar, bar, ticks);
            if (abs(anim.view - view) < 256 && abs(anim.bar - bar) < 256)
            {
                show(display, view >> 8, bar >> 8);
                anim.list = NULL;
                break;
            }
            show(display, anim.view >> 8, anim.bar >> 8);
        }
        if (button_queue_count() > 0)
            break;
#ifdef SIMULATOR
        sleep(1);
#else
        yield(); /* a scan takes 16 ms, sleep(1) could miss its end */
#endif
    }
    display->set_viewport(last);
}

/* Draw a new selection, gliding there from the given old position. */
void list_anim_draw(struct gui_synclist *list, int start, int selected)
{
    int limit;

    if (!captured || !skinlist_can_animate(list)
        || gui_synclist_flush_inhibited())
    {
        gui_synclist_draw(list);
        return;
    }
    if (anim.list != list)
    {
        anim.list = list;
        anim.view = (start * row_height) << 8;
        anim.bar = (selected * row_height) << 8;
        anim.tick = lcd_anim_clock() - 1; /* move at once */
    }
    /* Wrapping around or falling far behind the wheel: do not fly there. */
    limit = (rows_shown + row_height) << 8;
    if (abs(((list->start_item[SCREEN_MAIN] * row_height) << 8) - anim.view)
            > limit
        || abs(((list->selected_item * row_height) << 8) - anim.bar) > limit)
    {
        gui_synclist_draw(list);
        return;
    }

    struct viewport before = area;
    int height = row_height;

    moving = true;
    gui_synclist_draw(list);
    moving = false;
    if (!captured || height != row_height || before.x != area.x
        || before.y != area.y || before.width != area.width
        || before.height != area.height)
    {
        gui_synclist_draw(list); /* laid out anew meanwhile */
        return;
    }
    anim.drawn_view = -1;
    run(list);
}

bool list_anim_moving(void)
{
    return moving;
}

/* A button cut the movement short: finish it, or skip to its end. */
void list_anim_finish(struct gui_synclist *list, bool skip)
{
    if (anim.list != list || !captured)
        return;
    if (skip)
        gui_synclist_draw(list);
    else
        run(list);
}
#endif /* HAVE_LIST_ANIMATION */
