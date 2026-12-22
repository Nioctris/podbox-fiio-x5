/***************************************************************************
 * Target-gated direct USB S24_LE playback ownership for the FiiO X5.
 ****************************************************************************/
#ifndef PCM_FIIO_X5_DIRECT_H
#define PCM_FIIO_X5_DIRECT_H

#include <stdbool.h>
#include <stddef.h>

#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
void fiiox5_pcm24_claim(void);
/* Dedicated USB-direct clock selector; does not extend local HW_SAMPR_CAPS.
 * False means that a bounded PLL transition failed and was rolled back. */
bool fiiox5_pcm24_set_frequency(unsigned long frequency);
void fiiox5_pcm24_start(const void *addr, size_t size);
void fiiox5_pcm24_stop(void);
void fiiox5_pcm24_release(void);
bool fiiox5_pcm24_active(void);
bool fiiox5_pcm24_owned(void);

/* Implemented by usb_audio.c and called only from the AIC DMA IRQ. */
bool fiiox5_usb_pcm24_get_more(const void **addr, size_t *size);
#endif

#endif
