/*
 * USB log and speed setting of the FiiO X5, see usb-jz4760.c.
 */
#ifndef USB_FIIO_X5_H
#define USB_FIIO_X5_H

#include <stdbool.h>
#include <stdint.h>

#define FIIOX5_USB_LOG_EVENTS 400
#define FIIOX5_USB_LOG_WORDS 5 /* time (tick << 16 | us timer), event,
                                * three values */

/* Returns the number of events; copies one if index is below that. */
unsigned int fiiox5_usb_log_get(unsigned int index, uint32_t *entry);

/* Since USB DAC mode was entered */
void fiiox5_usb_link_state(uint32_t *resets, uint32_t *setups);

/* USB DAC mode. AUTO starts at high speed and falls back to full speed if no
 * request of the host arrives. */
enum
{
    FIIOX5_USB_SPEED_AUTO,
    FIIOX5_USB_SPEED_HIGH,
    FIIOX5_USB_SPEED_FULL,
};
void fiiox5_set_usb_speed(int speed);

#endif
