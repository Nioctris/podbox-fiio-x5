/***************************************************************************
 * What the first FiiO X5 switches off while it has nothing to do.
 *
 * The panel goes with the backlight, see lcd_sleep(). This file looks after
 * the rest, on battery and with a dark screen only:
 *  - DAC, headphone amplifier and audio PLL after a while without sound,
 *    until something is played again or external power appears;
 *  - the USB transceiver, until external power appears. A host always
 *    supplies it.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 ****************************************************************************/

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "backlight.h"
#include "lcd.h"
#include "pcm-internal.h"
#include "idle-fiio_x5.h"

#define IDLE_DELAY (10*HZ)

static struct mutex audio_mutex;
static volatile bool idle_ready;
static volatile long last_sound;
static long last_busy;
static uint32_t audio_sleeps, usb_parks;
static struct fiiox5_drain drains[FIIOX5_DRAIN_STATES];

static void audio_wake_locked(void)
{
    if (!fiiox5_audiohw_asleep)
        return;
    fiiox5_axp_lock();
    fiiox5_audiohw_wake();
    fiiox5_axp_unlock();
}

void fiiox5_audio_wake(void)
{
    if (!idle_ready)
        return;
    mutex_lock(&audio_mutex);
    last_sound = current_tick;
    audio_wake_locked();
    mutex_unlock(&audio_mutex);
}

static void measure(bool dark, bool sound)
{
    int drain = fiiox5_battery_drain();
    struct fiiox5_drain *d;

    if (drain < 0)
        return;
    if (!dark)
        d = &drains[FIIOX5_DRAIN_SCREEN];
    else if (sound)
        d = &drains[FIIOX5_DRAIN_SOUND];
    else if (fiiox5_audiohw_asleep && fiiox5_usb_parked() && !lcd_active())
        d = &drains[FIIOX5_DRAIN_IDLE];
    else
        d = &drains[FIIOX5_DRAIN_DARK];

    if (d->samples == 0 || (uint32_t)drain < d->min)
        d->min = drain;
    if ((uint32_t)drain > d->max)
        d->max = drain;
    d->sum += drain;
    ++d->samples;
}

void fiiox5_idle_step(bool external_power)
{
    bool dark = !is_backlight_on(true);

    if (!idle_ready)
    {
        mutex_init(&audio_mutex);
        last_sound = last_busy = current_tick;
        idle_ready = true;
    }

    if (external_power)
    {
        last_busy = current_tick;
        fiiox5_audio_wake();
        fiiox5_usb_park(false);
        return;
    }

    if (!dark)
        last_busy = current_tick;
    if (pcm_is_playing())
        last_sound = current_tick;

    measure(dark, pcm_is_playing());

    if (TIME_BEFORE(current_tick, last_busy + IDLE_DELAY))
        return;

    if (!fiiox5_usb_parked())
    {
        fiiox5_usb_park(true);
        ++usb_parks;
    }

    mutex_lock(&audio_mutex);
    if (!fiiox5_audiohw_asleep && !pcm_is_playing() &&
        !TIME_BEFORE(current_tick, last_sound + IDLE_DELAY))
    {
        fiiox5_axp_lock();
        fiiox5_audiohw_sleep();
        fiiox5_axp_unlock();
        ++audio_sleeps;
    }
    mutex_unlock(&audio_mutex);
}

/* For the Dev "idle" command */
void fiiox5_idle_state(uint32_t *state, struct fiiox5_drain *drain)
{
    state[0] = audio_sleeps;
    state[1] = usb_parks;
    state[2] = fiiox5_audiohw_asleep;
    state[3] = fiiox5_usb_parked();
    for (unsigned int i = 0; i < FIIOX5_DRAIN_STATES; ++i)
        drain[i] = drains[i];
}
