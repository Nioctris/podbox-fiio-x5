/***************************************************************************
 * SD wiring for the first-generation FiiO X5.
 ****************************************************************************/

#ifndef ATA_SD_TARGET_H
#define ATA_SD_TARGET_H

#include "cpu.h"
#include "system.h"

#define PIN_SD1_CD  (32 * 1 + 24)
#define IRQ_SD1_CD  GPIO_IRQ(PIN_SD1_CD)
#define GPIO_SD1_CD GPIO56

#define PIN_SD2_CD  (32 * 1 + 26)
#define IRQ_SD2_CD  GPIO_IRQ(PIN_SD2_CD)
#define GPIO_SD2_CD GPIO58

#define FIIO_X5_SD_POWER_PORT 5
#define FIIO_X5_SD_POWER_MASK (1u << 7)

static inline void fiiox5_sd_power_on(void)
{
    /* sys.bin drives PF7 high while either SD slot is in use. Configure the
     * pin in the same GPIO/output/no-pull order before raising the rail. */
    REG_GPIO_PXFUNC(FIIO_X5_SD_POWER_PORT) = FIIO_X5_SD_POWER_MASK;
    REG_GPIO_PXSELC(FIIO_X5_SD_POWER_PORT) = FIIO_X5_SD_POWER_MASK;
    REG_GPIO_PXDIRS(FIIO_X5_SD_POWER_PORT) = FIIO_X5_SD_POWER_MASK;
    REG_GPIO_PXPES(FIIO_X5_SD_POWER_PORT) = FIIO_X5_SD_POWER_MASK;
    REG_GPIO_PXDATS(FIIO_X5_SD_POWER_PORT) = FIIO_X5_SD_POWER_MASK;
}

static inline void sd_init_gpio(void)
{
    /* Stock's MMC1 hotplug path reads PB24 and MMC0 reads PB26. Their data
     * paths are MSC1 on PD and MSC0 on PE respectively. */
    REG_GPIO_PXFUNS(4) = 0x30f00000;
    REG_GPIO_PXTRGC(4) = 0x30f00000;
    REG_GPIO_PXSELC(4) = 0x30f00000;
    REG_GPIO_PXPES(4)  = 0x30f00000;
    REG_GPIO_PXDS0S(4) = 0x30f00000;

    REG_GPIO_PXFUNS(3) = 0x03f00000;
    REG_GPIO_PXTRGC(3) = 0x03f00000;
    REG_GPIO_PXSELC(3) = 0x03f00000;
    REG_GPIO_PXPES(3)  = 0x03f00000;
    REG_GPIO_PXDS0S(3) = 0x03f00000;

    __gpio_as_input(PIN_SD1_CD);
    __gpio_as_input(PIN_SD2_CD);
    __gpio_disable_pull(PIN_SD1_CD);
    __gpio_disable_pull(PIN_SD2_CD);
}

static inline void sd_enable_4bit_gpio(int drive)
{
    if (drive == 0)
        __gpio_as_msc1_pd_4bit();
    else
        __gpio_as_msc0_pe_4bit();
}

#endif
