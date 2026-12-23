/***************************************************************************
 * USB charging policy of the first FiiO X5 (AXP192).
 ****************************************************************************/

#ifndef POWER_FIIO_X5_H
#define POWER_FIIO_X5_H

#include <stdbool.h>

/* Same order as the choices in settings_list.c */
enum
{
    FIIOX5_CHARGE_ALWAYS,
    FIIOX5_CHARGE_NOT_DAC,
    FIIOX5_CHARGE_NEVER,
};

enum
{
    FIIOX5_CURRENT_AUTO, /* as X-Boot left it */
    FIIOX5_CURRENT_500MA,
    FIIOX5_CURRENT_100MA,
};

void fiiox5_set_usb_charging(int policy);
void fiiox5_set_usb_current(int policy);
void fiiox5_power_restore(void); /* interrupts must be disabled */
void fiiox5_charge_debug_state(int *state);
/* Something on the socket's supply, from outside or from the player */
bool fiiox5_external_power(void);
/* On the power chip's VBUS or ACIN input, in mV; < 0 on an error */
int fiiox5_usb_voltage(bool acin);

#endif /* POWER_FIIO_X5_H */
