/***************************************************************************
 * What the first FiiO X5 switches off while it has nothing to do.
 ****************************************************************************/

#ifndef IDLE_FIIO_X5_H
#define IDLE_FIIO_X5_H

#include <stdbool.h>
#include <stdint.h>

/* Discharge current by what the player was doing */
enum
{
    FIIOX5_DRAIN_SCREEN,     /* screen on */
    FIIOX5_DRAIN_SOUND,      /* dark, playing */
    FIIOX5_DRAIN_DARK,       /* dark and silent, not everything off yet */
    FIIOX5_DRAIN_IDLE,       /* panel, sound and USB off */
    FIIOX5_DRAIN_STATES
};

struct fiiox5_drain
{
    uint32_t samples;
    uint32_t sum;            /* half milliamperes */
    uint32_t min, max;
};

/* From the power thread, twice a second */
void fiiox5_idle_step(bool external_power);
/* Before anything is played; not from an interrupt */
void fiiox5_audio_wake(void);
/* A USB device was lost that was there since then. True when the sound part
 * had just gone to sleep, or was asleep all the time: then it is woken, and
 * stays awake while the player feeds the socket. */
bool fiiox5_audio_keep_awake(long since);
void fiiox5_idle_state(uint32_t *state, struct fiiox5_drain *drain);

/* audiohw-fiio_x5.c */
void fiiox5_audiohw_sleep(void);
void fiiox5_audiohw_wake(void);
/* pcm1792.c: rewrite all registers */
void pcm1792_restore(void);
extern volatile bool fiiox5_audiohw_asleep;

/* power-fiio_x5.c */
void fiiox5_axp_lock(void);
void fiiox5_axp_unlock(void);
int fiiox5_battery_drain(void); /* half milliamperes, < 0 on an error */

/* usbstack/usb.c and usb-jz4760.c */
void fiiox5_usb_park(bool park);
bool fiiox5_usb_parked(void);
void fiiox5_usb_phy(bool on);

#endif /* IDLE_FIIO_X5_H */
