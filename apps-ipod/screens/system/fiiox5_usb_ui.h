#ifndef FIIOX5_USB_UI_H
#define FIIOX5_USB_UI_H

const char *fiiox5_usb_mode_name(int mode);
int fiiox5_usb_dac_screen(void);
bool fiiox5_usb_mode_screen(void);

/* The Files screen, for usb_screen.c */
void fiiox5_usb_files_open(void);
void fiiox5_usb_files_update(void);
int fiiox5_usb_files_pace(void); /* ticks to the next update */
void fiiox5_usb_files_back(void);
void fiiox5_usb_files_close(void);
/* The mode to go back to afterwards, and going there */
void fiiox5_usb_files_entered_from(int mode);
void fiiox5_usb_files_return(void);

/* Asks for the mode, takes it and opens its screen; in general_settings.c */
int fiiox5_usb_mode_menu(void);

/* The menu of that screen, in general_settings.c, and its item for recording */
int fiiox5_usb_dac_menu(void);
int fiiox5_usb_record_toggle(void);
bool fiiox5_usb_record_wanted(void);

#endif
