/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2016 by Roman Stolyarov
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

#include "system.h"
#include "kernel.h"
#include "logf.h"
#include "audio.h"
#include "sound.h"
#include "pcm.h"
#include "pcm-internal.h"
#include "pcm_sink.h"
#include "cpu.h"
#ifdef FIIO_X5
#include "fiio_x5/idle-fiio_x5.h"
#endif
#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
#include "fiio_x5/pcm-fiio-x5-direct.h"
#endif
#ifdef FIIO_X5_PLL172_DIAGNOSTIC
#include "fiio_x5/pll172-diag-fiio-x5.h"
#endif

/****************************************************************************
 ** Playback DMA transfer
 **/

static void sink_dma_postinit(void)
{
    audiohw_postinit();

    /* Flush FIFO */
    __aic_flush_tfifo();
}

static void sink_dma_init(void)
{
    system_enable_irq(DMA_IRQ(DMA_AIC_TX_CHANNEL));

    /* Initialize default register values. */
    audiohw_init();
}

#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
static bool pcm24_direct_owned;
static bool pcm24_direct_active;
#endif

static void sink_set_freq(uint16_t freq)
{
#ifdef FIIO_X5_PLL172_DIAGNOSTIC
    if (fiiox5_pll172_diag_reserved())
        return;
#endif
#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
    if (pcm24_direct_owned)
        return;
#endif
#ifdef FIIO_X5
    fiiox5_audio_wake();
#endif
    audiohw_set_frequency(freq);
}

static const void* playback_address;
#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
static void set_dma24(const void *addr, size_t size)
{
    commit_discard_dcache_range(addr, size);
    REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) = 0;
    REG_DMAC_DSAR(DMA_AIC_TX_CHANNEL) =
        PHYSADDR((unsigned long)addr);
    REG_DMAC_DTAR(DMA_AIC_TX_CHANNEL) = PHYSADDR(AIC_DR);
    REG_DMAC_DTCR(DMA_AIC_TX_CHANNEL) = size / sizeof(uint32_t);
    REG_DMAC_DRSR(DMA_AIC_TX_CHANNEL) = DMAC_DRSR_RS_AICOUT;
    REG_DMAC_DCMD(DMA_AIC_TX_CHANNEL) =
        DMAC_DCMD_SAI | DMAC_DCMD_SWDH_32 | DMAC_DCMD_DS_32BIT |
        DMAC_DCMD_DWDH_32 | DMAC_DCMD_TIE;
    REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) =
        DMAC_DCCSR_NDES | DMAC_DCCSR_EN;
}
#endif

static inline void set_dma(const void *addr, size_t size)
{
    int burst_size;
    logf("%x %d %x", (unsigned int)addr, size, REG_AIC_SR);

    commit_discard_dcache_range(addr, size);

    if(size % 16)
    {
        if(size % 4)
        {
            size /= 2;
            burst_size = DMAC_DCMD_DS_16BIT;
        }
        else
        {
            size /= 4;
            burst_size = DMAC_DCMD_DS_32BIT;
        }
    }
    else
    {
        size /= 16;
        burst_size = DMAC_DCMD_DS_16BYTE;
    }

    REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) = 0;
    REG_DMAC_DSAR(DMA_AIC_TX_CHANNEL)  = PHYSADDR((unsigned long)addr);
    REG_DMAC_DTAR(DMA_AIC_TX_CHANNEL)  = PHYSADDR((unsigned long)AIC_DR);
    REG_DMAC_DTCR(DMA_AIC_TX_CHANNEL)  = size;
    REG_DMAC_DRSR(DMA_AIC_TX_CHANNEL)  = DMAC_DRSR_RS_AICOUT;
    REG_DMAC_DCMD(DMA_AIC_TX_CHANNEL)  = (DMAC_DCMD_SAI | DMAC_DCMD_SWDH_32 | burst_size | DMAC_DCMD_DWDH_16 | DMAC_DCMD_TIE);
    REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) = DMAC_DCCSR_NDES | DMAC_DCCSR_EN;

    playback_address = addr;
}

static inline void play_dma_callback(void)
{
    const void *start;
    size_t size;

    if (pcm_play_dma_complete_callback(PCM_DMAST_OK, &start, &size))
    {
        set_dma(start, size);
        REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) |= DMAC_DCCSR_EN;
        pcm_play_dma_status_callback(PCM_DMAST_STARTED);
    }
}

void DMA_CALLBACK(DMA_AIC_TX_CHANNEL)(void) __attribute__ ((section(".icode")));
void DMA_CALLBACK(DMA_AIC_TX_CHANNEL)(void)
{
    if (REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) & DMAC_DCCSR_AR)
    {
        logf("PCM DMA address error");
        REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) &= ~DMAC_DCCSR_AR;
    }

    if (REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) & DMAC_DCCSR_HLT)
    {
        logf("PCM DMA halt");
        REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) &= ~DMAC_DCCSR_HLT;
    }

    if (REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) & DMAC_DCCSR_TT)
    {
        REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) &= ~DMAC_DCCSR_TT;
#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
        if (pcm24_direct_active)
        {
            const void *start;
            size_t size;
            if (fiiox5_usb_pcm24_get_more(&start, &size))
                set_dma24(start, size);
            return;
        }
#endif
        play_dma_callback();
    }
}

static void sink_dma_stop(void)
{
#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
    if (pcm24_direct_owned)
        return;
#endif
    int flags = disable_irq_save();

    REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) = (REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) | DMAC_DCCSR_HLT) & ~DMAC_DCCSR_EN;

    __dmac_channel_disable_clk(DMA_AIC_TX_CHANNEL);

    __aic_disable_replay();

    restore_irq(flags);
}

static void sink_dma_start(const void *addr, size_t size)
{
#ifdef FIIO_X5_PLL172_DIAGNOSTIC
    if (fiiox5_pll172_diag_reserved())
        return;
#endif
#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
    if (pcm24_direct_owned)
        return;
#endif
#ifdef FIIO_X5
    fiiox5_audio_wake();
#endif
    sink_dma_stop();

    __dmac_channel_enable_clk(DMA_AIC_TX_CHANNEL);

    set_dma(addr, size);

    __aic_enable_replay();

    __dmac_channel_enable_irq(DMA_AIC_TX_CHANNEL);
}

#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
void fiiox5_pcm24_claim(void)
{
#ifdef FIIO_X5_PLL172_DIAGNOSTIC
    if (fiiox5_pll172_diag_reserved())
        return;
#endif
    int flags = disable_irq_save();
    pcm24_direct_owned = true;
    restore_irq(flags);
}

void fiiox5_pcm24_start(const void *addr, size_t size)
{
#ifdef FIIO_X5_PLL172_DIAGNOSTIC
    if (fiiox5_pll172_diag_reserved())
        return;
#endif
    if (!pcm24_direct_owned || addr == NULL || size == 0 ||
        ((uintptr_t)addr & (sizeof(uint32_t) - 1)) != 0 ||
        (size & (sizeof(uint32_t) - 1)) != 0)
        return;
    int flags = disable_irq_save();
    REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) = 0;
    __dmac_channel_enable_clk(DMA_AIC_TX_CHANNEL);
    __aic_enable_unpack16();
    __i2s_set_oss_sample_size(24);
    __aic_flush_tfifo();
    __aic_unflush_tfifo();
    pcm24_direct_active = true;
    set_dma24(addr, size);
    __aic_enable_replay();
    __dmac_channel_enable_irq(DMA_AIC_TX_CHANNEL);
    restore_irq(flags);
}

void fiiox5_pcm24_stop(void)
{
    int flags = disable_irq_save();
    if (pcm24_direct_active)
    {
        __dmac_channel_disable_irq(DMA_AIC_TX_CHANNEL);
        REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) =
            (REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) | DMAC_DCCSR_HLT) &
            ~DMAC_DCCSR_EN;
        unsigned int timeout = 100000;
        while (__aic_get_transmit_resident() != 0 && --timeout != 0) { }
        __aic_disable_replay();
        __aic_flush_tfifo();
        __aic_unflush_tfifo();
        /* Clear stale channel and controller completion/error state while IRQ
         * dispatch is masked. */
        __dmac_channel_clear_transmit_end(DMA_AIC_TX_CHANNEL);
        __dmac_channel_clear_count_terminated(DMA_AIC_TX_CHANNEL);
        __dmac_channel_clear_address_error(DMA_AIC_TX_CHANNEL);
        __dmac_channel_clear_transmit_halt(DMA_AIC_TX_CHANNEL);
        REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) = 0;
        __dmac_channel_disable_clk(DMA_AIC_TX_CHANNEL);
        pcm24_direct_active = false;
    }

    if (pcm24_direct_owned)
    {
        /* Restore the complete disabled ordinary PCM contract even if alt1
         * ended before its prebuffer ever started direct DMA. */
        __i2s_set_oss_sample_size(16);
        __aic_enable_unpack16();
        REG_DMAC_DCMD(DMA_AIC_TX_CHANNEL) =
            DMAC_DCMD_SAI | DMAC_DCMD_SWDH_32 | DMAC_DCMD_DS_16BYTE |
            DMAC_DCMD_DWDH_16 | DMAC_DCMD_TIE;
        REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) = 0;
    }
    restore_irq(flags);
}

void fiiox5_pcm24_release(void)
{
    int flags = disable_irq_save();
    pcm24_direct_owned = false;
    restore_irq(flags);
}

bool fiiox5_pcm24_active(void)
{
    return pcm24_direct_active;
}

bool fiiox5_pcm24_owned(void)
{
    return pcm24_direct_owned;
}
#endif

static unsigned int play_lock = 0;
static void sink_lock(void)
{
    int flags = disable_irq_save();

    if (++play_lock == 1
#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
        && !pcm24_direct_owned
#endif
       )
        __dmac_channel_disable_irq(DMA_AIC_TX_CHANNEL);

    restore_irq(flags);
}

static void sink_unlock(void)
{
    int flags = disable_irq_save();

    if (--play_lock == 0
#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
        && !pcm24_direct_owned
#endif
       )
        __dmac_channel_enable_irq(DMA_AIC_TX_CHANNEL);

    restore_irq(flags);
}

struct pcm_sink builtin_pcm_sink = {
    .caps = {
        .samprs       = hw_freq_sampr,
        .num_samprs   = HW_NUM_FREQ,
        .default_freq = HW_FREQ_DEFAULT,
        .volume_type  = PCM_NATIVE_VOLUME_TYPE,
    },
    .ops = {
        .init     = sink_dma_init,
        .postinit = sink_dma_postinit,
        .set_freq = sink_set_freq,
        .lock     = sink_lock,
        .unlock   = sink_unlock,
        .play     = sink_dma_start,
        .stop     = sink_dma_stop,
    },
};
