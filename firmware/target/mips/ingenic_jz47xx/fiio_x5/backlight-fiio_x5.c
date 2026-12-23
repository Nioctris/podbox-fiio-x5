/***************************************************************************
 * PWM backlight control for the first-generation FiiO X5.
 *
 * Stock firmware configures TCU/PWM channel 1 on PE1 at 50 kHz and offers ten
 * steps of brightness. When dark, the pin is a GPIO and low.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 ****************************************************************************/

#include "config.h"
#include "backlight-target.h"
#include "cpu.h"
#include "kernel.h"
#include "lcd.h"
#include "backlight.h"
#include "system.h"

#define BACKLIGHT_PWM 1
#define BACKLIGHT_PIN (1u << 1)
#define BACKLIGHT_PERIOD (CFG_EXTAL / 50000)

/* Low part of the period for each step, from the stock firmware */
static const unsigned char backlight_low_part[MAX_BRIGHTNESS_SETTING] =
    { 230, 223, 210, 188, 166, 140, 114, 88, 57, 22 };

static int backlight_level = DEFAULT_BRIGHTNESS_SETTING;
static bool backlight_lit;

static volatile uint32_t backlight_diag[5];

void fiiox5_backlight_diag_state(uint32_t *state)
{
    unsigned int i;

    for (i = 0; i < ARRAYLEN(backlight_diag); ++i)
        state[i] = backlight_diag[i];
}

/* TESR and TECR are write-only; a channel is stopped to change its duty. */
static void backlight_start(void)
{
    REG_TCU_TCSR(BACKLIGHT_PWM) = TCSR_EXT_EN | TCSR_SD_ABRUPT;
    REG_TCU_TDHR(BACKLIGHT_PWM) = backlight_low_part[backlight_level -
                                                     MIN_BRIGHTNESS_SETTING];
    REG_TCU_TCNT(BACKLIGHT_PWM) = 0;
    REG_TCU_TESR = BACKLIGHT_PIN;
    REG_TCU_TCSR(BACKLIGHT_PWM) = TCSR_EXT_EN | TCSR_SD_ABRUPT |
                                  TCSR_PWM_EN;
    backlight_diag[0] = ((uint32_t)REG_TCU_TCSR(BACKLIGHT_PWM) << 16) |
                        REG_TCU_TCNT(BACKLIGHT_PWM);
    backlight_diag[1] = ((uint32_t)REG_TCU_TDHR(BACKLIGHT_PWM) << 16) |
                        REG_TCU_TDFR(BACKLIGHT_PWM);
}

/* Called by the LCD driver and again when the backlight thread starts */
bool backlight_hw_init(void)
{
    if (backlight_lit)
        return true;

    REG_TCU_TECR = BACKLIGHT_PIN;
    __tcu_start_timer_clock(BACKLIGHT_PWM);
    REG_TCU_TCSR(BACKLIGHT_PWM) = TCSR_EXT_EN;
    REG_TCU_TDFR(BACKLIGHT_PWM) = BACKLIGHT_PERIOD;
    REG_TCU_TMSR = (BACKLIGHT_PIN << 16) | BACKLIGHT_PIN;
    REG_TCU_TFCR = (BACKLIGHT_PIN << 16) | BACKLIGHT_PIN;
    return true;
}

void backlight_hw_on(void)
{
    if (backlight_lit)
        return;

    lcd_awake(); /* the picture first */
    backlight_start();
    /* backlight_hw_off() took the pin away from the timer. */
    REG_GPIO_PXFUNS(4) = BACKLIGHT_PIN;
    REG_GPIO_PXTRGC(4) = BACKLIGHT_PIN;
    REG_GPIO_PXSELC(4) = BACKLIGHT_PIN;
    REG_GPIO_PXPES(4) = BACKLIGHT_PIN;
    backlight_lit = true;
}

void backlight_hw_brightness(int brightness)
{
    brightness = MAX(MIN_BRIGHTNESS_SETTING,
                     MIN(brightness, MAX_BRIGHTNESS_SETTING));
    if (brightness == backlight_level)
        return;

    backlight_level = brightness;
    if (backlight_lit)
    {
        REG_TCU_TECR = BACKLIGHT_PIN;
        backlight_start();
    }
}

/* For the last screen before a panic or recovery, with interrupts disabled */
void backlight_hw_emergency(void)
{
    backlight_lit = false;
    backlight_level = MAX_BRIGHTNESS_SETTING;
    REG_TCU_TECR = BACKLIGHT_PIN;
    backlight_hw_on();
}

void backlight_hw_off(void)
{
    backlight_lit = false;
    REG_TCU_TCSR(BACKLIGHT_PWM) = TCSR_EXT_EN | TCSR_SD_ABRUPT;
    REG_TCU_TECR = BACKLIGHT_PIN;
    REG_GPIO_PXDATC(4) = BACKLIGHT_PIN;
    REG_GPIO_PXFUNC(4) = BACKLIGHT_PIN;
    REG_GPIO_PXTRGC(4) = BACKLIGHT_PIN;
    REG_GPIO_PXSELC(4) = BACKLIGHT_PIN;
    REG_GPIO_PXDIRS(4) = BACKLIGHT_PIN;
    REG_GPIO_PXPES(4) = BACKLIGHT_PIN;
    REG_GPIO_PXDATC(4) = BACKLIGHT_PIN;
}

void backlight_hw_static_test(void)
{
    backlight_hw_off();
    REG_GPIO_PXDATS(4) = BACKLIGHT_PIN;
    mdelay(1);
    backlight_diag[2] = REG_GPIO_PXPIN(4);
    backlight_diag[3] = REG_GPIO_PXDAT(4);
    backlight_diag[4] = ((REG_GPIO_PXFUN(4) & BACKLIGHT_PIN) ? 1u : 0u) |
                        ((REG_GPIO_PXSEL(4) & BACKLIGHT_PIN) ? 2u : 0u) |
                        ((REG_GPIO_PXDIR(4) & BACKLIGHT_PIN) ? 4u : 0u) |
                        ((REG_GPIO_PXTRG(4) & BACKLIGHT_PIN) ? 8u : 0u);
    mdelay(999);
    REG_GPIO_PXDATC(4) = BACKLIGHT_PIN;
}
