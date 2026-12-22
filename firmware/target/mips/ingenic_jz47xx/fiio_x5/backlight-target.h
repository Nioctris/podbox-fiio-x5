/***************************************************************************
 * Backlight interface for the first-generation FiiO X5.
 ****************************************************************************/

#ifndef BACKLIGHT_TARGET_H
#define BACKLIGHT_TARGET_H

#include <stdbool.h>
#include <stdint.h>

bool backlight_hw_init(void);
void backlight_hw_on(void);
void backlight_hw_off(void);
void backlight_hw_brightness(int brightness);
void backlight_hw_emergency(void);
void backlight_hw_static_test(void);
void fiiox5_backlight_diag_state(uint32_t *state);

#endif /* BACKLIGHT_TARGET_H */
