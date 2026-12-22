/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * What PodBox expects from an iPod and the FiiO X5 has no hardware for, or
 * does in another way.
 ****************************************************************************/
#include "config.h"

#ifndef SIMULATOR
#include "system.h"
#include "kernel.h"
#include "cpu.h"
#include "button.h"
#include "lcd.h"
#include "powermgmt.h"
#include "backlight.h"
#include "usb.h"
#include "piezo.h"

/* The tick timer counts at 3 MHz and starts over at every tick */
unsigned long fiiox5_usec_timer(void)
{
    int level = disable_irq_save();
    unsigned long ticks = current_tick;
    uint32_t count = REG_OST_OSTCNTL;

    if (REG_TCU_TFR & TFR_OSTFLAG)
    {
        /* Started over, and the tick has not been counted yet */
        count = REG_OST_OSTCNTL;
        ++ticks;
    }
    restore_irq(level);
    return ticks * (1000000 / HZ) + count / 3;
}

/* The panel is never switched off; the backlight is */
bool lcd_active(void)
{
    return true;
}

void lcd_set_sleep_after_backlight_off(int timeout_seconds)
{
    (void)timeout_seconds;
}

/* The jack does not report a plug, so playback always takes it as there */
bool headphones_inserted(void)
{
    return true;
}

/* Both outputs are always on */
void lineout_set(bool enable)
{
    (void)enable;
}

void accessory_supply_set(bool enable)
{
    (void)enable;
}

#ifndef HAVE_USBSTACK
/* The charger follows the AXP192's own settings */
void usb_charging_enable(int state)
{
    (void)state;
}
#endif

#ifndef HAVE_USBSTACK
void usb_set_hid(bool enable)
{
    (void)enable;
}
#endif

void piezo_init(void)
{
}

void piezo_button_beep(bool beep, bool force)
{
    (void)beep;
    (void)force;
}

void serial_setup(void)
{
}

int battery_default_capacity(void)
{
    return BATTERY_CAPACITY_DEFAULT;
}

#ifdef HAVE_USBSTACK
/* The input current is the X5's own setting, not the computer's answer */
void usb_charging_maxcurrent_change(int maxcurrent)
{
    (void)maxcurrent;
}
#endif

#ifndef HAVE_USBSTACK
/* No data over USB yet: the cable only charges */
int usb_detect(void)
{
    return USB_EXTRACTED;
}

void usb_init_device(void)
{
}

void usb_enable(bool on)
{
    (void)on;
}

bool usb_core_host_wrote_storage(void)
{
    return false;
}

int usb_charging_maxcurrent(void)
{
    return 500;
}

int get_hid_usb_action(void)
{
    return 0; /* ACTION_NONE */
}

int keypad_mode_name_get(unsigned int mode)
{
    (void)mode;
    return -1;
}

#undef usb_log
void usb_log(int type, int a, int b, uint32_t c, uint32_t d)
{
    (void)type;
    (void)a;
    (void)b;
    (void)c;
    (void)d;
}
#endif /* !HAVE_USBSTACK */

#ifndef IPOD_ACCESSORY_PROTOCOL
void iap_setup(int ratenum)
{
    (void)ratenum;
}

void iap_bitrate_set(int ratenum)
{
    (void)ratenum;
}

void iap_enable(bool enable)
{
    (void)enable;
}
#endif
#endif /* !SIMULATOR */
