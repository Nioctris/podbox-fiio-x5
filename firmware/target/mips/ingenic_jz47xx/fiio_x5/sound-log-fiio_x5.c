/***************************************************************************
 * The state of the sound hardware while music plays, written to
 * /.rockbox/x5sound.txt: five seconds into the first playback, and again
 * after 30 seconds. For finding out why a build is silent on the player.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

#include "config.h"
#ifndef SIMULATOR
#include <stdlib.h>
#include "system.h"
#include "kernel.h"
#include "cpu.h"
#include "file.h"
#include "i2c.h"
#include "pcm.h"
#include "pcm_mixer.h"
#include "sound.h"
#include "version.h"

#define LOG_FILE "/.rockbox/x5sound.txt"
#define AXP192_ADDR 0x34

extern void fiiox5_audio_clock_state(unsigned int *state);

static long log_stack[(DEFAULT_STACK_SIZE + 0x1000) / sizeof(long)];

static int buffer_peak(size_t *bytes)
{
    int count, peak = 0;
    const int16_t *pcm = mixer_channel_get_buffer(PCM_MIXER_CHAN_PLAYBACK,
                                                  &count);

    *bytes = mixer_channel_get_bytes_waiting(PCM_MIXER_CHAN_PLAYBACK);
    for (int i = 0; pcm && i < count * 2; i++)
        peak = MAX(peak, abs(pcm[i]));
    return peak;
}

static void write_state(int seconds)
{
    static const unsigned char supply[] =
        { 0x00, 0x01, 0x12, 0x28, 0x33, 0x82, 0x90, 0x91 };
    unsigned int clock[7];
    unsigned char value;
    size_t waiting;
    int fd = open(LOG_FILE, O_WRONLY | O_CREAT | O_APPEND, 0666);

    if (fd < 0)
        return;
    fdprintf(fd, "%s, %d s of playback, tick %ld\n", rbversion, seconds,
             current_tick);
    fiiox5_audio_clock_state(clock);
    fdprintf(fd, "clock fs %u source %u pll0 %u cppcr1 %08x i2scdr %08x "
             "i2sdiv %u cppcr0 %08x\n", clock[0], clock[1], clock[2],
             clock[3], clock[4], clock[5], clock[6]);
    fdprintf(fd, "gates %08x %08x cpccr %08x lcr %08x\n",
             (unsigned)REG_CPM_CLKGR0, (unsigned)REG_CPM_CLKGR1,
             (unsigned)REG_CPM_CPCCR, (unsigned)REG_CPM_LCR);
    for (int port = 0; port < 6; port++)
        fdprintf(fd, "port %c pin %08x dat %08x fun %08x sel %08x dir %08x "
                 "trg %08x\n", 'A' + port,
                 (unsigned)REG_GPIO_PXPIN(port), (unsigned)REG_GPIO_PXDAT(port),
                 (unsigned)REG_GPIO_PXFUN(port), (unsigned)REG_GPIO_PXSEL(port),
                 (unsigned)REG_GPIO_PXDIR(port), (unsigned)REG_GPIO_PXTRG(port));
    for (int i = 0; i < 4; i++)
    {
        int peak = buffer_peak(&waiting);

        fdprintf(fd, "aic fr %08x cr %08x i2scr %08x sr %08x dma sar %08x "
                 "tcr %x csr %08x cmd %08x ctl %08x cke %x peak %d wait %lu\n",
                 (unsigned)REG_AIC_FR, (unsigned)REG_AIC_CR,
                 (unsigned)REG_AIC_I2SCR, (unsigned)REG_AIC_SR,
                 (unsigned)REG_DMAC_DSAR(0), (unsigned)REG_DMAC_DTCR(0),
                 (unsigned)REG_DMAC_DCCSR(0), (unsigned)REG_DMAC_DCMD(0),
                 (unsigned)REG_DMAC_DMACR(0), (unsigned)REG_DMAC_DMACKE(0),
                 peak, (unsigned long)waiting);
        sleep(HZ/7);
    }
    fdprintf(fd, "axp192");
    for (unsigned i = 0; i < ARRAYLEN(supply); i++)
    {
        int result = i2c_readmem(AXP192_ADDR, supply[i], &value, 1);

        fdprintf(fd, result ? " %02x=error" : " %02x=%02x", supply[i], value);
    }
    fdprintf(fd, "\nvolume %d (%d to %d)\n\n", sound_current(SOUND_VOLUME),
             sound_min(SOUND_VOLUME), sound_max(SOUND_VOLUME));
    close(fd);
}

static void log_thread(void)
{
    int played = 0;

    while (played < 30)
    {
        sleep(HZ);
        if (mixer_channel_status(PCM_MIXER_CHAN_PLAYBACK) != CHANNEL_PLAYING)
            continue;
        if (++played == 5 || played == 30)
            write_state(played);
    }
}

void fiiox5_sound_log_init(void)
{
    create_thread(log_thread, log_stack, sizeof(log_stack), 0, "sound log"
                  IF_PRIO(, PRIORITY_BACKGROUND) IF_COP(, CPU));
}
#endif /* !SIMULATOR */
