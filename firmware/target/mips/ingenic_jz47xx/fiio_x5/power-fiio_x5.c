/***************************************************************************
 * AXP192 power monitoring and bounded diagnostics for the first FiiO X5.
 ****************************************************************************/

#include "config.h"
#include "adc.h"
#include "i2c.h"
#include "kernel.h"
#include "power.h"
#include "powermgmt.h"
#include "system.h"
#include "usb.h"
#include "power-fiio_x5.h"
#include "usb-host-fiio_x5.h"
#include "idle-fiio_x5.h"
#include "restart-fiio_x5.h"
#include <string.h>

#define AXP192_ADDR                 0x34
#define AXP192_REG_POWER_STATUS     0x00
#define AXP192_REG_DCDC2_VOLTAGE    0x23
#define AXP192_REG_VBUS_PATH        0x30
#define AXP192_REG_SHUTDOWN         0x32
#define AXP192_REG_CHARGE_CONTROL   0x33
#define AXP192_REG_INTERNAL_TEMP    0x5e
#define AXP192_REG_ADC_ENABLE1      0x82
#define AXP192_ADC1_ACIN            0x20
#define AXP192_ADC1_VBUS            0x08
#define AXP192_REG_ADC_ENABLE2      0x83
#define AXP192_REG_ADC_INPUT_RANGE  0x85
#define AXP192_REG_GPIO0_CONTROL    0x90
#define AXP192_REG_GPIO1_CONTROL    0x92
#define AXP192_REG_GPIO2_CONTROL    0x93
#define AXP192_REG_GPIO3_CONTROL    0x95
#define AXP192_REG_BATTERY_VOLTAGE  0x78
#define AXP192_REG_DISCHARGE        0x7c

#define AXP192_GPIO_ADC_ENABLE_MASK 0x0e
#define AXP192_GPIO012_MODE_MASK    0x07
#define AXP192_GPIO012_ADC_MODE     0x04
#define FIIOX5_HP_ACTIVE_SAMPLES    8
#define FIIOX5_HP_PROBE_REGISTERS   5
#define FIIOX5_HP_ACTIVE_REGISTERS  4

#define AXP192_SHUTDOWN_OUTPUTS_OFF 0x80

/* VBUS path: bit 1 enables the current limit, bit 0 selects 100 mA. */
#define AXP192_VBUS_LIMIT_MASK      0x03
#define AXP192_VBUS_LIMIT_500MA     0x02
#define AXP192_VBUS_LIMIT_100MA     0x03
#define AXP192_CHARGE_ENABLE        0x80

/* Below LOW the battery is charged whatever the settings say, until OK. */
#define FIIOX5_CHARGE_LOW_MV        3500
#define FIIOX5_CHARGE_OK_MV         3700

#define AXP192_STATUS_AC_PRESENT    0x80
#define AXP192_STATUS_VBUS_PRESENT  0x20
#define AXP192_STATUS_CHARGING      0x04
#define AXP192_STATUS_AC_VBUS_SHORT 0x02

/* Provisional Li-polymer curves; replace with measurements from the X5. */
unsigned short battery_level_disksafe = 3500;
unsigned short battery_level_shutoff = 3300;

unsigned short percent_to_volt_discharge[11] =
    { 3300, 3650, 3700, 3730, 3750, 3790, 3840, 3910, 3970, 4060, 4160 };

unsigned short percent_to_volt_charge[11] =
    { 3400, 3830, 3890, 3910, 3930, 4000, 4070, 4150, 4200, 4205, 4210 };

static struct mutex axp192_i2c_mutex;
static bool axp192_i2c_mutex_ready;
static volatile bool headphone_probe_active;
static unsigned char headphone_probe_original[FIIOX5_HP_PROBE_REGISTERS];

static volatile int charge_policy = FIIOX5_CHARGE_ALWAYS;
static volatile int current_policy = FIIOX5_CURRENT_AUTO;
/* What has to be put back before the stock firmware or X-Boot takes over */
static volatile bool charge_disabled;
static volatile bool limit_changed;
static volatile unsigned char limit_original;
static bool charge_low_battery;

static int axp192_read_unlocked(unsigned char reg, unsigned char *buf,
                                int count)
{
    return i2c_readmem(AXP192_ADDR, reg, buf, count);
}

static int axp192_read(unsigned char reg, unsigned char *buf, int count)
{
    int result;

    if (axp192_i2c_mutex_ready)
        mutex_lock(&axp192_i2c_mutex);
    result = axp192_read_unlocked(reg, buf, count);
    if (axp192_i2c_mutex_ready)
        mutex_unlock(&axp192_i2c_mutex);
    return result;
}

static int axp192_write_unlocked(unsigned char reg, unsigned char value)
{
    const unsigned char command[2] = { reg, value };

    return i2c_write(AXP192_ADDR, command, sizeof(command));
}

static int axp192_write_verify_unlocked(unsigned char reg,
                                        unsigned char value,
                                        unsigned char *readback,
                                        int attempts)
{
    while (attempts-- > 0)
    {
        if (axp192_write_unlocked(reg, value) == 0 &&
            axp192_read_unlocked(reg, readback, 1) == 0 &&
            *readback == value)
            return 0;
    }

    return -1;
}

void fiiox5_power_debug_state(uint32_t *state)
{
    static const unsigned char registers[] =
        { 0x00, 0x01, 0x12, 0x28, 0x90, 0x91, 0x92, 0x93 };
    unsigned char dcdc2 = 0;
    unsigned char temperature[2] = { 0, 0 };
    unsigned char adc_enable2 = 0;

    for (unsigned int i = 0; i < ARRAYLEN(registers); ++i)
    {
        unsigned char value = 0;

        state[i * 2] = axp192_read(registers[i], &value, 1);
        state[i * 2 + 1] = value;
    }

    state[16] = axp192_read(AXP192_REG_DCDC2_VOLTAGE, &dcdc2, 1);
    state[17] = dcdc2;
    state[18] = axp192_read(AXP192_REG_INTERNAL_TEMP, temperature, 2);
    state[19] = (temperature[0] << 4) | (temperature[1] & 0x0f);
    state[20] = 700 + (dcdc2 & 0x3f) * 25;
    state[21] = (int32_t)state[19] - 1447;
    state[22] = axp192_read(AXP192_REG_ADC_ENABLE2, &adc_enable2, 1);
    state[23] = adc_enable2;
}

void fiiox5_headphone_fingerprint(uint32_t *state)
{
    unsigned char adc[8] = { 0 };
    unsigned char enable[3] = { 0 };
    unsigned char control[8] = { 0 };

    /* Keep the three read-only blocks coherent and protect the non-reentrant
     * JZ4760 I2C driver from the power-management thread. */
    mutex_lock(&axp192_i2c_mutex);
    state[0] = axp192_read_unlocked(0x64, adc, sizeof(adc));
    state[9] = axp192_read_unlocked(0x82, enable, sizeof(enable));
    state[13] = axp192_read_unlocked(0x90, control, sizeof(control));
    mutex_unlock(&axp192_i2c_mutex);

    for (unsigned int i = 0; i < ARRAYLEN(adc); ++i)
        state[1 + i] = adc[i];
    for (unsigned int i = 0; i < ARRAYLEN(enable); ++i)
        state[10 + i] = enable[i];
    for (unsigned int i = 0; i < ARRAYLEN(control); ++i)
        state[14 + i] = control[i];
}

bool fiiox5_headphone_probe_active(void)
{
    return headphone_probe_active;
}

void fiiox5_headphone_active_fingerprint(uint32_t *state)
{
    static const unsigned char registers[FIIOX5_HP_PROBE_REGISTERS] =
        { AXP192_REG_ADC_ENABLE2, AXP192_REG_GPIO0_CONTROL,
          AXP192_REG_GPIO1_CONTROL, AXP192_REG_GPIO2_CONTROL,
          AXP192_REG_GPIO3_CONTROL };
    unsigned char expected[FIIOX5_HP_PROBE_REGISTERS] = { 0 };
    unsigned char readback = 0;
    unsigned char range = 0;
    unsigned char adc[8];
    bool recovery_only;

    memset(state, 0, 57 * sizeof(*state));
    mutex_lock(&axp192_i2c_mutex);
    recovery_only = headphone_probe_active;

    if (recovery_only)
    {
        for (unsigned int i = 0; i < FIIOX5_HP_PROBE_REGISTERS; ++i)
            state[3 + i] = headphone_probe_original[i];
        state[0] = 0x80000000u;
        goto restore;
    }

    for (unsigned int i = 0; i < FIIOX5_HP_PROBE_REGISTERS; ++i)
    {
        if (axp192_read_unlocked(registers[i],
                                 &headphone_probe_original[i], 1) < 0)
            state[0] |= 1u << i;
        state[3 + i] = headphone_probe_original[i];
    }
    if (axp192_read_unlocked(AXP192_REG_ADC_INPUT_RANGE, &range, 1) < 0)
        state[0] |= 1u << FIIOX5_HP_PROBE_REGISTERS;
    state[8] = range;

    expected[0] = headphone_probe_original[0] |
                  AXP192_GPIO_ADC_ENABLE_MASK;
    expected[1] = (headphone_probe_original[1] &
                   ~AXP192_GPIO012_MODE_MASK) | AXP192_GPIO012_ADC_MODE;
    expected[2] = (headphone_probe_original[2] &
                   ~AXP192_GPIO012_MODE_MASK) | AXP192_GPIO012_ADC_MODE;
    expected[3] = (headphone_probe_original[3] &
                   ~AXP192_GPIO012_MODE_MASK) | AXP192_GPIO012_ADC_MODE;
    /* v110 proved that GPIO3 control does not accept ADC mode on this X5.
     * Keep 0x95 in the saved/reported baseline, but never write it. */
    expected[4] = headphone_probe_original[4];
    for (unsigned int i = 0; i < FIIOX5_HP_PROBE_REGISTERS; ++i)
        state[9 + i] = expected[i];

    if (state[0] != 0)
        goto final_read;

    headphone_probe_active = true;

    /* ADC pin modes first; channel enable last. Abort on any mismatch. */
    for (unsigned int i = 1; i < FIIOX5_HP_ACTIVE_REGISTERS; ++i)
    {
        if (axp192_write_verify_unlocked(registers[i], expected[i],
                                         &readback, 1) < 0)
        {
            state[1] |= 1u << i;
            goto restore;
        }
        state[14 + i] = readback;
    }
    state[18] = headphone_probe_original[4];
    if (axp192_write_verify_unlocked(registers[0], expected[0],
                                     &readback, 1) < 0)
    {
        state[1] |= 1u;
        goto restore;
    }
    state[14] = readback;

    sleep(MAX(HZ / 10, 1));
    for (unsigned int sample = 0; sample < FIIOX5_HP_ACTIVE_SAMPLES;
         ++sample)
    {
        if (axp192_read_unlocked(0x64, adc, sizeof(adc)) < 0)
        {
            state[1] |= 1u << (8 + sample);
            break;
        }
        for (unsigned int channel = 0; channel < 4; ++channel)
            state[19 + sample * 4 + channel] =
                (adc[channel * 2] << 4) | (adc[channel * 2 + 1] & 0x0f);
        if (sample + 1 < FIIOX5_HP_ACTIVE_SAMPLES)
            sleep(MAX(HZ / 20, 1));
    }

restore:
    /* Disable the temporary conversions before restoring pin modes. Retry
     * each exact write/readback three times. */
    if (axp192_write_verify_unlocked(registers[0],
                                     headphone_probe_original[0],
                                     &readback, 3) < 0)
        state[2] |= 1u;
    state[51] = readback;
    for (int i = FIIOX5_HP_ACTIVE_REGISTERS - 1; i >= 1; --i)
    {
        if (axp192_write_verify_unlocked(registers[i],
                                         headphone_probe_original[i],
                                         &readback, 3) < 0)
            state[2] |= 1u << i;
        state[51 + i] = readback;
    }
    if (axp192_read_unlocked(registers[4], &readback, 1) < 0 ||
        readback != headphone_probe_original[4])
        state[2] |= 1u << 4;
    state[55] = readback;

    if (state[2] == 0)
        headphone_probe_active = false;
    state[56] = headphone_probe_active;
    mutex_unlock(&axp192_i2c_mutex);
    return;

final_read:
    for (unsigned int i = 0; i < FIIOX5_HP_PROBE_REGISTERS; ++i)
    {
        if (axp192_read_unlocked(registers[i], &readback, 1) < 0)
            state[2] |= 1u << i;
        state[51 + i] = readback;
    }
    state[56] = 0;
    mutex_unlock(&axp192_i2c_mutex);
}

void power_init(void)
{
    mutex_init(&axp192_i2c_mutex);
    axp192_i2c_mutex_ready = true;
    headphone_probe_active = false;
}

void fiiox5_set_usb_charging(int policy)
{
    charge_policy = policy;
}

void fiiox5_set_usb_current(int policy)
{
    current_policy = policy;
}

/* Bring the two registers in line with the settings. Runs from the power
 * thread, so it also follows USB mode changes and retries failed writes.
 * With the default settings nothing is ever written. */
static void charge_policy_step(void)
{
    unsigned char value, wanted, readback;
    int policy = charge_policy;
    int current = current_policy;
    int voltage;
    bool charge;

    charge = policy == FIIOX5_CHARGE_ALWAYS ||
             (policy == FIIOX5_CHARGE_NOT_DAC &&
#ifdef FIIO_X5_PODBOX_USB
              usb_get_mode() != USB_MODE_DAC
#else
              true
#endif
             );

    if (!fiiox5_usb_supply_on && charge && current == FIIOX5_CURRENT_AUTO &&
        !charge_disabled && !limit_changed)
        return;

    voltage = _battery_voltage();
    if (voltage < FIIOX5_CHARGE_LOW_MV)
        charge_low_battery = true;
    else if (voltage > FIIOX5_CHARGE_OK_MV)
        charge_low_battery = false;
    if (charge_low_battery)
    {
        charge = true;
        current = FIIOX5_CURRENT_AUTO;
    }
    if (fiiox5_usb_supply_on)
    {
        charge = false;
        current = FIIOX5_CURRENT_100MA;
    }

    mutex_lock(&axp192_i2c_mutex);

    if ((!charge || charge_disabled) &&
        axp192_read_unlocked(AXP192_REG_CHARGE_CONTROL, &value, 1) == 0)
    {
        wanted = charge ? value | AXP192_CHARGE_ENABLE
                        : value & ~AXP192_CHARGE_ENABLE;
        /* Flag first: a shutdown can interrupt us after the write. Also when
         * the bit was already clear, left over from a forced power off. */
        if (!charge)
            charge_disabled = true;
        if ((wanted == value ||
             axp192_write_verify_unlocked(AXP192_REG_CHARGE_CONTROL, wanted,
                                          &readback, 3) == 0) && charge)
            charge_disabled = false;
    }

    if ((current != FIIOX5_CURRENT_AUTO || limit_changed) &&
        axp192_read_unlocked(AXP192_REG_VBUS_PATH, &value, 1) == 0)
    {
        if (!limit_changed)
            limit_original = value & AXP192_VBUS_LIMIT_MASK;

        wanted = value & ~AXP192_VBUS_LIMIT_MASK;
        if (current == FIIOX5_CURRENT_500MA)
            wanted |= AXP192_VBUS_LIMIT_500MA;
        else if (current == FIIOX5_CURRENT_100MA)
            wanted |= AXP192_VBUS_LIMIT_100MA;
        else
            wanted |= limit_original;

        if (wanted != value)
            limit_changed = true;
        if ((wanted == value ||
             axp192_write_verify_unlocked(AXP192_REG_VBUS_PATH, wanted,
                                          &readback, 3) == 0) &&
            current == FIIOX5_CURRENT_AUTO)
            limit_changed = false;
    }

    mutex_unlock(&axp192_i2c_mutex);
}

/* Not to be stopped in the middle of a transfer: the chip would hold the bus */
void fiiox5_power_hold(void)
{
    mutex_lock(&axp192_i2c_mutex);
}

/* Undo the above on the way out, with interrupts disabled. The PMIC keeps its
 * registers across a SoC reset. */
void fiiox5_power_restore(void)
{
    unsigned char value;

    for (int i = 0; i < 3 && charge_disabled; ++i)
    {
        if (i2c_polled_readreg(AXP192_ADDR, AXP192_REG_CHARGE_CONTROL,
                               &value) == 0 &&
            i2c_polled_writereg(AXP192_ADDR, AXP192_REG_CHARGE_CONTROL,
                                value | AXP192_CHARGE_ENABLE) == 0)
            charge_disabled = false;
    }

    for (int i = 0; i < 3 && limit_changed; ++i)
    {
        if (i2c_polled_readreg(AXP192_ADDR, AXP192_REG_VBUS_PATH,
                               &value) == 0 &&
            i2c_polled_writereg(AXP192_ADDR, AXP192_REG_VBUS_PATH,
                                (value & ~AXP192_VBUS_LIMIT_MASK) |
                                limit_original) == 0)
            limit_changed = false;
    }
}

/* Read-only, for the Dev "charge" command */
void fiiox5_charge_debug_state(int *state)
{
    static const unsigned char registers[] = { 0x00, 0x01, 0x30, 0x33, 0x34 };

    for (unsigned int i = 0; i < ARRAYLEN(registers); ++i)
    {
        unsigned char value = 0;

        state[i] = axp192_read(registers[i], &value, 1) == 0 ? value : -1;
    }
    state[5] = charge_policy;
    state[6] = current_policy;
    state[7] = charge_disabled;
    state[8] = limit_changed;
    state[9] = charge_low_battery;
    state[10] = _battery_voltage();
}

/* The AXP192 feeds the whole board, so switching the player off means asking it
 * to drop its outputs. The stock firmware ends its shutdown with the same
 * read-modify-write (FW2.7, 0x80031190).
 *
 * The button tick and a stuck main thread can both end up here, so neither the
 * I2C mutex nor the I2C interrupt may be relied on. */
void power_off(void)
{
    unsigned char value;

    disable_irq();
    fiiox5_power_restore();

    for (int attempt = 0; attempt < 5; ++attempt)
    {
        if (i2c_polled_readreg(AXP192_ADDR, AXP192_REG_SHUTDOWN, &value) == 0)
            i2c_polled_writereg(AXP192_ADDR, AXP192_REG_SHUTDOWN,
                                value | AXP192_SHUTDOWN_OUTPUTS_OFF);
        mdelay(200);
    }

    /* Still powered: the PMIC did not answer. The stock firmware can switch
     * the player off, a halted CPU cannot. */
    system_reboot();
    while (1);
}

unsigned int power_input_status(void)
{
    unsigned char status;
    unsigned int input = POWER_INPUT_NONE;

    charge_policy_step();

    if (fiiox5_usb_supply_on)
        return input;

    if (axp192_read(AXP192_REG_POWER_STATUS, &status, 1) < 0)
        return input;

    if (status & AXP192_STATUS_AC_PRESENT)
        input |= POWER_INPUT_MAIN_CHARGER;

    if ((status & AXP192_STATUS_VBUS_PRESENT) &&
        !(status & AXP192_STATUS_AC_VBUS_SHORT))
        input |= POWER_INPUT_USB_CHARGER;

    return input;
}

bool fiiox5_external_power(void)
{
    unsigned char status;

    return axp192_read(AXP192_REG_POWER_STATUS, &status, 1) == 0 &&
           (status & (AXP192_STATUS_AC_PRESENT | AXP192_STATUS_VBUS_PRESENT));
}

int fiiox5_usb_voltage(bool acin)
{
    const unsigned char channel = acin ? AXP192_ADC1_ACIN : AXP192_ADC1_VBUS;
    unsigned char data[2], value;

    if (axp192_read(AXP192_REG_ADC_ENABLE1, &value, 1) != 0)
        return -1;
    if (!(value & channel))
    {
        mutex_lock(&axp192_i2c_mutex);
        axp192_write_unlocked(AXP192_REG_ADC_ENABLE1, value | channel);
        mutex_unlock(&axp192_i2c_mutex);
        sleep(HZ/10);
    }
    if (axp192_read(acin ? 0x56 : 0x5a, data, 2) != 0)
        return -1;
    return ((data[0] << 4) | (data[1] & 0x0f)) * 17 / 10;
}

bool charging_state(void)
{
    unsigned char status;

    return axp192_read(AXP192_REG_POWER_STATUS, &status, 1) == 0 &&
           (status & AXP192_STATUS_CHARGING) != 0;
}

void fiiox5_axp_lock(void)
{
    mutex_lock(&axp192_i2c_mutex);
}

void fiiox5_axp_unlock(void)
{
    mutex_unlock(&axp192_i2c_mutex);
}

int fiiox5_battery_drain(void)
{
    unsigned char data[2];

    if (axp192_read(AXP192_REG_DISCHARGE, data, 2) != 0)
        return -1;
    return (data[0] << 5) | (data[1] & 0x1f);
}

void adc_init(void)
{
}

int _battery_voltage(void)
{
    static int last_voltage = 3700;
    unsigned char data[2];

    if (axp192_read(AXP192_REG_BATTERY_VOLTAGE, data, 2) == 0)
    {
        int raw = (data[0] << 4) | (data[1] & 0x0f);
        int voltage = (raw * 11) / 10;

        if (voltage >= 2500 && voltage <= 5000)
            last_voltage = voltage;
    }

    return last_voltage;
}
