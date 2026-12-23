/***************************************************************************
 * Board-specific PCM1792A control for the first-generation FiiO X5.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 ****************************************************************************/

#include "config.h"
#include "audio.h"
#include "cpu.h"
#include "i2c.h"
#include "kernel.h"
#include "pcm1792.h"
#include "usb-host-fiio_x5.h"
#include "idle-fiio_x5.h"
#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
#include "pcm-fiio-x5-direct.h"
#endif

#define GPIO_PCM1792_MD (32 * 1 + 21)
#define GPIO_PCM1792_MC (32 * 1 + 28)
#define GPIO_PCM1792_ML (32 * 1 + 29)
#define GPIO_LINE_MUTE  (32 * 0 + 25)
#define GPIO_HP_MUTE    (32 * 1 + 12)
#define GPIO_HP_POWER   (32 * 5 + 5)
#define GPIO_I2S_ROUTE0 (32 * 4 + 6)
#define GPIO_I2S_ROUTE1 (32 * 5 + 9)
#define GPIO_ANALOG_POWER (32 * 2 + 28)

#define AXP192_ADDR 0x34
#define AXP192_OUTPUT_CTRL 0x12
#define AXP192_LDO2_ENABLE (1 << 2)

static unsigned char axp_output_ctrl_saved;
static bool axp_output_ctrl_valid;
static bool axp_ldo2_changed;

void pll1_init(unsigned int freq);
bool pll1_init_bounded(unsigned int freq, unsigned int poll_limit,
                       bool *previous_restored);
void pll1_disable(void);

static void analog_power_enable(void)
{
    unsigned char value;
    unsigned char write_buf[2];

    axp_output_ctrl_valid = false;
    axp_ldo2_changed = false;

    if (i2c_readmem(AXP192_ADDR, AXP192_OUTPUT_CTRL, &value, 1) == 0)
    {
        axp_output_ctrl_saved = value;
        axp_output_ctrl_valid = true;

        if (!(value & AXP192_LDO2_ENABLE))
        {
            write_buf[0] = AXP192_OUTPUT_CTRL;
            write_buf[1] = value | AXP192_LDO2_ENABLE;
            axp_ldo2_changed = i2c_write(AXP192_ADDR, write_buf, 2) == 0;
        }
    }

    __gpio_as_output(GPIO_ANALOG_POWER);
    __gpio_set_pin(GPIO_ANALOG_POWER);
    mdelay(10);
}

static void analog_power_restore(void)
{
    unsigned char write_buf[2];

    if (axp_output_ctrl_valid && axp_ldo2_changed)
    {
        write_buf[0] = AXP192_OUTPUT_CTRL;
        write_buf[1] = axp_output_ctrl_saved;
        i2c_write(AXP192_ADDR, write_buf, 2);
    }

    /* A USB device may be fed from the same supply */
    if (!fiiox5_usb_supply_on)
        __gpio_clear_pin(GPIO_ANALOG_POWER);
}

void pcm1792_set_ml_dir(const int dir)
{
    if (dir)
        __gpio_as_input(GPIO_PCM1792_ML);
    else
        __gpio_as_output(GPIO_PCM1792_ML);

    __gpio_as_output(GPIO_PCM1792_MC);
    __gpio_as_output(GPIO_PCM1792_MD);
}

void pcm1792_set_ml(const int value)
{
    if (value)
        __gpio_set_pin(GPIO_PCM1792_ML);
    else
        __gpio_clear_pin(GPIO_PCM1792_ML);
}

void pcm1792_set_mc(const int value)
{
    if (value)
        __gpio_set_pin(GPIO_PCM1792_MC);
    else
        __gpio_clear_pin(GPIO_PCM1792_MC);
}

void pcm1792_set_md(const int value)
{
    if (value)
        __gpio_set_pin(GPIO_PCM1792_MD);
    else
        __gpio_clear_pin(GPIO_PCM1792_MD);
}

void pcm1792_target_init(void)
{
    __gpio_as_output(GPIO_LINE_MUTE);
    __gpio_as_output(GPIO_HP_MUTE);
    __gpio_as_output(GPIO_HP_POWER);
    __gpio_set_pin(GPIO_LINE_MUTE);
    __gpio_set_pin(GPIO_HP_MUTE);

    analog_power_enable();
    __gpio_set_pin(GPIO_HP_POWER);

    /* Select the PCM/I2S path instead of the S/PDIF path. */
    __gpio_as_output(GPIO_I2S_ROUTE0);
    __gpio_as_output(GPIO_I2S_ROUTE1);
    __gpio_clear_pin(GPIO_I2S_ROUTE0);
    __gpio_set_pin(GPIO_I2S_ROUTE1);

    pcm1792_set_ml_dir(0);
    pcm1792_set_md(1);
    pcm1792_set_mc(1);
    pcm1792_set_ml(1);

    /* These pin functions match the stock X5 firmware. */
    __gpio_as_func1(3 * 32 + 12); /* BCLK */
    __gpio_as_func0(3 * 32 + 13); /* LRCLK */
    __gpio_as_func2(4 * 32 + 5);  /* MCLK */
    __gpio_as_func0(4 * 32 + 7);  /* SDATA out */

    __cpm_select_i2sclk_pll();
    __cpm_select_i2sclk_pll1();
    __cpm_enable_pll_change();
    __cpm_set_i2sdiv(15 - 1);
    __cpm_start_aic();

    __aic_play_lastsample();
    __i2s_enable_sclk();
    __i2s_external_codec();
    __i2s_select_i2s();
    __i2s_as_master();
    __i2s_enable_transmit_dma();
    __i2s_set_transmit_trigger(24);
    __i2s_set_oss_sample_size(16);
    __i2s_set_i2sdiv(4 - 1);
    __i2s_enable();
}

static void pcm1792_target_apply_clock(unsigned int pll1_speed,
                                        unsigned short mclk_div,
                                        unsigned short bclk_div)
{
    audiohw_mute();
    __i2s_stop_bitclk();
    pll1_init(pll1_speed);
    __cpm_select_i2sclk_pll();
    __cpm_select_i2sclk_pll1();
    __cpm_enable_pll_change();
    __cpm_set_i2sdiv(mclk_div - 1);
    __i2s_set_i2sdiv(bclk_div - 1);
    __i2s_start_bitclk();
    mdelay(20);
    audiohw_unmute();
}

/* Exact audio clocks copied from the stock FW2.7 table at 0x802f13c0
 * (re/AUDIO_SD_STOCK_RU.md). Stock feeds PLL1 from PLL0 (P1SCS) through
 * the P1SDIV source divider, which gives exact 48/96/192 kHz and <=36 ppm
 * for the 44.1 kHz family. Rows are keyed by the inherited PLL0 frequency
 * (Rockbox does not reprogram PLL0 on the X5; it is normally 576 MHz).
 * Each row was checked offline: fs = PLL0/(P1SDIV+1)*2M/(N*OD)
 * /(I2SCDR+1)/(I2SDIV+1)/64. i2sdiv is the line/headset (div_a) column. */
struct fiiox5_stock_clk {
    unsigned short pll0_mhz;
    unsigned int fs;
    unsigned int cppcr1;
    unsigned short i2scdr;
    unsigned char i2sdiv;
};

static const struct fiiox5_stock_clk fiiox5_stock_clks[] = {
    { 288,  44100, 0x62291200, 0x018, 3 }, /* PLL1 282.240 MHz, MCLK 256fs,  +0 ppm */
    { 288,  48000, 0x10150400, 0x018, 3 }, /* PLL1 307.200 MHz, MCLK 256fs,  +0 ppm */
    { 288,  88200, 0x62151200, 0x018, 3 }, /* PLL1 564.480 MHz, MCLK 256fs,  +0 ppm */
    { 288,  96000, 0x20150400, 0x018, 3 }, /* PLL1 614.400 MHz, MCLK 256fs,  +0 ppm */
    { 288, 176400, 0x62151200, 0x018, 1 }, /* PLL1 564.480 MHz, MCLK 128fs,  +0 ppm */
    { 288, 192000, 0x20150400, 0x018, 1 }, /* PLL1 614.400 MHz, MCLK 128fs,  +0 ppm */
    { 336,  44100, 0x2a290800, 0x018, 3 }, /* PLL1 282.240 MHz, MCLK 256fs,  +0 ppm */
    { 336,  48000, 0x201d0800, 0x018, 3 }, /* PLL1 307.200 MHz, MCLK 256fs,  +0 ppm */
    { 336,  88200, 0x2a150800, 0x018, 3 }, /* PLL1 564.480 MHz, MCLK 256fs,  +0 ppm */
    { 336,  96000, 0x40150c00, 0x018, 3 }, /* PLL1 614.400 MHz, MCLK 256fs,  +0 ppm */
    { 336, 176400, 0x2a150800, 0x018, 1 }, /* PLL1 564.480 MHz, MCLK 128fs,  +0 ppm */
    { 336, 192000, 0x40150c00, 0x018, 1 }, /* PLL1 614.400 MHz, MCLK 128fs,  +0 ppm */
    { 384,  44100, 0x4c151400, 0x02e, 3 }, /* PLL1 530.618 MHz, MCLK 256fs, +13 ppm */
    { 384,  48000, 0x08290800, 0x004, 3 }, /* PLL1  61.440 MHz, MCLK 256fs,  +0 ppm */
    { 384,  88200, 0x4c155c00, 0x00a, 1 }, /* PLL1 124.187 MHz, MCLK 128fs, +13 ppm */
    { 384,  96000, 0x303d0800, 0x013, 1 }, /* PLL1 245.760 MHz, MCLK 128fs,  +0 ppm */
    { 384, 176400, 0x7c0d4800, 0x012, 1 }, /* PLL1 428.973 MHz, MCLK 128fs, -74 ppm */
    { 384, 192000, 0x303e3000, 0x000, 1 }, /* PLL1  24.576 MHz, MCLK 128fs,  +0 ppm */
    { 432,  44100, 0x62151200, 0x04a, 3 }, /* PLL1 846.720 MHz, MCLK 256fs,  +0 ppm */
    { 432,  48000, 0x20150800, 0x02c, 3 }, /* PLL1 552.960 MHz, MCLK 256fs,  +0 ppm */
    { 432,  88200, 0x62151c00, 0x018, 3 }, /* PLL1 564.480 MHz, MCLK 256fs,  +0 ppm */
    { 432,  96000, 0x40151000, 0x018, 3 }, /* PLL1 614.400 MHz, MCLK 256fs,  +0 ppm */
    { 432, 176400, 0x62151c00, 0x018, 1 }, /* PLL1 564.480 MHz, MCLK 128fs,  +0 ppm */
    { 432, 192000, 0x40151000, 0x018, 1 }, /* PLL1 614.400 MHz, MCLK 128fs,  +0 ppm */
    { 480,  44100, 0x7a0d2400, 0x05a, 3 }, /* PLL1 1027.368 MHz, MCLK 256fs, +14 ppm */
    { 480,  48000, 0x10150800, 0x018, 3 }, /* PLL1 307.200 MHz, MCLK 256fs,  +0 ppm */
    { 480,  88200, 0x7a0d2400, 0x05a, 1 }, /* PLL1 1027.368 MHz, MCLK 128fs, +14 ppm */
    { 480,  96000, 0x20150800, 0x018, 3 }, /* PLL1 614.400 MHz, MCLK 256fs,  +0 ppm */
    { 480, 192000, 0x20150800, 0x018, 1 }, /* PLL1 614.400 MHz, MCLK 128fs,  +0 ppm */
    { 528,  44100, 0x1a0a0e00, 0x025, 3 }, /* PLL1 429.000 MHz, MCLK 256fs, -11 ppm */
    { 528,  48000, 0x7c0a4800, 0x023, 3 }, /* PLL1 442.378 MHz, MCLK 256fs, +23 ppm */
    { 528,  88200, 0x1a0a0e00, 0x025, 1 }, /* PLL1 429.000 MHz, MCLK 128fs, -11 ppm */
    { 528,  96000, 0x7c0a4800, 0x011, 3 }, /* PLL1 442.378 MHz, MCLK 256fs, +23 ppm */
    { 528, 176400, 0x1a0a0e00, 0x012, 1 }, /* PLL1 429.000 MHz, MCLK 128fs, -11 ppm */
    { 528, 192000, 0x7c0a4800, 0x011, 1 }, /* PLL1 442.378 MHz, MCLK 128fs, +23 ppm */
    { 576,  44100, 0x6a0a3200, 0x033, 3 }, /* PLL1 587.077 MHz, MCLK 256fs, +30 ppm */
    { 576,  48000, 0x20110800, 0x04a, 3 }, /* PLL1 921.600 MHz, MCLK 256fs,  +0 ppm */
    { 576,  88200, 0x5a093600, 0x028, 3 }, /* PLL1 925.714 MHz, MCLK 256fs, -36 ppm */
    { 576,  96000, 0x20160800, 0x00e, 3 }, /* PLL1 368.640 MHz, MCLK 256fs,  +0 ppm */
    { 576, 176400, 0x62152600, 0x018, 1 }, /* PLL1 564.480 MHz, MCLK 128fs,  +0 ppm */
    { 576, 192000, 0x20160800, 0x00e, 1 }, /* PLL1 368.640 MHz, MCLK 128fs,  +0 ppm */
    { 600,  44100, 0x6e094800, 0x04e, 3 }, /* PLL1 891.892 MHz, MCLK 256fs, +15 ppm */
};

#define FIIOX5_STOCK_PLL1_LOCK_POLLS 1000000U

/* Exported for the Dev "audioclk" command. */
static volatile unsigned int fiiox5_clk_last_fs;
static volatile unsigned int fiiox5_clk_last_source; /* 0 none, 1 stock, 2 fallback, 3 stock lock fail */
static volatile unsigned int fiiox5_clk_last_pll0_mhz;

void fiiox5_audio_clock_state(unsigned int *state)
{
    state[0] = fiiox5_clk_last_fs;
    state[1] = fiiox5_clk_last_source;
    state[2] = fiiox5_clk_last_pll0_mhz;
    state[3] = REG_CPM_CPPCR1;
    state[4] = REG_CPM_I2SCDR;
    state[5] = REG_AIC_I2SDIV;
    state[6] = REG_CPM_CPPCR0;
}

static const struct fiiox5_stock_clk *fiiox5_stock_clk_find(unsigned int fs)
{
    unsigned int pll0_mhz = (__cpm_get_pllout() + 500000) / 1000000;
    fiiox5_clk_last_pll0_mhz = pll0_mhz;

    for (unsigned int i = 0; i < ARRAYLEN(fiiox5_stock_clks); i++)
    {
        if (fiiox5_stock_clks[i].fs == fs &&
            fiiox5_stock_clks[i].pll0_mhz == pll0_mhz)
            return &fiiox5_stock_clks[i];
    }
    return NULL;
}

/* Same register order as stock FUN_8001e718: I2SCDR, CPPCR1, CPCCR.CE,
 * wait PLL1S, then AIC I2SDIV. Returns false (and restores the previous
 * PLL1 setting) if PLL1 does not report stable within the poll bound. */
static bool pcm1792_target_apply_stock_clock(const struct fiiox5_stock_clk *c)
{
    unsigned int old_cppcr1 = REG_CPM_CPPCR1;
    unsigned int old_i2scdr = REG_CPM_I2SCDR;
    unsigned int polls = FIIOX5_STOCK_PLL1_LOCK_POLLS;

    audiohw_mute();
    __i2s_stop_bitclk();

    REG_CPM_I2SCDR = I2SCDR_I2CS | I2SCDR_I2PCS | c->i2scdr;
    REG_CPM_CPPCR1 = c->cppcr1 | CPPCR1_P1SCS | CPPCR1_PLL1EN;
    __cpm_enable_pll_change();
    while (!(REG_CPM_CPPCR1 & CPPCR1_PLL1S) && --polls)
        ;

    if (!polls)
    {
        REG_CPM_CPPCR1 = old_cppcr1;
        REG_CPM_I2SCDR = old_i2scdr;
        __cpm_enable_pll_change();
        polls = FIIOX5_STOCK_PLL1_LOCK_POLLS;
        while (!(REG_CPM_CPPCR1 & CPPCR1_PLL1S) && --polls)
            ;
        return false;
    }

    __i2s_set_i2sdiv(c->i2sdiv);
    __i2s_start_bitclk();
    mdelay(20);
    audiohw_unmute();
    return true;
}

static int last_fsel = -1;

void pcm1792_target_set_frequency(int fsel)
{
    last_fsel = fsel;
    unsigned int pll1_speed;
    unsigned short mclk_div;
    unsigned short bclk_div;

    static const unsigned int fsel_rate[] = {
        [HW_FREQ_44] = 44100, [HW_FREQ_48] = 48000,
        [HW_FREQ_88] = 88200, [HW_FREQ_96] = 96000,
    };
    const struct fiiox5_stock_clk *stock;

    if (fsel >= 0 && fsel < (int)ARRAYLEN(fsel_rate) && fsel_rate[fsel])
    {
        fiiox5_clk_last_fs = fsel_rate[fsel];
        stock = fiiox5_stock_clk_find(fsel_rate[fsel]);
        if (stock)
        {
            if (pcm1792_target_apply_stock_clock(stock))
            {
                fiiox5_clk_last_source = 1;
                return;
            }
            fiiox5_clk_last_source = 3;
        }
        else
            fiiox5_clk_last_source = 2;
    }

    switch (fsel) {
    case HW_FREQ_44:
        /* Keeping PLL1 at 508 MHz gives its integer M/N stage much finer
         * resolution than requesting the divided 169.3 MHz clock. */
        pll1_speed = 508000000;
        mclk_div = 45;
        bclk_div = 4;
        break;
    case HW_FREQ_88:
        /* Double-rate uses the same 44.1-kHz-family MCLK and a doubled BCLK. */
        pll1_speed = 508000000;
        mclk_div = 45;
        bclk_div = 2;
        break;
    case HW_FREQ_48:
        pll1_speed = 516000000 / 2 / 3;
        mclk_div = 7;
        bclk_div = 4;
        break;
    case HW_FREQ_96:
        /* Same 12.2857 MHz MCLK as 48 kHz; BCLK becomes 64fs at 96 kHz. */
        pll1_speed = 516000000 / 2 / 3;
        mclk_div = 7;
        bclk_div = 2;
        break;
    default:
        return;
    }

    pcm1792_target_apply_clock(pll1_speed, mclk_div, bclk_div);
}

#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
#define USB_DIRECT_PLL1_LOCK_POLLS 1000000U

static bool pcm1792_target_apply_clock_bounded(unsigned int pll1_speed,
                                                unsigned short mclk_div,
                                                unsigned short bclk_div)
{
    bool previous_restored;

    audiohw_mute();
    __i2s_stop_bitclk();
    if (!pll1_init_bounded(pll1_speed, USB_DIRECT_PLL1_LOCK_POLLS,
                           &previous_restored))
    {
        /* Dividers were deliberately not touched. Resume/unmute only if the
         * bounded rollback also observed the previous PLL locked; otherwise
         * fail silent while USB control remains alive. */
        if (previous_restored)
        {
            __i2s_start_bitclk();
            audiohw_unmute();
        }
        return false;
    }

    __cpm_select_i2sclk_pll();
    __cpm_select_i2sclk_pll1();
    __cpm_enable_pll_change();
    __cpm_set_i2sdiv(mclk_div - 1);
    __i2s_set_i2sdiv(bclk_div - 1);
    __i2s_start_bitclk();
    mdelay(20);
    audiohw_unmute();
    return true;
}

bool fiiox5_pcm24_set_frequency(unsigned long frequency)
{
    if (frequency == 192000)
    {
        /* Same exact M/N as the validated 86-MHz 48/96-kHz clock, with only
         * OD changed from 8 to 4: 172 MHz / 7 / 2 / 64 = 191964.286 Hz.
         * v128's non-locking 516-MHz request is prohibited. */
        return pcm1792_target_apply_clock_bounded(172000000, 7, 2);
    }
    else if (frequency == 48000)
    {
        /* Exact ordinary v126/v127 clock baseline restored on every stop. */
        pcm1792_target_apply_clock(516000000 / 2 / 3, 7, 4);
        return true;
    }

    return false;
}
#endif

void audiohw_postinit(void)
{
    mdelay(25);
    __gpio_clear_pin(GPIO_LINE_MUTE);
    mdelay(25);
    __gpio_clear_pin(GPIO_HP_MUTE);
}

volatile bool fiiox5_audiohw_asleep;

/* As audiohw_close(), but the AIC keeps its clock: its registers are used
 * when sound is stopped or started. */
void fiiox5_audiohw_sleep(void)
{
    audiohw_mute();
    __gpio_set_pin(GPIO_LINE_MUTE);
    __gpio_set_pin(GPIO_HP_MUTE);
    mdelay(5);
    fiiox5_audiohw_asleep = true;
    audiohw_unmute(); /* only noted, for pcm1792_restore() */
    __gpio_clear_pin(GPIO_HP_POWER);
    __i2s_disable();
    pll1_disable();
    analog_power_restore();
}

/* The same steps as at the start; the outputs stay muted until the end */
void fiiox5_audiohw_wake(void)
{
    pcm1792_target_init();
    fiiox5_audiohw_asleep = false;
    pcm1792_restore();
    if (last_fsel >= 0)
        pcm1792_target_set_frequency(last_fsel);
    audiohw_postinit();
    __aic_flush_tfifo();
}

void audiohw_close(void)
{
    audiohw_mute();
    __gpio_set_pin(GPIO_LINE_MUTE);
    __gpio_set_pin(GPIO_HP_MUTE);
    mdelay(5);
    __gpio_clear_pin(GPIO_HP_POWER);
    __i2s_disable();
    __cpm_stop_aic();
    pll1_disable();
    analog_power_restore();
}
