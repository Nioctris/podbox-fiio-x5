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

/* What the computer does with the cards, since Files was connected */
struct fiiox5_files_activity
{
    bool used;                  /* it sent a command */
    bool ejected[2];            /* it ejected this card */
    uint32_t read_kb, written_kb;
    long last_read, last_write; /* ticks; valid if the total is not 0 */
    int last_card;
    uint32_t free_clusters[2];  /* as the computer noted it, or */
#define FIIOX5_FREE_UNKNOWN 0xffffffff
};
/* The FAT32 FSInfo sector to take free_clusters from, 0 for none */
void fiiox5_usb_files_watch(int card, uint32_t fsinfo_sector);
void fiiox5_usb_files_activity(struct fiiox5_files_activity *out);

#endif
