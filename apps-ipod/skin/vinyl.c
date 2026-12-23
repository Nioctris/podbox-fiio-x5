/***************************************************************************
 * A turning record for the player, with the cover as its label and an arm
 * that follows the track.
 *
 * Grooves look the same at any angle and the light on them stands still, so
 * only the label is turned. The rest is drawn once, with whatever the skin
 * put under it, and kept as the base every frame starts from.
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
#include "lcd.h"
#include "lcd-slide.h"
#include "backlight.h"
#include "audio.h"
#include "metadata.h"
#include "settings.h"
#include "fixedpoint.h"
#include "draw/screen_access.h"
#include "skin_albumart_color.h"
#include "vinyl.h"
#if defined(FIIO_X5) && !defined(SIMULATOR)
#include "lag-fiio_x5.h"
#define LAG_STAGE_TIMES
#endif

/* The part of the screen it takes; all else is relative to this */
#define LEFT        44
#define TOP         8
#define WIDTH       320
#define HEIGHT      260
#define DISC_WIDTH  266     /* with its shadow */
#define CX          132
#define CY          128
#define RADIUS      127
#define LABEL       82
#define SPINDLE     4
#define COVER       168     /* what the skin asks for; a little over LABEL */
#define MAX_EDGE    1600

/* Angles of the arm are sixteenths of a degree, clockwise from the right */
#define DEG(d)      ((int)((d) * 16))
#define PIVOT_X     290
#define PIVOT_Y     74
#define ARM         140     /* to the needle */
#define ARM_REST    DEG(101)
#define ARM_FIRST   DEG(117)    /* 118 pixels from the middle */
#define ARM_LAST    DEG(128.5)  /* 90 */
#define BOX_X       186
#define BOX_Y       26
#define BOX_WIDTH   (WIDTH - BOX_X)
#define BOX_HEIGHT  206
#define SHADOW_MAX  8

/* 33 1/3 turns a minute, in 2^32ths for each of the panel's 62 scans */
#define TURN        ((uint32_t)((1ull << 32) * 100 / (180 * 62)))
#define FULL_SPEED  256

static fb_data base[HEIGHT][WIDTH];
static fb_data cover[COVER][COVER];
static unsigned char disc_shade[HEIGHT][DISC_WIDTH];
static unsigned char disc_alpha[HEIGHT][DISC_WIDTH];
static unsigned char half_width[2 * LABEL + 1];
/* Where the label shows the base through: its edge and the spindle */
static struct { short x, y; unsigned char alpha; } edge[MAX_EDGE];
static int edges;
/* The arm at arm_drawn, and the columns it takes in each row */
static unsigned char arm_alpha[BOX_HEIGHT][BOX_WIDTH];
static unsigned char arm_shade[BOX_HEIGHT][BOX_WIDTH];
static short arm_from[BOX_HEIGHT], arm_to[BOX_HEIGHT];

static uint32_t angle;
static int speed;               /* up to FULL_SPEED */
static int arm = ARM_REST, arm_drawn = -1;
static int lift = SHADOW_MAX;   /* how far its shadow falls */
static unsigned int last_scan;
static bool ready, whole;
static bool holding;            /* the updates of others */

static unsigned int root(unsigned int n)
{
    unsigned int r = 0;

    for (unsigned int bit = 1u << 30; bit; bit >>= 2)
    {
        if (n >= r + bit)
        {
            n -= r + bit;
            r = (r >> 1) + bit;
        }
        else
            r >>= 1;
    }
    return r;
}

static inline fb_data mix(fb_data under, int shade, int alpha)
{
    int k = 255 - alpha;

    return FB_RGBPACK((FB_UNPACK_RED(under) * k + shade * alpha) / 255,
                      (FB_UNPACK_GREEN(under) * k + shade * alpha) / 255,
                      (FB_UNPACK_BLUE(under) * k + shade * alpha) / 255);
}

/* The record without its label. Distances are in sixteenths of a pixel. */
static void make_disc(void)
{
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < DISC_WIDTH; x++)
        {
            int dx = x - CX, dy = y - CY;
            int d2 = dx * dx + dy * dy;
            int r = root(d2 * 256);
            int shade = 0, alpha = 0;

            if (r <= SPINDLE * 16 + 8)
            {
                /* a metal pin, lit from the upper left */
                shade = 150 - (dx + dy) * 14;
                alpha = 255;
            }
            else if (r < RADIUS * 16 + 16)
            {
                /* Light lies across the grooves in two wedges */
                int a = (dx * 5 - dy * 8), b = (dx * 9 + dy * 3);
                int c = (a * a / 89) * 256 / d2;
                int d = (b * b / 90) * 256 / d2;

                c = c * c >> 8; c = c * c >> 8;
                int wide = c;
                c = c * c >> 8; c = c * c >> 8;
                d = d * d >> 8; d = d * d >> 8; d = d * d >> 8;

                int light = c * 92 + wide * 26 + d * 30;
                int ring = r / 12;      /* a groove and a bit */

                if (r > (RADIUS - 3) * 16)          /* the rim */
                    shade = 34 + (light >> 9);
                else if (r < (LABEL + 4) * 16)      /* before the label */
                    shade = 12 + (light >> 10);
                else
                {
                    int gap = MIN(MIN(abs(r - 97 * 16), abs(r - 106 * 16)),
                                  abs(r - 116 * 16));
                    int rough = (ring * 73 ^ ring * 29 >> 2) & 15;

                    shade = 17 + rough / 3 + (light * (20 + rough) >> 13);
                    if (gap < 18)       /* between two songs */
                        shade = shade * (10 + gap / 3) >> 4;
                }
                alpha = 255 - MAX(0, MIN(255, (r - RADIUS * 16) * 16));
                if (alpha < 255)
                {
                    /* the shadow goes on under the edge */
                    shade = shade * alpha / 255;
                    alpha = MAX(alpha, 110);
                }
            }
            else if (r < (RADIUS + 6) * 16)
                alpha = ((RADIUS + 6) * 16 - r) * 110 / (5 * 16);
            disc_shade[y][x] = MAX(0, MIN(255, shade));
            disc_alpha[y][x] = alpha;
        }

    edges = 0;
    for (int y = -LABEL; y <= LABEL; y++)
    {
        int half = root(LABEL * LABEL + LABEL - y * y);

        half_width[y + LABEL] = half;
        for (int x = -half; x <= half; x++)
        {
            int r = root((x * x + y * y) * 256);
            int a = r > (LABEL - 1) * 16 ? (r - (LABEL - 1) * 16) * 11 :
                    r < (SPINDLE + 1) * 16 ? ((SPINDLE + 1) * 16 - r) * 16 : 0;

            if (a > 0 && edges < MAX_EDGE)
            {
                edge[edges].x = x;
                edge[edges].y = y;
                edge[edges++].alpha = MIN(a, 255);
            }
        }
    }
}

/* Two pixels' worth of RGB565 fields apart from each other, to weigh all
 * three at once */
#define SPREAD(p)   (((p) | (uint32_t)(p) << 16) & 0x07e0f81f)
#define LERP(a, b, k) \
    (((a) + ((((b) - (a)) * (k)) >> 5)) & 0x07e0f81f)

static inline fb_data sample(const fb_data *p, int stride, int u, int v)
{
    int fu = u >> 11 & 31, fv = v >> 11 & 31;
    uint32_t a = SPREAD(p[0]), b = SPREAD(p[1]);
    uint32_t c = SPREAD(p[stride]), d = SPREAD(p[stride + 1]);

    a = LERP(a, b, fu);
    c = LERP(c, d, fu);
    a = LERP(a, c, fv);
    return a | a >> 16;
}

/* The middle of the picture, filling the label whatever its shape */
static void take_cover(const fb_data *pixels, int width, int height)
{
    int side = MIN(width, height);
    int by = ((side - 1) << 16) / COVER;
    int x0 = (width - side) / 2, y0 = (height - side) / 2;

    for (int y = 0; y < COVER; y++)
    {
        int v = y * by;
        const fb_data *row = pixels + (y0 + (v >> 16)) * width + x0;

        for (int x = 0; x < COVER; x++)
            cover[y][x] = sample(row + (x * by >> 16), width, x * by, v);
    }
}

/* A paper label for a track without a cover: a band and two lines of print,
 * so that it can be seen turning */
static void make_cover(void)
{
    unsigned int dominant, paper, ink = LCD_RGBPACK(250, 240, 220);

    if (!dynamic_colors_roles(&dominant, &paper))
        paper = LCD_RGBPACK(196, 84, 48);
    for (int y = 0; y < COVER; y++)
        for (int x = 0; x < COVER; x++)
        {
            int dx = x - COVER / 2, dy = y - COVER / 2;
            /* the band's edges are soft, in sixteenths of a pixel */
            int off = abs((int)root((dx * dx + dy * dy) * 256) - 73 * 16);
            int k = MAX(0, MIN(32, (28 - off) * 2));
            bool print = (dy >= -44 && dy < -36 && abs(dx) < 34)
                || (dy >= -29 && dy < -25 && abs(dx) < 22)
                || (dy >= 34 && dy < 37 && abs(dx) < 40);

            uint32_t under = SPREAD(FB_SCALARPACK(paper));
            uint32_t over = SPREAD(FB_SCALARPACK(ink));

            under = LERP(under, over, print ? 32 : k);
            cover[y][x] = under | under >> 16;
        }
}

/* A rod between two points along a direction, all in sixteenths */
static void rod(int x0, int y0, int ux, int uy, int from, int to, int half,
                int light)
{
    int xa = x0 + (ux * from >> 14), xb = x0 + (ux * to >> 14);
    int ya = y0 + (uy * from >> 14), yb = y0 + (uy * to >> 14);
    int left = MAX((MIN(xa, xb) - half) / 16 - 1, 0);
    int right = MIN((MAX(xa, xb) + half) / 16 + 1, BOX_WIDTH - 1);
    int top = MAX((MIN(ya, yb) - half) / 16 - 1, 0);
    int bottom = MIN((MAX(ya, yb) + half) / 16 + 1, BOX_HEIGHT - 1);

    for (int y = top; y <= bottom; y++)
        for (int x = left; x <= right; x++)
        {
            int px = x * 16 - x0, py = y * 16 - y0;
            int along = (px * ux + py * uy) >> 14;
            int across = (px * uy - py * ux) >> 14;
            int over = MAX(MAX(from - along, along - to), abs(across) - half);

            if (over >= 8)
                continue;

            int a = over <= -8 ? 255 : (8 - over) * 16 - 1;
            int shade = light + across * 60 / half;

            arm_shade[y][x] = (arm_shade[y][x] * (255 - a) + shade * a) / 255;
            arm_alpha[y][x] = MAX(arm_alpha[y][x], a);
            arm_from[y] = MIN(arm_from[y], x);
            arm_to[y] = MAX(arm_to[y], x + 1);
        }
}

static void make_arm(void)
{
    const uint32_t degree = 0x100000000ull / 5760;
    const int x0 = (PIVOT_X - BOX_X) * 16, y0 = (PIVOT_Y - BOX_Y) * 16;
    long c, s = fp_sincos(arm * degree, &c);
    int ux = c >> 17, uy = s >> 17;

    memset(arm_alpha, 0, sizeof(arm_alpha));
    memset(arm_shade, 0, sizeof(arm_shade));
    for (int y = 0; y < BOX_HEIGHT; y++)
    {
        arm_from[y] = BOX_WIDTH;
        arm_to[y] = 0;
    }
    rod(x0, y0, ux, uy, -34 * 16, -16 * 16, 8 * 16, 110);       /* weight */
    rod(x0, y0, ux, uy, -16 * 16, (ARM - 18) * 16, 40, 190);    /* tube */
    /* the head, turned towards the middle */
    int hx = x0 + (ux * ((ARM - 20) * 16) >> 14);
    int hy = y0 + (uy * ((ARM - 20) * 16) >> 14);

    s = fp_sincos((arm + DEG(20)) * degree, &c);
    rod(hx, hy, c >> 17, s >> 17, 0, 24 * 16, 5 * 16 + 8, 80);
    rod(hx, hy, c >> 17, s >> 17, 2 * 16, 5 * 16, 4 * 16, 200);
    rod(x0, y0, ux, uy, -9 * 16, 9 * 16, 9 * 16, 140);          /* pivot */
    arm_drawn = arm;
}

/* Puts the moving parts into a buffer that has the rest, from row `first`. */
static void draw_moving(fb_data *fb, int stride, int first)
{
    long c, s = fp_sincos(angle, &c);
    const int cs = c >> 15, sn = s >> 15;
    int reach = lift + 1;

#define AT(x, y) fb[(y) * stride + (x)]
    /* The arm's old place. It may have moved by a few pixels. */
    for (int y = MAX(first, BOX_Y); y < MIN(BOX_Y + BOX_HEIGHT + SHADOW_MAX + 1, HEIGHT); y++)
        memcpy(&AT(BOX_X, y), &base[y][BOX_X], BOX_WIDTH * sizeof(fb_data));

    for (int y = MAX(-LABEL, first - CY); y <= LABEL; y++)
    {
        int half = half_width[y + LABEL];
        int u = -half * cs + y * sn + (COVER / 2 << 16);
        int v = half * sn + y * cs + (COVER / 2 << 16);
        fb_data *to = &AT(CX - half, CY + y), *end = to + 2 * half + 1;

        while (to < end)
        {
            *to++ = sample(&cover[v >> 16][u >> 16], COVER, u, v);
            u += cs;
            v -= sn;
        }
    }
    for (int i = 0; i < edges; i++)
    {
        int x = CX + edge[i].x, y = CY + edge[i].y;

        if (y >= first)
        {
            uint32_t a = SPREAD(AT(x, y)), b = SPREAD(base[y][x]);

            a = LERP(a, b, (edge[i].alpha + 1) >> 3);
            AT(x, y) = a | a >> 16;
        }
    }

    for (int row = 0; row < BOX_HEIGHT; row++)
    {
        int y = BOX_Y + row + reach;

        if (y >= first && y < HEIGHT)
            for (int x = arm_from[row]; x < arm_to[row]; x++)
                if (arm_alpha[row][x] && BOX_X + x + reach / 2 < WIDTH)
                {
                    fb_data *p = &AT(BOX_X + x + reach / 2, y);

                    *p = mix(*p, 0, arm_alpha[row][x] * (14 - reach) / 32);
                }
    }
    for (int row = MAX(0, first - BOX_Y); row < BOX_HEIGHT; row++)
        for (int x = arm_from[row]; x < arm_to[row]; x++)
            if (arm_alpha[row][x])
            {
                fb_data *p = &AT(BOX_X + x, BOX_Y + row);

                *p = mix(*p, arm_shade[row][x], arm_alpha[row][x]);
            }
#undef AT
}

void vinyl_draw(struct screen *display, const fb_data *pixels,
                int width, int height)
{
    static const unsigned char bayer[4][4] = {
        { 0, 4, 1, 5 }, { 6, 2, 7, 3 }, { 1, 5, 0, 4 }, { 7, 3, 6, 2 },
    };
    struct frame_buffer_t *buffer = (*display->current_viewport)->buffer;
    fb_data *fb = buffer->get_address_fn(LEFT, TOP);
    int stride = buffer->stride;

    if (!half_width[LABEL])
        make_disc();
    if (pixels && width > 1 && height > 1)
        take_cover(pixels, width, height);
    else
        make_cover();
    if (arm_drawn != arm)
        make_arm();

    for (int y = 0; y < HEIGHT; y++)
    {
        memcpy(base[y], fb + y * stride, sizeof(base[y]));
        for (int x = 0; x < DISC_WIDTH; x++)
        {
            int a = disc_alpha[y][x];

            if (a == 255)
            {
                int shade = MIN(disc_shade[y][x] + bayer[y & 3][x & 3], 255);

                base[y][x] = FB_RGBPACK(shade, MIN(disc_shade[y][x] +
                                        bayer[y & 3][x & 3] / 2, 255), shade);
            }
            else if (a)
                /* the shade has its alpha in it already */
                base[y][x] = FB_RGBPACK(
                    FB_UNPACK_RED(base[y][x]) * (255 - a) / 255 + disc_shade[y][x],
                    FB_UNPACK_GREEN(base[y][x]) * (255 - a) / 255 + disc_shade[y][x],
                    FB_UNPACK_BLUE(base[y][x]) * (255 - a) / 255 + disc_shade[y][x]);
        }
    }
    /* What the arm stands on */
    for (int y = -18; y <= 18; y++)
        for (int x = -18; x <= 18; x++)
        {
            int r = root((x * x + y * y) * 256);
            int a = MIN(255, (18 * 16 - r) * 16);

            if (a > 0)
            {
                fb_data *p = &base[PIVOT_Y + y][PIVOT_X + x];

                *p = mix(*p, r > 16 * 16 ? 96 - (x + y) * 2 : 46 - (x + y), a);
            }
        }

    for (int y = 0; y < HEIGHT; y++)
        memcpy(fb + y * stride, base[y], sizeof(base[y]));
    draw_moving(fb, stride, 0);
    whole = true;
    ready = true;
}

static bool playing(void)
{
    return (audio_status() & (AUDIO_STATUS_PLAY | AUDIO_STATUS_PAUSE))
           == AUDIO_STATUS_PLAY;
}

static int arm_target(void)
{
    const struct mp3entry *id3 = playing() ? audio_current_track() : NULL;

    if (!id3)
        return ARM_REST;
    if (id3->length < 1000)
        return ARM_FIRST;
    return ARM_FIRST + (int)(MIN(id3->elapsed, id3->length) / 1000
                             * (ARM_LAST - ARM_FIRST) / (id3->length / 1000));
}

bool vinyl_moving(void)
{
    return ready && lcd_active() && is_backlight_on(true)
           && (playing() || speed > 0 || arm != ARM_REST);
}

void vinyl_step(void)
{
#ifdef LAG_STAGE_TIMES
    static unsigned long sent;

    if (holding)
        fiiox5_lag_stage(LAG_REST, USEC_TIMER - sent);
#endif
    lcd_anim_wait(last_scan);

    unsigned int now = lcd_anim_clock();
    int scans = MIN(now - last_scan, 4u);
    int target = arm_target();
    int first = 0;

    /* A hold of somebody else's is a transition's */
    if (!ready || !scans || (!holding && lcd_updates_held()))
    {
        /* last_scan stays behind, so the next wait would not sleep */
        sleep(0);
        return;
    }
    last_scan = now;
    for (; scans > 0; scans--)
    {
        int away = target - arm;

        speed = playing() ? MIN(speed + 6, FULL_SPEED) : MAX(speed - 4, 0);
        angle += (TURN / FULL_SPEED) * speed;
        /* Up while it travels, down on the record */
        if (abs(away) > 4 || target == ARM_REST)
            lift = MIN(lift + 1, SHADOW_MAX);
        else
            lift = MAX(lift - 1, 1);
        if (away)
            arm += abs(away) < 14 ? (away > 0 ? 1 : -1) : away / 14;
        whole |= lift != SHADOW_MAX && lift != 1;
    }
    if (arm != arm_drawn)
    {
        make_arm();
        whole = true;
    }

    /* The volume bar lies over the top for its three seconds */
    if (global_status.last_volume_change
        && TIME_BEFORE(current_tick, global_status.last_volume_change
                                     + 3 * HZ + HZ / 3))
        first = 36 - TOP;
#ifdef LAG_STAGE_TIMES
    unsigned long before = USEC_TIMER;
#endif
    draw_moving(FBADDR(LEFT, TOP), LCD_WIDTH, first);
#ifdef LAG_STAGE_TIMES
    unsigned long drawn = USEC_TIMER;

    fiiox5_lag_stage(LAG_DRAW, drawn - before);
#endif
    if (!holding)
    {
        lcd_hold_updates(HZ / 10);
        holding = true;
    }
    /* Two rectangles go out as one picture, see vinyl_rest() */
    lcd_update_rect(LEFT + CX - LABEL, TOP + CY - LABEL,
                    2 * LABEL + 1, 2 * LABEL + 1);
    if (whole)
        lcd_update_rect(LEFT + BOX_X, TOP + BOX_Y,
                        BOX_WIDTH, BOX_HEIGHT + SHADOW_MAX + 1);
    whole = first != 0;
    lcd_release_updates();
    lcd_hold_updates(HZ / 10);
#ifdef LAG_STAGE_TIMES
    sent = USEC_TIMER;
    fiiox5_lag_stage(LAG_SEND, sent - drawn);
#endif
}

void vinyl_rest(void)
{
    if (holding)
    {
        holding = false;
        lcd_release_updates();
    }
}
#endif /* HAVE_LIST_ANIMATION */
