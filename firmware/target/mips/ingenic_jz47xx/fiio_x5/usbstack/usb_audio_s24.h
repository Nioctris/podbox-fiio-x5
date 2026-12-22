/***************************************************************************
 * Pure packed S24_LE to JZ AIC 24-in-32 expansion.
 ****************************************************************************/
#ifndef USB_AUDIO_S24_H
#define USB_AUDIO_S24_H

#include <stddef.h>
#include <stdint.h>

static inline size_t usb_audio_s24le_expand(const unsigned char *src,
                                            size_t bytes,
                                            uint32_t *dst)
{
    size_t samples = bytes / 3;
    for (size_t i = 0; i < samples; ++i)
    {
        dst[i] = src[i * 3] | ((uint32_t)src[i * 3 + 1] << 8) |
                 ((uint32_t)src[i * 3 + 2] << 16);
    }
    return samples;
}

#endif
