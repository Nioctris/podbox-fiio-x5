#ifndef FIIOX5_USB_UI_H
#define FIIOX5_USB_UI_H

const char *fiiox5_usb_mode_name(int mode);
int fiiox5_usb_dac_screen(void);

/* Asks for the mode, takes it and opens its screen; in general_settings.c */
int fiiox5_usb_mode_menu(void);

/* The menu of that screen, in general_settings.c, and its item for recording */
int fiiox5_usb_dac_menu(void);
int fiiox5_usb_record_toggle(void);
bool fiiox5_usb_record_wanted(void);

#endif
