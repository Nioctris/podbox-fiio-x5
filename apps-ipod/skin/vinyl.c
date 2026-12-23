/***************************************************************************
 * A turning record for the player, with the cover as its label and an arm
 * that follows the track.
 *
 * Grooves look the same at any angle and the light on them stands still, so
 * only the label is turned, and a little dust. The rest is drawn once, with
 * whatever the skin put under it, and kept as the base every frame starts
 * from. The gaps are those between the songs of the album, so the needle
 * stands where the song is on it.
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
#include "metadata/cuesheet.h"
#include "database/tagcache.h"
#include "settings.h"
#include "fixedpoint.h"
#include "string-extra.h"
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
#define HEAD        120     /* where the head begins, turned by HEAD_TURN */
#define HEAD_TURN   DEG(20)
#define NEEDLE      20      /* along the head */
#define ARM_REST    DEG(101)
#define ARM_FIRST   DEG(113.5)  /* the needle 119 pixels from the middle */
#define ARM_LAST    DEG(126)    /* 89 */
#define BOX_X       186
#define BOX_Y       26
#define BOX_WIDTH   (WIDTH - BOX_X)
#define BOX_HEIGHT  206
#define SHADOW_MAX  8

/* 33 1/3 turns a minute, in 2^32ths for each of the panel's 62 scans */
#define TURN        ((uint32_t)((1ull << 32) * 100 / (180 * 62)))
#define FULL_SPEED  256

#define MAX_SONGS   30      /* on a disc; more have no room for gaps */
#define LIGHTS      3       /* strengths of the light on the label */

static fb_data base[HEIGHT][WIDTH];
/* With the colours' fields apart already, see SPREAD() */
static uint32_t cover[COVER][COVER];
static unsigned char disc_shade[HEIGHT][DISC_WIDTH];
static unsigned char disc_alpha[HEIGHT][DISC_WIDTH];
static unsigned char half_width[2 * LABEL + 1];
/* Where the label shows the base through: its edge and the spindle */
static struct { short x, y; unsigned char alpha; } edge[MAX_EDGE];
static int edges;
/* How the light changes the label: a pixel keeps (32 - low - high) / 32 of
 * itself and gets low / 32 of white, high and low being the byte's halves */
static unsigned char label_light[LIGHTS][2 * LABEL + 1][2 * LABEL + 1];
static struct light { uint32_t keep, add; } light_table[256];
/* The gaps, as the angles of the arm over them */
static short gap_arm[MAX_SONGS];
static int gaps = -1;           /* not known yet */
/* The disc the song is on. No album_length: the arm crosses with the song. */
static char song_path[MAX_PATH];
static unsigned long song_start, album_length;
static bool from_cue;           /* the gaps are those of the song's cuesheet */
static bool disc_made;
/* What lies on the grooves and turns with them: pixels from the middle,
 * angle in 2^32ths, brightness */
static const struct { unsigned char r, light; uint32_t at; } dust[] = {
    { 94, 60, 0x20000000 }, { 113, 75, 0x9c000000 },
    /* a hair, of a few dots */
    { 104, 26, 0xe0000000 }, { 104, 30, 0xe0a00000 }, { 105, 32, 0xe1400000 },
    { 105, 34, 0xe1e00000 }, { 106, 34, 0xe2800000 }, { 106, 34, 0xe3200000 },
    { 106, 32, 0xe3c00000 }, { 106, 30, 0xe4600000 }, { 106, 26, 0xe5000000 },
};
/* The dots of each mark, which are redrawn together */
static const unsigned char dust_from[] = { 0, 1, 2, ARRAYLEN(dust) };
#define MARKS       ((int)ARRAYLEN(dust_from) - 1)
struct area { short left, top, right, bottom; };
static struct area mark_was[MARKS];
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

/* How far from the middle the needle is, in sixteenths of a pixel */
static int needle_radius(int arm_angle)
{
    const uint32_t degree = 0x100000000ull / 5760;
    long c, s = fp_sincos(arm_angle * degree, &c);
    int x = (PIVOT_X - CX) * 16 + ((c >> 17) * HEAD * 16 >> 14);
    int y = (PIVOT_Y - CY) * 16 + ((s >> 17) * HEAD * 16 >> 14);

    s = fp_sincos((arm_angle + HEAD_TURN) * degree, &c);
    x += (c >> 17) * NEEDLE * 16 >> 14;
    y += (s >> 17) * NEEDLE * 16 >> 14;
    return root(x * x + y * y);
}

/* The songs of the disc that is playing, from the cuesheet of an album in one
 * file, else from the library in memory. With none of it the gaps are three and the arm crosses the record with the song. */
static void find_album(const struct mp3entry *id3)
{
    static struct { int number; unsigned long length; } song[MAX_SONGS];
    static const short some[] = { DEG(114.5), DEG(118.5), DEG(122.5) };
    struct tagcache_album album;
    int idx = tagcache_find_path(id3->path);
    int row = tagcache_album_of(idx);
    int count = 0, self = -1;
    long disc = 0, number = 0, length = 0;
    unsigned long before = 0, total = 0;
    short was[MAX_SONGS];
    int had = gaps;

    memcpy(was, gap_arm, sizeof(was));
    strmemccpy(song_path, id3->path, sizeof(song_path));
    song_start = album_length = 0;
    gaps = 0;

    const struct cuesheet *cue = id3->cuesheet;

    from_cue = cue != NULL;
    if (cue && cue->track_count >= 2 && cue->track_count <= MAX_SONGS
        && id3->length >= 1000)
    {
        for (int n = 1; n < cue->track_count; n++)
            if (cue->tracks[n].offset > cue->tracks[n - 1].offset
                && cue->tracks[n].offset < id3->length)
                gap_arm[gaps++] = ARM_FIRST
                    + (int)(cue->tracks[n].offset / 1000
                            * (ARM_LAST - ARM_FIRST) / (id3->length / 1000));
    }
    if (gaps)
        ;       /* and the arm crosses with the file */
    else if (row >= 0 && tagcache_album_get(row, &album)
        && tagcache_entry_seek(idx, tag_album) >= 0
        && tagcache_entry_numeric(idx, tag_discnumber, &disc))
    {
        for (int i = album.first; i <= album.last && count <= MAX_SONGS; i++)
        {
            long d;
            int n;

            if (tagcache_entry_seek(i, tag_album) != album.album_seek
                || tagcache_album_of(i) != row
                || !tagcache_entry_numeric(i, tag_discnumber, &d) || d != disc
                || !tagcache_entry_numeric(i, tag_tracknumber, &number)
                || !tagcache_entry_numeric(i, tag_length, &length)
                || length <= 0)
                continue;
            if (count++ == MAX_SONGS)
                break;
            for (n = count - 1; n > 0 && song[n - 1].number > number; n--)
                song[n] = song[n - 1];
            song[n].number = number;
            song[n].length = length;
            if (self >= n)
                self++;
            if (i == idx)
                self = n;
            total += length;
        }
    }
    if (gaps)
        ;
    else if (self >= 0 && count >= 2 && count <= MAX_SONGS && total >= 1000)
    {
        for (int n = 0; n < count; n++)
        {
            if (n)
                gap_arm[gaps++] = ARM_FIRST + (int)(before / 1000
                    * (ARM_LAST - ARM_FIRST) / (total / 1000));
            if (n == self)
                song_start = before;
            before += song[n].length;
        }
        album_length = total;
    }
    else
    {
        gaps = ARRAYLEN(some);
        memcpy(gap_arm, some, sizeof(some));
    }
    if (gaps != had || memcmp(was, gap_arm, gaps * sizeof(*was)))
        disc_made = false;
}

/* The record without its label. Distances are in sixteenths of a pixel. */
static void make_disc(void)
{
    /* By the distance from the middle: from the nearest gap, up to 18 */
    static unsigned char gap_at[(RADIUS + 1) * 16];
    int near = RADIUS * 16;

    memset(gap_at, 18, sizeof(gap_at));
    for (int i = 0; i < gaps; i++)
    {
        int r = needle_radius(gap_arm[i]);

        /* many songs, or a short one: thinner, or they would touch */
        int half = MAX(7, MIN(18, (near - r) / 4));

        near = r;
        for (int d = -half; d <= half; d++)
            if (r + d >= 0 && r + d < (int)sizeof(gap_at))
                gap_at[r + d] = MIN(gap_at[r + d], abs(d) * 18 / half);
    }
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
                    int gap = gap_at[r];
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

    disc_made = true;
}

static const unsigned char bayer[4][4] = {
    { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 },
};

/* The label's shape, and the light on it, which does not turn */
static void make_label(void)
{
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

            /* The disc's wide wedge, softer on paper, and darker towards
             * the edge and round the pin. In 256ths of a 32nd. */
            int d2 = MAX(1, x * x + y * y);
            int w = x * 5 - y * 8;
            int white = (w * w / 89) * 256 / d2;
            int dark = r > (LABEL - 9) * 16 ? (r - (LABEL - 9) * 16) * 12 :
                       r < 13 * 16 ? (13 * 16 - r) * 6 : 0;

            white = white * white >> 8;
            /* nothing in the very middle, where the wedge has no width */
            white = white * MIN(r, 40 * 16) / (40 * 16);
            for (int i = 0; i < LIGHTS; i++)
            {
                int dither = bayer[y & 3][x & 3] * 16 + 8;
                int high = (dark + dither) >> 8;
                int low = (white * (12 + 2 * i) / 4
                           + bayer[(y + 1) & 3][(x + 2) & 3] * 16 + 8) >> 8;

                label_light[i][y + LABEL][x + LABEL] = high << 4 | low;
            }
        }
    }
    for (int i = 0; i < 256; i++)
    {
        light_table[i].keep = MAX(0, 32 - (i & 15) - (i >> 4));
        light_table[i].add = (i & 15) * 0x07e0f81fu;
    }
}

/* Two pixels' worth of RGB565 fields apart from each other, to weigh all
 * three at once */
#define SPREAD(p)   (((p) | (uint32_t)(p) << 16) & 0x07e0f81f)
#define LERP(a, b, k) \
    (((a) + ((((b) - (a)) * (k)) >> 5)) & 0x07e0f81f)

/* A picture between its pixels, without losing what is below the last bit:
 * dither is 0 to 31 in each field, which evens out over neighbouring pixels. A field
 * has five bits to spare, just enough for the weights' 32. */
#define FIELDS(n)   ((n) * 0x00200801u)

static inline uint32_t blend(uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                             unsigned int u, unsigned int v, uint32_t dither)
{
    unsigned int fu = u >> 11 & 31, fv = v >> 11 & 31;
    unsigned int both = (fu * fv + 16) >> 5;

    return ((a * (32 - fu - fv + both) + b * (fu - both) + c * (fv - both)
             + d * both + dither) >> 5) & 0x07e0f81f;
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
        {
            const fb_data *p = row + (x * by >> 16);

            cover[y][x] = blend(SPREAD(p[0]), SPREAD(p[1]), SPREAD(p[width]),
                                SPREAD(p[width + 1]), x * by, v,
                                FIELDS(bayer[y & 3][x & 3] * 2 + 1));
        }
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

            cover[y][x] = LERP(under, over, print ? 32 : k);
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
    rod(x0, y0, ux, uy, -16 * 16, (HEAD + 2) * 16, 40, 190);    /* tube */
    /* the head, turned towards the middle */
    int hx = x0 + (ux * (HEAD * 16) >> 14);
    int hy = y0 + (uy * (HEAD * 16) >> 14);

    s = fp_sincos((arm + HEAD_TURN) * degree, &c);
    rod(hx, hy, c >> 17, s >> 17, 0, 24 * 16, 5 * 16 + 8, 80);
    rod(hx, hy, c >> 17, s >> 17, 2 * 16, 5 * 16, 4 * 16, 200);
    rod(x0, y0, ux, uy, -9 * 16, 9 * 16, 9 * 16, 140);          /* pivot */
    arm_drawn = arm;
}

#define AT(x, y) fb[(y) * stride + (x)]

/* The arm and its shadow over an area, whose rows are cut to the label's
 * circle if on_label. */
static void draw_arm(fb_data *fb, int stride, struct area a, bool on_label)
{
    int reach = lift + 1;

    for (int y = MAX(a.top, BOX_Y); y < a.bottom; y++)
    {
        int right = a.right;
        int row = y - BOX_Y - reach;

        if (on_label)
            right = MIN(right, CX + half_width[y - CY + LABEL] + 1);
        if (row >= 0 && row < BOX_HEIGHT)
            for (int x = MAX(arm_from[row], a.left - BOX_X - reach / 2);
                 x < MIN(arm_to[row], right - BOX_X - reach / 2); x++)
                if (arm_alpha[row][x])
                {
                    fb_data *p = &AT(BOX_X + x + reach / 2, y);

                    *p = mix(*p, 0, arm_alpha[row][x] * (14 - reach) / 32);
                }
        row += reach;
        if (row < BOX_HEIGHT)
            for (int x = MAX(arm_from[row], a.left - BOX_X);
                 x < MIN(arm_to[row], right - BOX_X); x++)
                if (arm_alpha[row][x])
                {
                    fb_data *p = &AT(BOX_X + x, y);

                    *p = mix(*p, arm_shade[row][x], arm_alpha[row][x]);
                }
    }
}

static void restore(fb_data *fb, int stride, struct area a)
{
    for (int y = a.top; y < a.bottom; y++)
        memcpy(&AT(a.left, y), &base[y][a.left],
               (a.right - a.left) * sizeof(fb_data));
}

/* A soft dot of a pixel and a half, brighter where the disc is */
static void dot(fb_data *fb, int stride, int x, int y, int light, int first)
{
    for (int py = (y >> 4) - 1; py <= (y >> 4) + 2; py++)
        for (int px = (x >> 4) - 1; px <= (x >> 4) + 2; px++)
        {
            int dx = px * 16 - x, dy = py * 16 - y;
            int alpha = 230 - (dx * dx + dy * dy) * 2 / 3;

            if (alpha > 0 && py >= first)
            {
                int under = FB_UNPACK_GREEN(base[py][px]);

                AT(px, py) = mix(AT(px, py), MIN(230, under * 3 / 2 + light),
                                 alpha);
            }
        }
}

/* Moves the dust. now[] gets what changed, the old places with the new. */
static void draw_dust(fb_data *fb, int stride, int first, bool all,
                      struct area *now)
{
    for (int m = 0; m < MARKS; m++)
    {
        struct area a = { WIDTH, HEIGHT, 0, 0 }, both;
        short x[ARRAYLEN(dust)], y[ARRAYLEN(dust)];

        for (int i = dust_from[m]; i < dust_from[m + 1]; i++)
        {
            /* the label's picture turns clockwise as angle grows */
            long c, s = fp_sincos(dust[i].at + angle, &c);

            x[i] = CX * 16 + ((c >> 17) * dust[i].r >> 10);
            y[i] = CY * 16 + ((s >> 17) * dust[i].r >> 10);
            a.left = MIN(a.left, (x[i] >> 4) - 1);
            a.top = MIN(a.top, (y[i] >> 4) - 1);
            a.right = MAX(a.right, (x[i] >> 4) + 3);
            a.bottom = MAX(a.bottom, (y[i] >> 4) + 3);
        }
        both = a;
        if (mark_was[m].right)
        {
            both.left = MIN(a.left, mark_was[m].left);
            both.top = MIN(a.top, mark_was[m].top);
            both.right = MAX(a.right, mark_was[m].right);
            both.bottom = MAX(a.bottom, mark_was[m].bottom);
        }
        mark_was[m] = a;
        both.top = MAX(both.top, first);
        both.bottom = MAX(both.bottom, both.top);
        restore(fb, stride, both);
        for (int i = dust_from[m]; i < dust_from[m + 1]; i++)
            dot(fb, stride, x[i], y[i], dust[i].light, first);
        if (!all)
            draw_arm(fb, stride, both, false);
        now[m] = both;
    }
}

/* A row of the label, from (u, v) of the cover on. Apart, for the compiler to
 * have registers enough: this is most of the work of a frame. dither[] is
 * four pixels' and the first two again. */
static __attribute__((noinline, optimize("O2")))
void turn_row(fb_data *to, int count, unsigned int u, unsigned int v,
              int cs, int sn, const unsigned char *lit, const uint32_t *dither)
{
    const fb_data *end = to + count;

#define PIXEL(n) do { \
        const uint32_t *p = &cover[0][0] + (v >> 16) * COVER + (u >> 16); \
        const struct light *l = &light_table[lit[n]]; \
        uint32_t c = blend(p[0], p[1], p[COVER], p[COVER + 1], u, v, \
                           dither[n]); \
        c = ((c * l->keep + l->add + dither[(n) + 2]) >> 5) & 0x07e0f81f; \
        to[n] = c | c >> 16; \
        u += cs; \
        v -= sn; \
    } while (0)
    for (; to + 4 <= end; to += 4, lit += 4)
    {
        PIXEL(0);
        PIXEL(1);
        PIXEL(2);
        PIXEL(3);
    }
    for (int n = 0; n < end - to; n++)
        PIXEL(n);
#undef PIXEL
}

/* Puts the moving parts into a buffer that has the rest, from row `first`:
 * the arm only where something moved under it, unless `all`. changed[] gets
 * where the dust did, or is NULL for none of it. */
static void draw_moving(fb_data *fb, int stride, int first, bool all,
                        struct area *changed)
{
    long c, s = fp_sincos(angle, &c);
    const int cs = c >> 15, sn = s >> 15;
    /* the light on it wavers twice a turn, as no record is quite flat */
    const int strength = angle >> 29 & 3;
    const unsigned char (*light)[2 * LABEL + 1] =
        label_light[strength == 3 ? 1 : strength];

    /* The arm's old place. It may have moved by a few pixels. */
    if (all)
        restore(fb, stride, (struct area){ BOX_X, MAX(first, BOX_Y), WIDTH,
                MIN(BOX_Y + BOX_HEIGHT + SHADOW_MAX + 1, HEIGHT) });
    if (changed)
        draw_dust(fb, stride, first, all, changed);

    for (int y = MAX(-LABEL, first - CY); y <= LABEL; y++)
    {
        int half = half_width[y + LABEL];
        int u = -half * cs + y * sn + (COVER / 2 << 16);
        int v = half * sn + y * cs + (COVER / 2 << 16);
        uint32_t dither[6];

        for (int i = 0; i < 6; i++)
            dither[i] = FIELDS(bayer[y & 3][i & 3] * 2 + 1);
        turn_row(&AT(CX - half, CY + y), 2 * half + 1, u, v, cs, sn,
                 &light[y + LABEL][LABEL - half], dither);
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
    if (all)
        draw_arm(fb, stride, (struct area){ 0, first, WIDTH, HEIGHT }, false);
    else
        draw_arm(fb, stride, (struct area){ CX - LABEL,
                 MAX(first, CY - LABEL), CX + LABEL + 1, CY + LABEL + 1 },
                 true);
}
#undef AT

void vinyl_draw(struct screen *display, const fb_data *pixels,
                int width, int height)
{
    struct frame_buffer_t *buffer = (*display->current_viewport)->buffer;
    fb_data *fb = buffer->get_address_fn(LEFT, TOP);
    int stride = buffer->stride;

    const struct mp3entry *id3 = audio_status() ? audio_current_track() : NULL;

    /* Looked up each time: the library may have come into memory since */
    if (id3)
        find_album(id3);
    if (!half_width[LABEL])
        make_label();
    if (!disc_made)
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
                int shade = MIN(disc_shade[y][x] + bayer[y & 3][x & 3] / 2, 255);

                base[y][x] = FB_RGBPACK(shade, MIN(disc_shade[y][x] +
                                        bayer[y & 3][x & 3] / 4, 255), shade);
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
    /* Without dust: this may be a layer that is copied to the screen later,
     * when the dust is elsewhere */
    draw_moving(fb, stride, 0, true, NULL);
    memset(mark_was, 0, sizeof(mark_was));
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
    if (strcmp(song_path, id3->path) || from_cue != (id3->cuesheet != NULL))
        find_album(id3);
    if (album_length)
        return ARM_FIRST + (int)((song_start + MIN(id3->elapsed, id3->length))
                                 / 1000 * (ARM_LAST - ARM_FIRST)
                                 / (album_length / 1000));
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
    /* Few tries, for a panel that stops giving its marks */
    for (int i = 0; i < 4 && global_settings.vinyl_half_rate
                    && lcd_anim_clock() - last_scan < 2; i++)
        lcd_anim_wait(lcd_anim_clock());

    struct area dusty[MARKS];
    bool all;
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
        int away = target - arm, old_lift = lift;

        speed = playing() ? MIN(speed + 6, FULL_SPEED) : MAX(speed - 4, 0);
        angle += (TURN / FULL_SPEED) * speed;
        /* Up while it travels, down on the record */
        if (abs(away) > 4 || target == ARM_REST)
            lift = MIN(lift + 1, SHADOW_MAX);
        else
            lift = MAX(lift - 1, 1);
        if (away)
            arm += abs(away) < 14 ? (away > 0 ? 1 : -1) : away / 14;
        whole |= lift != old_lift;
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
    all = whole || first;
#ifdef LAG_STAGE_TIMES
    unsigned long before = USEC_TIMER;
#endif
    draw_moving(FBADDR(LEFT, TOP), LCD_WIDTH, first, all, dusty);
#ifdef LAG_STAGE_TIMES
    unsigned long drawn = USEC_TIMER;

    fiiox5_lag_stage(LAG_DRAW, drawn - before);
#endif
    if (!holding)
    {
        lcd_hold_updates(HZ / 10);
        holding = true;
    }
    /* The rectangles go out as one picture, see vinyl_rest() */
    lcd_update_rect(LEFT + CX - LABEL, TOP + CY - LABEL,
                    2 * LABEL + 1, 2 * LABEL + 1);
    for (int i = 0; i < MARKS; i++)
        lcd_update_rect(LEFT + dusty[i].left, TOP + dusty[i].top,
                        dusty[i].right - dusty[i].left,
                        dusty[i].bottom - dusty[i].top);
    if (all)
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
