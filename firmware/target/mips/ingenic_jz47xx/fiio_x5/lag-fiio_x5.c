/***************************************************************************
 * Threads give the processor up of their own accord, so one that does not
 * holds up everything on the screen. This tells which, and for how long.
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
#include <stdio.h>
#include <string.h>
#include "system.h"
#include "kernel.h"
#include "../../../../kernel/thread-internal.h"
#include "lag-fiio_x5.h"

#define LONG_USEC   4000

struct lag { unsigned int count, total, longest, slow; };
static struct lag threads[MAXTHREADS], stages[LAG_STAGES];
static unsigned long started, since;

static void note(struct lag *l, unsigned int usec)
{
    ++l->count;
    l->total += usec;
    if (usec > l->longest)
        l->longest = usec;
    if (usec >= LONG_USEC)
        ++l->slow;
}

void fiiox5_lag_started(void)
{
    started = USEC_TIMER;
}

void fiiox5_lag_stopped(unsigned int slot)
{
    if (slot < MAXTHREADS)
        note(&threads[slot], USEC_TIMER - started);
}

void fiiox5_lag_stage(int stage, unsigned int usec)
{
    note(&stages[stage], usec);
}

/* name=share of the time in 0.1%:average:longest in us:number over 4 ms */
static size_t line(char *text, size_t size, const char *name,
                   const struct lag *l, unsigned int msec)
{
    int n = snprintf(text, size, " %s=%u:%u:%u:%u", name,
                     l->total / MAX(msec, 1u),
                     l->total / MAX(l->count, 1u), l->longest, l->slow);

    return MIN((size_t)n, size - 1);
}

void fiiox5_lag_report(char *text, size_t size)
{
    static const char *const names[] = { "wake", "draw", "send", "rest" };
    unsigned long now = USEC_TIMER;
    unsigned int msec = (now - since) / 1000;
    size_t n = snprintf(text, size, "LAG ms=%u", msec);

    for (int i = 0; i < LAG_STAGES; i++)
        n += line(text + n, size - n, names[i], &stages[i], msec);
    for (unsigned int i = 0; i < MAXTHREADS && n + 48 < size; i++)
    {
        const struct thread_entry *t = __thread_slot_entry(i);

        /* Not worth a line under half a percent and never long */
        if (t && t->state != STATE_KILLED
            && (threads[i].slow || threads[i].total / MAX(msec, 1u) >= 5))
            n += line(text + n, size - n, t->name ? t->name : "?",
                      &threads[i], msec);
    }
    memset(threads, 0, sizeof(threads));
    memset(stages, 0, sizeof(stages));
    since = now;
}
