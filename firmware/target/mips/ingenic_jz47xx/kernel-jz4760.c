/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2016 by Roman Stolyarov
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
#include "kernel.h"
#include "cpu.h"

#ifdef FIIO_X5_HWSTUB_RECOVERY
extern void fiiox5_recovery_tick(void);
extern void fiiox5_lag_tick(void);
#endif

#ifdef FIIO_X5_SYSTEM_METERS
#define CPU_USAGE_INTERVAL MAX(1, HZ / 2)
#define CPU_USAGE_TIMER_HZ (CFG_EXTAL / 64u)

volatile uint32_t fiiox5_cpu_idle_ticks;
volatile uint32_t fiiox5_cpu_timer_invalid_reads;
static unsigned int cpu_usage_sample_ticks;
static volatile unsigned int cpu_usage_percent;
static volatile unsigned int cpu_usage_idle_percent;
static volatile unsigned int cpu_usage_clock_hz;
static volatile uint32_t cpu_usage_window_idle_ticks;

unsigned int fiiox5_cpu_usage(void)
{
    return cpu_usage_percent;
}

void fiiox5_cpu_debug_state(uint32_t *state)
{
    state[0] = cpu_usage_percent;
    state[1] = cpu_usage_idle_percent;
    state[2] = cpu_usage_clock_hz;
    state[3] = __cpm_get_pllout();
    state[4] = REG_CPM_CPCCR;
    state[5] = REG_CPM_CPPCR0;
    state[6] = ((uint32_t)REG_TCU_TCSR(FIIO_X5_CPU_IDLE_TIMER) << 16) |
               REG_TCU_TCNT(FIIO_X5_CPU_IDLE_TIMER);
    state[7] = cpu_usage_window_idle_ticks;
    state[8] = REG_TCU_TSTR;
    state[9] = fiiox5_cpu_timer_invalid_reads;
}

static void fiiox5_cpu_meter_init(void)
{
    /* Channels 1 and 2 are TCU2 timers on JZ4760B, so they keep counting
     * while the CPU is in WAIT. Channel 1 drives the backlight; channel 2
     * is otherwise unused. At EXTAL/64 it wraps after roughly 350 ms,
     * comfortably longer than one scheduler sleep span. */
    __tcu_stop_counter(FIIO_X5_CPU_IDLE_TIMER);
    __tcu_disable_pwm_output(FIIO_X5_CPU_IDLE_TIMER);
    __tcu_start_timer_clock(FIIO_X5_CPU_IDLE_TIMER);
    REG_TCU_TCSR(FIIO_X5_CPU_IDLE_TIMER) =
        TCSR_EXT_EN | TCSR_PRESCALE64;
    REG_TCU_TCNT(FIIO_X5_CPU_IDLE_TIMER) = 0;
    REG_TCU_TDHR(FIIO_X5_CPU_IDLE_TIMER) = 0;
    REG_TCU_TDFR(FIIO_X5_CPU_IDLE_TIMER) = 0xffff;
    __tcu_clear_half_match_flag(FIIO_X5_CPU_IDLE_TIMER);
    __tcu_clear_full_match_flag(FIIO_X5_CPU_IDLE_TIMER);
    __tcu_mask_half_match_irq(FIIO_X5_CPU_IDLE_TIMER);
    __tcu_mask_full_match_irq(FIIO_X5_CPU_IDLE_TIMER);
    __tcu_start_counter(FIIO_X5_CPU_IDLE_TIMER);
}
#endif

void tick_start(unsigned int interval_in_ms)
{
    unsigned int latch;

    /* 12Mhz / 4 = 3Mhz */
    latch = interval_in_ms*1000 * 3;

    REG_OST_OSTCSR = OSTCSR_PRESCALE4 | OSTCSR_EXT_EN;
    REG_OST_OSTDR = latch;
    REG_OST_OSTCNTL = 0;
    REG_OST_OSTCNTH = 0;

#ifdef FIIO_X5_SYSTEM_METERS
    fiiox5_cpu_meter_init();
    fiiox5_cpu_idle_ticks = 0;
    fiiox5_cpu_timer_invalid_reads = 0;
    cpu_usage_sample_ticks = 0;
    cpu_usage_percent = 0;
    cpu_usage_idle_percent = 0;
    cpu_usage_clock_hz = __cpm_get_cclk();
    cpu_usage_window_idle_ticks = 0;
#endif

    system_enable_irq(IRQ_TCU0);

    REG_TCU_TMCR = TMCR_OSTMASK; /* unmask match irq */
    REG_TCU_TSCR = TSCR_OST;  /* enable timer clock */
    REG_TCU_TESR = TESR_OST;  /* start counting up */
}

/* Interrupt handler */
void TCU0(void)
{
    REG_TCU_TFCR = TFCR_OSTFLAG; /* ACK timer */

#ifdef FIIO_X5_SYSTEM_METERS
    if (++cpu_usage_sample_ticks >= CPU_USAGE_INTERVAL)
    {
        uint32_t idle_ticks = fiiox5_cpu_idle_ticks;
        uint32_t expected_ticks =
            CPU_USAGE_TIMER_HZ * CPU_USAGE_INTERVAL / HZ;
        unsigned int clock_hz = __cpm_get_cclk();
        unsigned int idle_percent = expected_ticks == 0 ? 0 :
            MIN((idle_ticks * 100u + expected_ticks / 2) /
                expected_ticks, 100u);

        cpu_usage_percent = 100 - idle_percent;
        cpu_usage_idle_percent = idle_percent;
        cpu_usage_clock_hz = clock_hz;
        cpu_usage_window_idle_ticks = idle_ticks;
        fiiox5_cpu_idle_ticks = 0;
        cpu_usage_sample_ticks = 0;
    }
#endif

#ifdef FIIO_X5_HWSTUB_RECOVERY
    fiiox5_lag_tick();
    fiiox5_recovery_tick();
#endif

    /* Run through the list of tick tasks */
    call_tick_tasks();
}
