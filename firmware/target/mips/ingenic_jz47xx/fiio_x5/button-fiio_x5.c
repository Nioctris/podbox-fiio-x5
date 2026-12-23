/***************************************************************************
 * GPIO button and scroll-wheel input for the first-generation FiiO X5.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 ****************************************************************************/

#include "config.h"
#include "backlight.h"
#include "button.h"
#include "cpu.h"
#include "kernel.h"
#include "powermgmt.h"
#include "settings.h"
#include "system.h"

#define GPIO_POWER       (32 * 1 + 27)
#define GPIO_SELECT      (32 * 5 + 11)
#define GPIO_SHORTCUT    (32 * 3 + 27)
#define GPIO_BACK        (32 * 4 + 9)
#define GPIO_PREV        (32 * 3 + 17)
#define GPIO_NEXT        (32 * 4 + 8)
#define GPIO_VOL_UP      (32 * 2 + 31)
#define GPIO_VOL_DOWN    (32 * 2 + 29)
#define GPIO_WHEEL_A     (32 * 4 + 17)
#define GPIO_WHEEL_B     (32 * 4 + 15)
#define HWSTUB_RETURN_CHORD (BUTTON_SELECT | BUTTON_SHORTCUT | BUTTON_BACK)
#define HWSTUB_RETURN_POLLS HZ

static volatile unsigned int wheel_state;
static volatile int wheel_phase;
static volatile int wheel_steps;
static volatile int wheel_edges;  /* for button_wheel_clicks() */
static volatile bool button_device_ready;
#ifdef FIIO_X5_HWSTUB_RECOVERY
static volatile unsigned int hwstub_return_ticks;
extern void fiiox5_return_to_hwstub(void);
#endif

static const signed char wheel_transition[16] = {
     0, -1,  1,  0,
     1,  0,  0, -1,
    -1,  0,  0,  1,
     0,  1, -1,  0,
};

static unsigned int read_wheel(void)
{
    return (__gpio_get_pin(GPIO_WHEEL_A) << 1) |
           __gpio_get_pin(GPIO_WHEEL_B);
}

static void wheel_sample(void)
{
    unsigned int new_state = read_wheel();
    int delta = wheel_transition[(wheel_state << 2) | new_state];

    wheel_phase += delta;
    wheel_edges -= delta;
    wheel_state = new_state;

    /* A mechanical detent is one complete four-edge quadrature cycle. Keep
     * partial motion across button polls so fast turns are not discarded, and
     * let opposite bounce transitions cancel before emitting an event. */
    if (wheel_phase >= 4)
    {
        if (wheel_steps < 1)
            ++wheel_steps;
        wheel_phase -= 4;
    }
    else if (wheel_phase <= -4)
    {
        if (wheel_steps > -1)
            --wheel_steps;
        wheel_phase += 4;
    }

}

int button_wheel_clicks(void)
{
    int level = disable_irq_save();
    int edges = wheel_edges;

    wheel_edges = 0;
    restore_irq(level);
    return edges;
}

void button_init_device(void)
{
    static const unsigned char pins[] = {
        GPIO_POWER, GPIO_SELECT, GPIO_SHORTCUT, GPIO_BACK, GPIO_PREV,
        GPIO_NEXT, GPIO_VOL_UP, GPIO_VOL_DOWN, GPIO_WHEEL_A, GPIO_WHEEL_B,
    };

    for (unsigned int i = 0; i < sizeof(pins); ++i)
        __gpio_as_input(pins[i]);

    int irq_status = disable_irq_save();

    wheel_state = read_wheel();
    wheel_phase = 0;
    wheel_steps = 0;
    button_device_ready = true;
#ifdef FIIO_X5_HWSTUB_RECOVERY
    hwstub_return_ticks = 0;
#endif
    restore_irq(irq_status);
}

int button_read_device(void)
{
    int buttons = BUTTON_NONE;
    int wheel_button = BUTTON_NONE;

    if (!__gpio_get_pin(GPIO_POWER))
        buttons |= BUTTON_POWER;
    if (!__gpio_get_pin(GPIO_SELECT))
        buttons |= BUTTON_SELECT;
    if (!__gpio_get_pin(GPIO_SHORTCUT))
        buttons |= BUTTON_SHORTCUT;
    if (!__gpio_get_pin(GPIO_BACK))
        buttons |= BUTTON_BACK;
    if (!__gpio_get_pin(GPIO_PREV))
        buttons |= BUTTON_PREV;
    if (!__gpio_get_pin(GPIO_NEXT))
        buttons |= BUTTON_NEXT;
    if (!__gpio_get_pin(GPIO_VOL_UP))
        buttons |= BUTTON_VOL_UP;
    if (!__gpio_get_pin(GPIO_VOL_DOWN))
        buttons |= BUTTON_VOL_DOWN;

    int irq_status = disable_irq_save();
    if (wheel_steps > 0)
    {
        wheel_button = BUTTON_SCROLL_BACK;
        --wheel_steps;
    }
    else if (wheel_steps < 0)
    {
        wheel_button = BUTTON_SCROLL_FWD;
        ++wheel_steps;
    }
    restore_irq(irq_status);

    if (wheel_button != BUTTON_NONE)
    {
        /* Wheel motion is a series of discrete events, not a held button.
         * They don't pass the filter for the first key in the dark. */
        if (!global_settings.bl_filter_first_keypress || is_backlight_on(false))
        {
            /* One step in bits 24-30, for button_apply_acceleration(). There
             * is no release, as with the iPod's wheel. */
            button_queue_post(wheel_button, 1 << 24);
        }
        backlight_on();
        reset_poweroff_timer();
    }

    return buttons;
}

#ifdef FIIO_X5_HWSTUB_RECOVERY
/* Called directly from the system tick ISR so recovery remains available if
 * the main thread or button queue is wedged in an experimental driver. */
void fiiox5_recovery_tick(void)
{
    bool chord = !__gpio_get_pin(GPIO_SELECT) &&
                 !__gpio_get_pin(GPIO_SHORTCUT) &&
                 !__gpio_get_pin(GPIO_BACK);

    /* Polling at HZ bounds encoder work even under severe contact bounce.
     * GPIO edge IRQs can otherwise starve the rest of the single-core port. */
    if (button_device_ready)
        wheel_sample();

    if (!chord)
    {
        hwstub_return_ticks = 0;
        return;
    }

    if (hwstub_return_ticks < HWSTUB_RETURN_POLLS)
        ++hwstub_return_ticks;

    if (hwstub_return_ticks == HWSTUB_RETURN_POLLS)
        fiiox5_return_to_hwstub();
}
#endif

bool button_hold(void)
{
    return false;
}
