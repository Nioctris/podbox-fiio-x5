/***************************************************************************
 * Button definitions for the first-generation FiiO X5.
 ****************************************************************************/

#ifndef BUTTON_TARGET_H
#define BUTTON_TARGET_H

#define BUTTON_POWER       0x00000001
#define BUTTON_SELECT      0x00000002
#define BUTTON_SHORTCUT    0x00000004
#define BUTTON_BACK        0x00000008
#define BUTTON_PREV        0x00000010
#define BUTTON_NEXT        0x00000020
#define BUTTON_VOL_UP      0x00000040
#define BUTTON_VOL_DOWN    0x00000080
#define BUTTON_SCROLL_FWD  0x00000100
#define BUTTON_SCROLL_BACK 0x00000200

/* Reuse the established non-touch keymap names. */
/* PodBox speaks of the iPod's five buttons */
#define BUTTON_PLAY   BUTTON_SHORTCUT
#define BUTTON_MENU   BUTTON_BACK
#define BUTTON_HOME   BUTTON_BACK
#define BUTTON_OPTION BUTTON_SHORTCUT
#define BUTTON_PWRALT BUTTON_POWER
#define BUTTON_LEFT   BUTTON_PREV
#define BUTTON_RIGHT  BUTTON_NEXT

bool button_hold(void);

#define BUTTON_MAIN (BUTTON_POWER | BUTTON_SELECT | BUTTON_SHORTCUT | \
                     BUTTON_BACK | BUTTON_PREV | BUTTON_NEXT | \
                     BUTTON_VOL_UP | BUTTON_VOL_DOWN | \
                     BUTTON_SCROLL_FWD | BUTTON_SCROLL_BACK)

#define POWEROFF_BUTTON BUTTON_POWER
#define POWEROFF_COUNT  30
/* and a tap of it is for the screen */
#define POWER_BUTTON_SCREEN_OFF
/* Held together with POWEROFF_BUTTON: reboot. The boot chain starts Rockbox
 * again if this one is still held. */
#define POWEROFF_REBOOT_BUTTON BUTTON_SHORTCUT

#endif /* BUTTON_TARGET_H */
