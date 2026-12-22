/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2018 by Solomon Peachy
 * Copyright (C) 2020 by William Wilgus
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
#include "system.h"
#include "cpu.h"
#include <stdarg.h>
#include <stdio.h>
#include "lcd.h"
#include "kernel.h"
#include "font.h"
#include "button.h"
#include "timefuncs.h"

#ifndef BOOTLOADER
#include "action.h"
#include "widgets/list.h"

static bool is_done = false;
static int line = 0;
static int maxlines = 0;

/*
 * Clock Generation Module
 */
#define DBG_FREQ_FMT "%s:%3d.%02d %cHz" /*IDSTR, 000 HZ INT, 00HZ FRAC, _/K/M */
#define TO_MHZ(x) ((x)/1000000), ((x)%1000000)/10000, 'M'
#define TO_KHZ(x) ((x)/1000), ((x)%1000)/10, 'K'


#define DEBUG_CANCEL       ACTION_STD_CANCEL
#define DEBUG_NEXT         ACTION_STD_NEXT
#define DEBUG_LEFT_JUSTIFY ACTION_STD_OK
#define DEBUG_LEFT_SCROLL  ACTION_STD_MENU

/* if the possiblity exists to divide by zero protect with this macro */
#define DIV_FINITE(dividend, divisor) ((divisor == 0)? divisor : dividend/divisor)

#define ON "Enabled"
#define OFF "Disabled"
#define INSERTED "Inserted"
#define REMOVED "Removed"
#define OFF "Disabled"
#define STOPPED "Stopped"
#define RUNNING "Running"

static bool dbg_btn(bool *done, int *x)
{
    bool cont = !*done;
    if (cont)
    {
        int button = get_action(CONTEXT_STD,HZ/10);
        switch(button)
        {
            case DEBUG_CANCEL:
                *done = true;

            case DEBUG_NEXT:
                cont = false;
            case DEBUG_LEFT_JUSTIFY:
                if (x){(*x) = 0;}
                sleep(HZ/5);
                break;
            case DEBUG_LEFT_SCROLL:
                if(x){(*x)--;}
                break;
        }
    }
    return cont;
}

#if CONFIG_CPU != JZ4760B || !defined(FIIO_X5)
static bool dbg_btn_update(bool *done, int *x)
{
    bool cont = !*done;
    if (cont)
    {
        lcd_update();
        cont = dbg_btn(done, x);
    }
    lcd_clear_display();
    return cont;
}
#endif

static inline unsigned int read_cp0_15 (void)
{
    /* CPUID Cp0 Register 15 Select 0 */
    unsigned int cp_val;
    asm volatile("mfc0 %0, $15\n" : "=r" (cp_val));
    return (cp_val);
}

static bool display_clocks(void)
{
    unsigned int cppcr0 = REG_CPM_CPPCR0;  /* PLL Control Register */
    unsigned int cppcr1 = REG_CPM_CPPCR1;  /* PLL Control Register */
    unsigned int div[] = {1, 2, 3, 4, 6, 8, 12, 16, 24, 32};
    unsigned int od[4] = {1, 2, 4, 8};

    int x = 0;
    int cur_item = -1;
    bool is_last_item = false;

    while(!is_done)
    {
        lcd_clear_display();

        if (is_last_item || cur_item < 0)
            cur_item = 0;
        else if (cur_item >= 0)
            cur_item += maxlines;

        is_last_item = false;

        while(dbg_btn(&is_done, &x))
        {
            lcd_clear_display();
            line = 0;
            switch(cur_item)
            {
                case 0:
                    lcd_putsf(x, line++, "[%s]", "Clocks");
                case 1:
                    lcd_putsf(x, line++, "CPPCR0:0x%08x", cppcr0);
                case 2:
                    if (cppcr0 & CPPCR0_PLLEN) {
                        lcd_putsf(x, line++, DBG_FREQ_FMT, "PLL0  ",
                                  TO_MHZ(__cpm_get_pllout()));
                        lcd_putsf(x, line++, "m:n:o :%d:%d:%d",
                                __cpm_get_pllm(),
                                __cpm_get_plln(),
                                od[__cpm_get_pllod()]
                            );
                    }
                    else if (cur_item == 2)
                        cur_item++;
                case 3:
                    lcd_putsf(x, line++, "CPPCR1:0x%08x", cppcr1);
                case 4:
                    if (cppcr1 & CPPCR1_PLL1EN) {
                        lcd_putsf(x, line++, DBG_FREQ_FMT, "PLL1  ",
                                  TO_MHZ(__cpm_get_pll1out()));
                        lcd_putsf(x, line++, "m:n:o :%d:%d:%d",
                            __cpm_get_pll1m(),
                            __cpm_get_pll1n(),
                            od[__cpm_get_pll1od()]
                        );
                    }
                    else if (cur_item == 3)
                        cur_item++;
                case 5:
                    lcd_putsf(x, line++, "C:H:M:P:%d:%d:%d:%d",
                            div[__cpm_get_cdiv()],
                            div[__cpm_get_hdiv()],
                            div[__cpm_get_mdiv()],
                            div[__cpm_get_pdiv()]
                        );
                case 6:
                    lcd_putsf(x, line++, "I:P:M : %d:%d:%d",
                            __cpm_get_i2sdiv()+1,
                            __cpm_get_pixdiv()+1,
                            __cpm_get_mscdiv()+1
                        );
                case 7:
                    lcd_putsf(x, line++, DBG_FREQ_FMT, "CCLK    ",
                              TO_MHZ(__cpm_get_cclk()));
                case 8:
                    lcd_putsf(x, line++, DBG_FREQ_FMT, "HCLK    ",
                              TO_MHZ(__cpm_get_hclk()));
                case 9:
                    lcd_putsf(x, line++, DBG_FREQ_FMT, "MCLK    ",
                              TO_MHZ(__cpm_get_mclk()));
                case 10:
                    lcd_putsf(x, line++, DBG_FREQ_FMT, "PCLK    ",
                              TO_MHZ(__cpm_get_pclk()));
                case 11:
                    lcd_putsf(x, line++, DBG_FREQ_FMT, "PIXCLK  ",
                              TO_KHZ(__cpm_get_pixclk()));
                case 12:
                    lcd_putsf(x, line++, DBG_FREQ_FMT, "I2SCLK  ",
                              TO_MHZ(__cpm_get_i2sclk()));
                case 13:
                    lcd_putsf(x, line++, DBG_FREQ_FMT, "MSCCLK  ",
                              TO_MHZ(__cpm_get_mscclk()));
                case 14:
                    lcd_putsf(x, line++, DBG_FREQ_FMT, "XTALCLK ",
                              TO_MHZ(__cpm_get_extalclk()));
                case 15:
                    lcd_putsf(x, line++, DBG_FREQ_FMT, "RTCCLK  ",
                              TO_KHZ(__cpm_get_rtcclk()));
                default:
                    if (line <= maxlines + 1)
                        is_last_item = true;
            }
            lcd_update();
        }
    }
    return true;
}

static bool display_enabled_clocks(void)
{
    unsigned long lcr = REG_CPM_LCR;
    unsigned long clkgr0 = REG_CPM_CLKGR0;
    int x = 0;
    int cur_item = -1;
    bool is_last_item = false;

    while(!is_done)
    {
        lcd_clear_display();

        if (is_last_item || cur_item < 0)
            cur_item = 0;
        else if (cur_item >= 0)
            cur_item += maxlines;

        is_last_item = false;

        while(dbg_btn(&is_done, &x))
        {
            lcd_clear_display();
            line = 0;
            switch(cur_item)
            {
                case 0:
                    lcd_putsf(x, line++, "[%s]", "Enabled Clocks");
                case 1:
                    lcd_putsf(x, line++, "Low Power Mode : %s",
                            ((lcr & LCR_LPM_MASK) == LCR_LPM_IDLE) ?
                            "IDLE" : (((lcr & LCR_LPM_MASK) == LCR_LPM_SLEEP) ? "SLEEP" : "HIBERNATE")
                          );
                case 2:
                    lcd_putsf(x, line++, "Doze Mode      : %s",
                            (lcr & LCR_DOZE) ? "ON" : "OFF");
                case 3:
                    if (lcr & LCR_DOZE)
                        lcd_putsf(x, line++, "     duty      : %d",
                                  (int)((lcr & LCR_DUTY_MASK) >> LCR_DUTY_LSB));
                    else if (cur_item == 2)
                        cur_item++;
                case 4:
                    lcd_putsf(x, line++, "IPU   : %s",
                            (clkgr0 & CLKGR0_IPU) ? STOPPED : RUNNING);
                case 5:
                    lcd_putsf(x, line++, "DMAC  : %s",
                            (clkgr0 & CLKGR0_DMAC) ? STOPPED : RUNNING);
                case 6:
                        lcd_putsf(x, line++, "UHC   : %s",
                            (clkgr0 & CLKGR0_UHC) ? STOPPED : RUNNING);
                case 7:
                        lcd_putsf(x, line++, "LCD   : %s",
                            (clkgr0 & CLKGR0_LCD) ? STOPPED : RUNNING);
                case 8:
                        lcd_putsf(x, line++, "CIM   : %s",
                            (clkgr0 & CLKGR0_CIM) ? STOPPED : RUNNING);
                case 9:
                        lcd_putsf(x, line++, "SADC  : %s",
                            (clkgr0 & CLKGR0_SADC) ? STOPPED : RUNNING);
                case 10:
                        lcd_putsf(x, line++, "MSC0  : %s",
                            (clkgr0 & CLKGR0_MSC0) ? STOPPED : RUNNING);
                case 11:
                        lcd_putsf(x, line++, "MSC1  : %s",
                            (clkgr0 & CLKGR0_MSC1) ? STOPPED : RUNNING);
                case 12:
                        lcd_putsf(x, line++, "MSC2  : %s",
                            (clkgr0 & CLKGR0_MSC2) ? STOPPED : RUNNING);
                case 13:
                        lcd_putsf(x, line++, "AIC   : %s",
                            (clkgr0 & CLKGR0_AIC) ? STOPPED : RUNNING);
                case 14:
                        lcd_putsf(x, line++, "SSI1  : %s",
                            (clkgr0 & CLKGR0_SSI1) ? STOPPED : RUNNING);
                case 15:
                        lcd_putsf(x, line++, "SSI2  : %s",
                            (clkgr0 & CLKGR0_SSI2) ? STOPPED : RUNNING);
                case 16:
                        lcd_putsf(x, line++, "I2C0  : %s",
                            (clkgr0 & CLKGR0_I2C0) ? STOPPED : RUNNING);
                case 17:
                        lcd_putsf(x, line++, "I2C1  : %s",
                            (clkgr0 & CLKGR0_I2C1) ? STOPPED : RUNNING);
                case 18:
                        lcd_putsf(x, line++, "UART1 : %s",
                            (clkgr0 & CLKGR0_UART1) ? STOPPED : RUNNING);
                case 19:
                        lcd_putsf(x, line++, "UART0 : %s",
                            (clkgr0 & CLKGR0_UART0) ? STOPPED : RUNNING);
                default:
                    if (line <= maxlines + 1)
                        is_last_item = true;
            }
            lcd_update();
        }
    }
    return true;
}

#if CONFIG_CPU == JZ4760B && defined(FIIO_X5)
#define GPIO_MON_PORTS 6
#define GPIO_MON_PAGE_PINS 16

/* JZ4760B pull direction is fixed in silicon for each physical pin; PXPE only
 * enables or disables that fixed resistor (0 = enabled).  These masks match
 * the JZ4760 tables in Linux drivers/pinctrl/pinctrl-ingenic.c. */
static const uint32_t gpio_pull_ups[GPIO_MON_PORTS] = {
    0xffffffff, 0xfffcf3ff, 0xffffffff,
    0xffffcfff, 0xfffffb7c, 0x0000000f,
};

static const uint32_t gpio_pull_downs[GPIO_MON_PORTS] = {
    0x00000000, 0x00030c00, 0x00000000,
    0x00003000, 0x00000483, 0x00000ff0,
};

/* Physical package pins.  In particular PA31, PB18/PB19, PD14..PD16 and
 * PF12..PF31 are not bonded out. */
static const uint32_t gpio_valid_pins[GPIO_MON_PORTS] = {
    0x7fffffff, 0xfff3ffff, 0xffffffff,
    0xfffe3fff, 0xffffffff, 0x00000fff,
};

static int gpio_monitor_pin_count(int port)
{
    uint32_t pins = gpio_valid_pins[port];
    int count = 0;

    while (pins != 0)
    {
        count += pins & 1u;
        pins >>= 1;
    }
    return count;
}

static int gpio_monitor_pin_at(int port, int ordinal)
{
    for (int pin = 0; pin < 32; ++pin)
    {
        if ((gpio_valid_pins[port] & (1u << pin)) == 0)
            continue;
        if (ordinal-- == 0)
            return pin;
    }
    return 0;
}

struct gpio_monitor_snapshot {
    uint32_t pin;
    uint32_t data;
    uint32_t mask;
    uint32_t pull_disable;
    uint32_t function;
    uint32_t select;
    uint32_t direction;
    uint32_t trigger;
    uint32_t flag;
};

static void gpio_monitor_snapshot(int port, struct gpio_monitor_snapshot *s)
{
    s->pin = REG_GPIO_PXPIN(port);
    s->data = REG_GPIO_PXDAT(port);
    s->mask = REG_GPIO_PXIM(port);
    s->pull_disable = REG_GPIO_PXPE(port);
    s->function = REG_GPIO_PXFUN(port);
    s->select = REG_GPIO_PXSEL(port);
    s->direction = REG_GPIO_PXDIR(port);
    s->trigger = REG_GPIO_PXTRG(port);
    s->flag = REG_GPIO_PXFLG(port);
}

static const char *gpio_monitor_mode(const struct gpio_monitor_snapshot *s,
                                     int pin, char *buffer, size_t size)
{
    uint32_t bit = 1u << pin;

    if (s->function & bit)
    {
        int function = ((s->trigger & bit) ? 2 : 0) |
                       ((s->select & bit) ? 1 : 0);
        snprintf(buffer, size, "ALT%d", function);
    }
    else if (s->select & bit)
    {
        if (s->trigger & bit)
            snprintf(buffer, size, (s->direction & bit) ? "IRQ+" : "IRQ-");
        else
            snprintf(buffer, size, (s->direction & bit) ? "IRQ-H" : "IRQ-L");
    }
    else
        snprintf(buffer, size, (s->direction & bit) ? "OUT" : "IN");

    return buffer;
}

static const char *gpio_monitor_mode_long(
        const struct gpio_monitor_snapshot *s, int pin,
        char *buffer, size_t size)
{
    uint32_t bit = 1u << pin;

    if (s->function & bit)
    {
        int function = ((s->trigger & bit) ? 2 : 0) |
                       ((s->select & bit) ? 1 : 0);
        snprintf(buffer, size, "Peripheral function %d", function);
    }
    else if (s->select & bit)
    {
        if (s->trigger & bit)
            snprintf(buffer, size, (s->direction & bit) ?
                     "IRQ rising edge" : "IRQ falling edge");
        else
            snprintf(buffer, size, (s->direction & bit) ?
                     "IRQ high level" : "IRQ low level");
    }
    else
        snprintf(buffer, size, (s->direction & bit) ?
                 "GPIO output" : "GPIO input");

    return buffer;
}

static const char *gpio_monitor_pull(int port,
                                     const struct gpio_monitor_snapshot *s,
                                     int pin, bool long_name)
{
    uint32_t bit = 1u << pin;

    if ((gpio_pull_ups[port] & bit) == 0 &&
        (gpio_pull_downs[port] & bit) == 0)
        return long_name ? "Not available" : "NA";
    if (s->pull_disable & bit)
        return long_name ? "Disabled" : "--";
    if (gpio_pull_ups[port] & bit)
        return long_name ? "Pull-up enabled" : "UP";
    return long_name ? "Pull-down enabled" : "DN";
}

#ifdef HAVE_LCD_COLOR
#define GPIO_COL_BG        LCD_RGBPACK(7, 12, 18)
#define GPIO_COL_PANEL     LCD_RGBPACK(17, 27, 38)
#define GPIO_COL_PANEL_ALT LCD_RGBPACK(21, 34, 47)
#define GPIO_COL_GRID      LCD_RGBPACK(53, 70, 84)
#define GPIO_COL_TEXT      LCD_RGBPACK(224, 232, 238)
#define GPIO_COL_MUTED     LCD_RGBPACK(137, 154, 166)
#define GPIO_COL_ACCENT    LCD_RGBPACK(250, 184, 36)
#define GPIO_COL_HIGH      LCD_RGBPACK(65, 214, 139)
#define GPIO_COL_LOW       LCD_RGBPACK(100, 116, 130)
#define GPIO_COL_IRQ       LCD_RGBPACK(255, 112, 105)
#define GPIO_COL_ALT       LCD_RGBPACK(88, 166, 255)
#endif

static void gpio_monitor_header(int port, bool detail,
                                int page, int page_count)
{
    const int tab_w = 28;
    const int gap = 5;
    const int tabs_w = GPIO_MON_PORTS * tab_w + (GPIO_MON_PORTS - 1) * gap;
    const int tabs_x = LCD_WIDTH - tabs_w - 10;

    lcd_set_background(GPIO_COL_BG);
    lcd_set_foreground(GPIO_COL_TEXT);
    lcd_clear_display();

    lcd_set_foreground(GPIO_COL_ACCENT);
    lcd_fillrect(0, 0, LCD_WIDTH, 4);
    lcd_putsxy(10, 8, (const unsigned char *)"GPIO MONITOR");

    for (int i = 0; i < GPIO_MON_PORTS; ++i)
    {
        int x = tabs_x + i * (tab_w + gap);
        lcd_set_foreground(i == port ? GPIO_COL_ACCENT : GPIO_COL_PANEL_ALT);
        lcd_fillrect(x, 8, tab_w, 24);
        lcd_set_foreground(i == port ? GPIO_COL_BG : GPIO_COL_MUTED);
        lcd_putsxyf(x + 9, 10, "%c", 'A' + i);
    }

    lcd_set_foreground(GPIO_COL_MUTED);
    lcd_putsxy(10, 35, (const unsigned char *)"JZ4760B / READ ONLY / LIVE");
    lcd_set_foreground(GPIO_COL_GRID);
    lcd_hline(10, LCD_WIDTH - 11, 58);
    lcd_set_foreground(GPIO_COL_TEXT);
    if (detail)
        lcd_putsxyf(10, 64, "PORT %c / %d PINS / PIN DETAIL",
                    'A' + port, gpio_monitor_pin_count(port));
    else
        lcd_putsxyf(10, 64, "PORT %c / %d PINS / PAGE %d OF %d",
                    'A' + port, gpio_monitor_pin_count(port),
                    page + 1, page_count);
}

static unsigned gpio_monitor_mode_color(
        const struct gpio_monitor_snapshot *s, int pin)
{
    uint32_t bit = 1u << pin;

    if (s->function & bit)
        return GPIO_COL_ALT;
    if (s->select & bit)
        return GPIO_COL_IRQ;
    return GPIO_COL_TEXT;
}

static void gpio_monitor_overview(int port, int page)
{
    struct gpio_monitor_snapshot s;
    int font_h;
    const int margin = 10;
    const int gap = 8;
    const int table_y = 110;
    const int footer_y = LCD_HEIGHT - 30;
    const int column_w = (LCD_WIDTH - 2 * margin - gap) / 2;
    const int row_h = (footer_y - table_y) / 8;
    const int pin_count = gpio_monitor_pin_count(port);
    const int page_count = (pin_count + GPIO_MON_PAGE_PINS - 1) /
                           GPIO_MON_PAGE_PINS;
    const int first = page * GPIO_MON_PAGE_PINS;

    gpio_monitor_snapshot(port, &s);
    gpio_monitor_header(port, false, page, page_count);
    lcd_getstringsize((const unsigned char *)"M", NULL, &font_h);

    for (int column = 0; column < 2; ++column)
    {
        int x = margin + column * (column_w + gap);
        lcd_set_foreground(GPIO_COL_MUTED);
        lcd_putsxy(x + 4, 88, (const unsigned char *)"PIN  L  MODE   PULL");

        for (int row = 0; row < 8; ++row)
        {
            int ordinal = first + column * 8 + row;
            int y = table_y + row * row_h;
            int text_y = y + (row_h - font_h) / 2;
            int pin;
            uint32_t bit;
            char mode[8];

            if (ordinal >= pin_count)
                continue;
            pin = gpio_monitor_pin_at(port, ordinal);
            bit = 1u << pin;

            lcd_set_foreground((row & 1) ?
                               GPIO_COL_PANEL_ALT : GPIO_COL_PANEL);
            lcd_fillrect(x, y, column_w, row_h - 1);

            lcd_set_foreground(GPIO_COL_TEXT);
            lcd_putsxyf(x + 4, text_y, "P%c%02d", 'A' + port, pin);
            lcd_set_foreground((s.pin & bit) ? GPIO_COL_HIGH : GPIO_COL_LOW);
            lcd_putsxyf(x + 56, text_y, "%d", !!(s.pin & bit));
            lcd_set_foreground(gpio_monitor_mode_color(&s, pin));
            lcd_putsxy(x + 78, text_y,
                       (const unsigned char *)gpio_monitor_mode(
                           &s, pin, mode, sizeof(mode)));
            lcd_set_foreground(GPIO_COL_ACCENT);
            lcd_putsxy(x + 146, text_y,
                       (const unsigned char *)gpio_monitor_pull(
                           port, &s, pin, false));
        }
    }

    lcd_set_foreground(GPIO_COL_GRID);
    lcd_hline(10, LCD_WIDTH - 11, footer_y - 5);
    lcd_set_foreground(GPIO_COL_MUTED);
    lcd_putsxy(10, footer_y + 4,
               (const unsigned char *)"WHEEL PAGE  OPTION PORT  SELECT DETAIL");
    lcd_update();
}

static void gpio_monitor_detail(int port, int pin)
{
    struct gpio_monitor_snapshot s;
    uint32_t bit = 1u << pin;
    char mode[32];
    bool level;
    const int footer_y = LCD_HEIGHT - 30;

    gpio_monitor_snapshot(port, &s);
    gpio_monitor_header(port, true, 0, 0);
    level = !!(s.pin & bit);

    lcd_set_foreground(GPIO_COL_PANEL);
    lcd_fillrect(10, 90, 120, 62);
    lcd_fillrect(138, 90, LCD_WIDTH - 148, 62);

    lcd_set_foreground(GPIO_COL_MUTED);
    lcd_putsxy(18, 96, (const unsigned char *)"PIN LEVEL");
    lcd_putsxy(146, 96, (const unsigned char *)"MODE");
    lcd_set_foreground(level ? GPIO_COL_HIGH : GPIO_COL_LOW);
    lcd_putsxyf(18, 124, "P%c%02d %s", 'A' + port, pin,
                level ? "HIGH" : "LOW");
    lcd_set_foreground(gpio_monitor_mode_color(&s, pin));
    lcd_putsxy(146, 124,
               (const unsigned char *)gpio_monitor_mode_long(
                   &s, pin, mode, sizeof(mode)));

    lcd_set_foreground(GPIO_COL_ACCENT);
    lcd_putsxyf(10, 164, "BIAS %s",
                gpio_monitor_pull(port, &s, pin, true));
    lcd_set_foreground(GPIO_COL_TEXT);
    lcd_putsxyf(240, 164, "LATCH %d IRQ %d/%d",
                !!(s.data & bit), !!(s.mask & bit), !!(s.flag & bit));

    lcd_set_foreground(GPIO_COL_MUTED);
    lcd_putsxy(10, 194, (const unsigned char *)"RAW PORT REGISTERS");
    lcd_set_foreground(GPIO_COL_TEXT);
    lcd_putsxyf(10, 218, "PXPIN %08lx   PXDAT %08lx",
                (unsigned long)s.pin, (unsigned long)s.data);
    lcd_putsxyf(10, 242, "PXFUN %08lx   PXSEL %08lx",
                (unsigned long)s.function, (unsigned long)s.select);
    lcd_putsxyf(10, 266, "PXDIR %08lx   PXTRG %08lx",
                (unsigned long)s.direction, (unsigned long)s.trigger);
    lcd_putsxyf(10, 290, "PXIM  %08lx   PXPE  %08lx",
                (unsigned long)s.mask, (unsigned long)s.pull_disable);

    lcd_set_foreground(GPIO_COL_GRID);
    lcd_hline(10, LCD_WIDTH - 11, footer_y - 5);
    lcd_set_foreground(GPIO_COL_MUTED);
    lcd_putsxy(10, footer_y + 4,
               (const unsigned char *)"WHEEL PIN  OPTION PORT  SELECT OVERVIEW");
    lcd_update();
}
#endif /* CONFIG_CPU == JZ4760B && defined(FIIO_X5) */

bool dbg_ports(void)
{
#if CONFIG_CPU == JZ4760B && defined(FIIO_X5)
    int port = 0;
    int page = 0;
    int selected_ordinal = 0;
    bool detail = false;
    bool done = false;
    struct viewport *old_viewport = lcd_set_viewport(NULL);
    int old_font = lcd_getfont();
    int old_drawmode = lcd_get_drawmode();
    unsigned old_foreground = lcd_get_foreground();
    unsigned old_background = lcd_get_background();

    lcd_set_drawmode(DRMODE_SOLID);
    lcd_setfont(FONT_SYSFIXED);

    while (!done)
    {
        int pin_count = gpio_monitor_pin_count(port);
        int page_count = (pin_count + GPIO_MON_PAGE_PINS - 1) /
                         GPIO_MON_PAGE_PINS;

        if (detail)
            gpio_monitor_detail(port,
                                gpio_monitor_pin_at(port, selected_ordinal));
        else
            gpio_monitor_overview(port, page);

        switch (get_action(CONTEXT_STD, HZ / 10))
        {
            case ACTION_STD_CANCEL:
                done = true;
                break;

            case ACTION_STD_OK:
                if (detail)
                    page = selected_ordinal / GPIO_MON_PAGE_PINS;
                else
                    selected_ordinal = MIN(page * GPIO_MON_PAGE_PINS,
                                           pin_count - 1);
                detail = !detail;
                break;

            case ACTION_STD_MENU:
                port = (port + 1) % GPIO_MON_PORTS;
                page = 0;
                selected_ordinal = 0;
                break;

            case ACTION_STD_PREV:
            case ACTION_STD_PREVREPEAT:
                if (detail)
                {
                    if (--selected_ordinal < 0)
                        selected_ordinal = pin_count - 1;
                }
                else if (--page < 0)
                    page = page_count - 1;
                break;

            case ACTION_STD_NEXT:
            case ACTION_STD_NEXTREPEAT:
                if (detail)
                    selected_ordinal = (selected_ordinal + 1) % pin_count;
                else
                    page = (page + 1) % page_count;
                break;
        }
    }

    lcd_set_foreground(old_foreground);
    lcd_set_background(old_background);
    lcd_set_drawmode(old_drawmode);
    lcd_setfont(old_font);
    lcd_clear_display();
    lcd_update();
    lcd_set_viewport(old_viewport);
#elif CONFIG_CPU == JZ4760B
    int line, i, j, cur;
    int x = 0;
    const int last_port = 5;
    bool done = false;

    long data, dir;
    long fun, intr;
    long lvl;

    lcd_clear_display();
    lcd_setfont(FONT_SYSFIXED);

    while(!done)
    {
        i = 0;
        while(dbg_btn_update(&done, &x))
        {
            i %= last_port;

            while(dbg_btn_update(&done, &x))
            {
                line = 0;

                lcd_puts(x, line++, "[GPIO Vals and Dirs]");
                for (j = i; j < i + 2; j++)
                {
                    if (j < last_port)
                    {
                        cur = j % last_port;
                        dir = REG_GPIO_PXDIR(cur);
                        data = REG_GPIO_PXDAT(cur);
                        fun = REG_GPIO_PXFUN(cur);
                        intr = REG_GPIO_PXIM(cur);
                        lvl  = REG_GPIO_PXPIN(cur);

                        lcd_putsf(x, line++, "[%s%c]: %8x", "GPIO", 'A' + cur, lvl);
                        lcd_putsf(x, line++, "DIR: %8x FUN: %8x", dir, fun);
                        lcd_putsf(x, line++, "DAT: %8x INT: %8x", data, intr);
                        line++;
                    }
                    else
                    {
                        lcd_puts(x, line++, "[Headphone Status]");
#if defined(HAVE_HEADPHONE_DETECTION)
                        lcd_putsf(x, line++, "HP: %s", headphones_inserted() ? INSERTED:REMOVED);
#endif
#if defined(HAVE_LINEOUT_DETECTION)
                        lcd_putsf(x, line++, "LO: %s", lineout_inserted() ? INSERTED:REMOVED);
#endif
                    }
                }
            }
            i++;
        }
    }
    lcd_setfont(FONT_UI);
#endif /* CONFIG_CPU == JZ4760B */

    return false;
}

#endif

#ifdef BOOTLOADER
#define WITH_SERIAL
#endif

#ifdef WITH_SERIAL
void serial_putc (const char c)
{
        volatile u8 *uart_lsr = (volatile u8 *)(CFG_UART_BASE + OFF_LSR);
        volatile u8 *uart_tdr = (volatile u8 *)(CFG_UART_BASE + OFF_TDR);

        if (c == '\n') serial_putc ('\r');

        /* Wait for fifo to shift out some bytes */
        while ( !((*uart_lsr & (UARTLSR_TDRQ | UARTLSR_TEMT)) == 0x60) );

        *uart_tdr = (u8)c;
}

void serial_puts (const char *s)
{
        while (*s) {
                serial_putc (*s++);
        }
}

void serial_putsf(const char *format, ...)
{
    static char printfbuf[256];
    int len;
    unsigned char *ptr;
    va_list ap;
    va_start(ap, format);

    ptr = printfbuf;
    len = vsnprintf(ptr, sizeof(printfbuf), format, ap);
    va_end(ap);
    (void)len;

    serial_puts(ptr);
    serial_putc('\n');
}

void serial_put_hex(unsigned int  d)
{
        char c[12];
        int i;
        for(i = 0; i < 8;i++)
        {
                c[i] = (d >> ((7 - i) * 4)) & 0xf;
                if(c[i] < 10)
                        c[i] += 0x30;
                else
                        c[i] += (0x41 - 10);
        }
        c[8] = '\n';
        c[9] = 0;
        serial_puts(c);

}
void serial_put_dec(unsigned int  d)
{
        char c[16];
        int i;
        int j = 0;
        int x = d;

        while (x /= 10)
                j++;

        for (i = j; i >= 0; i--) {
                c[i] = d % 10;
                c[i] += 0x30;
                d /= 10;
        }
        c[j + 1] = '\n';
        c[j + 2] = 0;
        serial_puts(c);
}

void serial_dump_data(unsigned char* data, int len)
{
        int i;
        for(i=0; i<len; i++)
        {
                unsigned char a = ((*data)>>4) & 0xf;
                if(a < 10)
                        a += 0x30;
                else
                        a += (0x41 - 10);
                serial_putc( a );

                a = (*data) & 0xf;
                if(a < 10)
                        a += 0x30;
                else
                        a += (0x41 - 10);
                serial_putc( a );

                serial_putc( ' ' );

                data++;
        }

        serial_putc( '\n' );
}
#endif

#ifndef BOOTLOADER
static const struct {
    unsigned char *desc; /* string or ID */
    bool (*function) (void); /* return true if USB was connected */
} hwinfo_items[] = {
        { "", NULL }, /*RTC*/
        { "", NULL }, /*CPUID*/
        { "", NULL }, /*IRQSTACKMAX*/
        { "Clocks", display_clocks},
        { "Enabled Clocks", display_enabled_clocks},
        { "", NULL}, /*TOUCH/BTN*/

};

static int hw_info_menu_action_cb(int btn, struct gui_synclist *lists)
{
    static long last_refresh = 0;
    int selection = gui_synclist_get_sel_pos(lists);
    if (btn == ACTION_STD_OK)
    {
        FOR_NB_SCREENS(i)
           viewportmanager_theme_enable(i, false, NULL);
        if (hwinfo_items[selection].function)
        {
            is_done = false;
            hwinfo_items[selection].function();
        }
        btn = ACTION_REDRAW;
        FOR_NB_SCREENS(i)
            viewportmanager_theme_undo(i, false);
    }
    else if (btn == ACTION_STD_CONTEXT)
    {
    }
    else if (btn == 0 && TIME_AFTER(current_tick, last_refresh + HZ / 2))
    {
        last_refresh = current_tick;
        btn = ACTION_REDRAW;
        /* to make menu items update */
    }
    return btn;
}

static const char* hw_info_menu_get_name(int item, void * data,
                                    char *buffer, size_t buffer_len)
{
    (void)data;
    struct tm *cur_time;
    uint32_t *stackptr;
    extern uint32_t _irqstackend,_irqstackbegin;
    int btn;
#ifdef HAVE_TOUCHSCREEN
    int touch;
#endif

    switch(item)
    {
        /* create your dynamic items here */
        case 0:/*RTC*/
            cur_time = get_time();
            snprintf(buffer, buffer_len,  "%02d/%02d/%04d %02d:%02d:%02d",
               cur_time->tm_mday,cur_time->tm_mon, cur_time->tm_year,
               cur_time->tm_hour, cur_time->tm_min, cur_time->tm_sec);
            return buffer;
        case 1: /*cpuID*/
            snprintf(buffer, buffer_len, "CPUID %X:%d",
                     read_cp0_15(), (REG_CPM_CLKGR0 & BIT31) >> 31);
            return buffer;
        case 2: /*IRQstack*/
            stackptr = &_irqstackbegin;
            for ( ; stackptr < &_irqstackend && *stackptr == 0xDEADBEEF; stackptr++) {}
            snprintf(buffer, buffer_len, "IRQ stack max: %lu",
                     (uint32_t)&_irqstackend - (uint32_t)stackptr);
            return buffer;
        case 5: /*Touch/BTN*/
#ifdef HAVE_TOUCHSCREEN
            btn = button_read_device(&touch);
            snprintf(buffer, buffer_len, "X: %d Y: %d BTN: 0x%X",
                     touch>>16, touch&0xFFFF, btn);
#else
            btn = button_read_device();
            snprintf(buffer, buffer_len, "BTN: 0x%X", btn);
#endif
            return buffer;
        default: /* static items -- default */
            return hwinfo_items[item].desc;
    }
    return "???";
}

static int hw_info_debug_menu(void)
{
    int h;
    lcd_setfont(FONT_SYSFIXED);
    lcd_getstringsize((unsigned char *)"A", NULL, &h);
    maxlines = LCD_HEIGHT / h - 1;
    is_done = false;
    struct simplelist_info info;

    simplelist_info_init(&info, "Hw Info", ARRAYLEN(hwinfo_items), NULL);
    info.action_callback = hw_info_menu_action_cb;
    info.get_name        = hw_info_menu_get_name;
    return (simplelist_show_list(&info)) ? 1 : 0;
}

bool dbg_hw_info(void)
{
    return hw_info_debug_menu() > 0;
}
#endif
