/***************************************************************************
 * USB charging policy of the first FiiO X5 (AXP192).
 ****************************************************************************/

#ifndef POWER_FIIO_X5_H
#define POWER_FIIO_X5_H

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

#endif /* POWER_FIIO_X5_H */
