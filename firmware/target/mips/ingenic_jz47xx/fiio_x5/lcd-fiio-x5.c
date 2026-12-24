/***************************************************************************
 * R61509-family LCD support for the first-generation FiiO X5.
 *
 * The panel sequence and GPIO order below are transcribed from the stock 2.6
 * firmware. Updates intentionally use bounded PIO while the port is brought
 * up; LCD DMA can replace this once orientation and color order are verified.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 ****************************************************************************/

#include "config.h"
#include "backlight-target.h"
#include "button.h"
#include "cpu.h"
#include "kernel.h"
#include "events.h"
#include "lag-fiio_x5.h"
#include "lcd.h"
#include "lcd-slide.h"
#include "system.h"
#include <string.h>

#define LCD_BUS_MASK           0x000c30fcu
#define LCD_DATA_MASK          0x000030fcu
#define LCD_CHIP_SELECT        (32 * 2 + 9)
#define LCD_COMMAND_DATA       (32 * 2 + 18)
#define LCD_WRITE_STROBE       (32 * 2 + 19)
#define LCD_RESET              (32 * 4 + 4)
#define LCD_PANEL_POWER        (32 * 5 + 0)
#define LCD_FRAME_MARK         (32 * 1 + 30) /* high as the panel starts a scan */
#define LCD_FRAME_MARK_IRQ     GPIO_IRQ(LCD_FRAME_MARK)
#define LCD_FRAME_MARK_HANDLER GPIO62
/* Panel line at which the mark comes. At line 0 a frame starts too early: the
 * scan passes it in the first quarter of the screen. */
#define LCD_FRAME_MARK_LINE    160
#define LCD_FRAME_MARK_REG     0x000d
#define LCD_UDELAY_TIMER       3 /* HW_UDELAY_TIMER, always running */
#define LCD_FRAME_MARK_ENABLE  0x8000

#define LCD_PHYSICAL_X_OFFSET  60
#define LCD_CFG_STOCK          0x9000008du
#define LCD_CTRL_STOCK         0x20000005u
#define SLCD_CFG_STOCK         0x00001100u
#define LCD_CLOCK_DIVIDER      0x0000000du
#define LCD_PROBE_CLOCK_DIVIDER 0x000007ffu
#define SLCD_COMMAND           0x80000000u
#define SLCD_WAIT_LIMIT        8192u
#define SLCD_FRAME_WAIT_BUDGET 262144u
#define SLCD_PROBE_SAMPLE_LIMIT 100000u
#define LCD_PROBE_BUSY_SEEN    (1u << 31)
#define LCD_PROBE_TIMEOUT      (1u << 30)
#define LCD_DAMAGE_TILE_WIDTH  20
#define LCD_DAMAGE_TILE_HEIGHT 20
#define LCD_DAMAGE_COLS        ((LCD_WIDTH + LCD_DAMAGE_TILE_WIDTH - 1) / \
                                LCD_DAMAGE_TILE_WIDTH)
#define LCD_DAMAGE_ROWS        ((LCD_HEIGHT + LCD_DAMAGE_TILE_HEIGHT - 1) / \
                                LCD_DAMAGE_TILE_HEIGHT)
#define LCD_FRAME_PIXELS       (LCD_WIDTH * LCD_HEIGHT)
#define LCD_VALID_BYTES        ((LCD_FRAME_PIXELS + 7) / 8)

#ifdef FIIO_X5_LCD_TRACE_RETURN
#define X5_LCD_TRACE_WORDS     ((volatile uint32_t *)0xa3f01000)
#define X5_LCD_TRACE_MAGIC     0x31444c58u /* "XLD1" */
#define X5_LCD_TRACE_RECORD_WORDS 40
#define X5_LCD_TRACE_RECORDS   10
#endif

struct panel_register
{
    unsigned short reg;
    unsigned short value;
    unsigned short delay_us;
};

typedef void *(*lcd_fbaddr_fn)(int x, int y);

static const struct panel_register panel_init[] = {
    {0x0003, 0x0020,   0}, {0x0001, 0x0000,   0},
    {0x0002, 0x0100,   0}, {0x0400, 0x80c7,   0},
    {0x0401, 0x0000,   0}, {0x0403, 0x0000,   0},
    {0x06f4, 0x0001, 100}, {0x0008, 0x0880,   0},
    {0x0009, 0x8001,   0}, {0x000a, 0x0001,   0},
    {LCD_FRAME_MARK_REG, LCD_FRAME_MARK_ENABLE | LCD_FRAME_MARK_LINE, 0},
    {0x0010, 0x0018,   0},
    {0x0021, 0x0323,   0}, {0x0022, 0x0203,   0},
    {0x0023, 0x0004,   0}, {0x0100, 0x0030,   0},
    {0x0101, 0x4047,   0}, {0x0102, 0x0193,   0},
    {0x0105, 0x0071,   0}, {0x0108, 0x0000,   0},
    {0x0300, 0x0a01,   0}, {0x0301, 0xef19,   0},
    {0x0302, 0x1609, 100}, {0x0303, 0x0609,   0},
    {0x0304, 0x0000,   0}, {0x0305, 0x0900,   0},
    {0x0306, 0xe916,   0}, {0x0307, 0x190f,   0},
    {0x0308, 0x070a,   0}, {0x0309, 0x0000,   0},
    {0x0310, 0x0a01,   0}, {0x0311, 0xef19,   0},
    {0x0312, 0x1609,   0}, {0x0313, 0x0609,   0},
    {0x0314, 0x0000,   0}, {0x0315, 0x0900,   0},
    {0x0316, 0xe916,   0}, {0x0317, 0x190f, 100},
    {0x0318, 0x070a,   0}, {0x0319, 0x0000,   0},
    {0x0320, 0x0a01,   0}, {0x0321, 0xef19,   0},
    {0x0322, 0x1609,   0}, {0x0323, 0x0609,   0},
    {0x0324, 0x0000,   0}, {0x0325, 0x0900,   0},
    {0x0326, 0xe916,   0}, {0x0327, 0x190f,   0},
    {0x0328, 0x070a,   0}, {0x0329, 0x0000,   0},
    {0x0581, 0x0006,   0}, {0x0583, 0x003f,   0},
    {0x0585, 0x003a,   0}, {0x0589, 0x0090, 100},
    {0x0582, 0x0001,   0}, {0x0584, 0x003f,   0},
    {0x0586, 0x003f,   0}, {0x058a, 0x0010,   0},
    {0x0587, 0x0001,   0}, {0x0588, 0x001f,   0},
    {0x0590, 0x0000,   0}, {0x0591, 0x0000,   0},
    {0x0592, 0x0000,   0}, {0x0593, 0x001d,   0},
    {0x0594, 0x002a,   0}, {0x0595, 0x004d,   0},
    {0x0596, 0x007a,   0}, {0x0597, 0x00b1,   0},
    {0x0598, 0x00f2, 200}, {0x05a0, 0x0001,   0},
    {0x05a1, 0x00ff,   0}, {0x05a2, 0x0001,   0},
    {0x05a3, 0x0018,   0}, {0x0580, 0x0003,   0},
    {0x0606, 0x0000,   0}, {0x010c, 0x1711,   0},
    {0x0111, 0x0001, 200}, {0x0210, 0x003c,   0},
    {0x0211, 0x01a3,   0}, {0x0212, 0x0000,   0},
    {0x0213, 0x018f,   0}, {0x0200, 0x01a3,   0},
    {0x0201, 0x0000, 200}, {0x0007, 0x0100, 200},
};

static bool lcd_ready;
static volatile bool lcd_asleep;
static long lcd_sleep_tick;
static struct mutex lcd_mutex;
static volatile uint32_t lcd_bus_probe;
static fb_data lcd_shadow[LCD_FRAME_PIXELS];
static unsigned char lcd_shadow_valid[LCD_VALID_BYTES];
static uint64_t lcd_perf_requests;
static uint64_t lcd_perf_unchanged;
static uint64_t lcd_perf_presented;
static uint64_t lcd_perf_failed;
static uint64_t lcd_perf_flush_completed;
static uint64_t lcd_perf_presented_pixels;
static uint64_t lcd_perf_sample_requests;
static uint64_t lcd_perf_sample_unchanged;
static uint64_t lcd_perf_sample_presented;
static uint64_t lcd_perf_sample_failed;
static uint64_t lcd_perf_sample_flushes;
static uint64_t lcd_perf_sample_pixels;
static long lcd_perf_sample_tick;
static uint32_t lcd_perf_rates[6];
static uint32_t lcd_update_count;

/* Who drives the panel's data pins and write strobe */
enum lcd_bus_owner
{
    LCD_BUS_GPIO,  /* the CPU, pin by pin */
    LCD_BUS_SLCD,  /* the LCD controller, panel set up but no frames yet */
    LCD_BUS_DMA,   /* the LCD controller, reading frames from memory */
};
static volatile enum lcd_bus_owner lcd_bus;
static unsigned int gpio_bus_nops = 40;

static uint32_t lcd_dma_step;
static uint32_t lcd_dma_frames;
static uint32_t lcd_dma_failures;
static uint32_t lcd_dma_stuck; /* SLCD control and state after a timeout */

/* Same layout as the stock firmware: channel 0 loops over an empty command
 * list and a one pixel foreground 0, channel 1 holds the picture as
 * foreground 1. The hardware reads both the descriptors and the frame. */
struct lcd_dma_descriptor
{
    uint32_t next;
    uint32_t source;
    uint32_t id;
    uint32_t command;
    uint32_t offset;
    uint32_t page_width;
    uint32_t command_count;
    uint32_t size;
};
static struct lcd_dma_descriptor lcd_dma_descriptors[4]
    __attribute__((aligned(64)));
/* 0x00RRGGBB in panel order: LCD_WIDTH lines of LCD_HEIGHT pixels */
static uint32_t lcd_dma_frame[2][LCD_FRAME_PIXELS]
    __attribute__((aligned(64)));
/* With two buffers the controller takes them in turns, so the next picture can
 * be prepared while the last one is being sent. */
static bool lcd_dma_double;
static unsigned int lcd_dma_front; /* the buffer sent last */
/* What the other buffer has not got yet */
static struct lcd_rect lcd_dma_stale[LCD_MAX_RECTS];
static int lcd_dma_stale_count;

/* The panel scans in the order in which it is written, but faster. A frame that
 * starts together with a scan stays behind it and never shows half drawn. */
static bool lcd_sync = true;
static volatile bool lcd_sync_pending; /* a frame waits for the mark */
static volatile uint32_t lcd_sync_marks;
static struct semaphore lcd_scan_started;   /* for lcd_anim_wait() */
static volatile bool lcd_scan_awaited;
static volatile unsigned long lcd_scan_usec;
static volatile uint16_t lcd_sync_time;   /* of the last mark, 3 MHz */
static volatile uint16_t lcd_sync_period; /* between the last two */
/* How many scans passed from one frame to the next: 0, 1, 2, 3, 4, more */
static uint32_t lcd_pace[6];
static uint32_t lcd_pace_mark; /* of the last frame */
static unsigned int lcd_pace_last = 2;
static unsigned int lcd_sync_delay_us;    /* for trials only */
static uint32_t lcd_sync_missed;
static unsigned int lcd_sync_missed_in_row;
/* For sliding: three screens side by side, the old one in the middle. As frames
 * are stored by columns, any 400 columns of it are a frame. */
static uint32_t lcd_strip[3 * LCD_FRAME_PIXELS] __attribute__((aligned(64)));
#define LCD_SLIDE_SCANS 12
static uint32_t lcd_dma_pixel0[16] __attribute__((aligned(64)));
extern struct frame_buffer_t lcd_framebuffer_default;
#ifdef FIIO_X5_LCD_LIVE_DIAGNOSTIC
static volatile uint32_t lcd_diag_step;
static volatile uint32_t lcd_diag_result;

#ifdef FIIO_X5_LCD_TRACE_RETURN
static void lcd_trace_init(void)
{
    X5_LCD_TRACE_WORDS[0] = X5_LCD_TRACE_MAGIC;
    X5_LCD_TRACE_WORDS[1] = 0;
    asm volatile("sync" ::: "memory");
}

static void lcd_trace_capture(unsigned int step)
{
    volatile uint32_t *record;
    uint32_t backlight[5];
    unsigned int index = X5_LCD_TRACE_WORDS[1];

    if (index >= X5_LCD_TRACE_RECORDS)
        return;

    record = &X5_LCD_TRACE_WORDS[2 + index * X5_LCD_TRACE_RECORD_WORDS];
    record[0] = step;
    record[1] = lcd_diag_result;
    record[2] = lcd_ready;
    record[3] = lcd_bus_probe;
    record[4] = REG_CPM_CPCCR;
    record[5] = REG_CPM_CLKGR0;
    record[6] = REG_CPM_LPCDR;
    record[7] = REG_LCD_CFG;
    record[8] = REG_LCD_CTRL;
    record[9] = REG_LCD_STATE;
    record[10] = REG_SLCD_CFG;
    record[11] = REG_SLCD_CTRL;
    record[12] = REG_SLCD_STATE;
    record[13] = REG_GPIO_PXPIN(2);
    record[14] = REG_GPIO_PXDAT(2);
    record[15] = REG_GPIO_PXFUN(2);
    record[16] = REG_GPIO_PXSEL(2);
    record[17] = REG_GPIO_PXDIR(2);
    record[18] = REG_GPIO_PXTRG(2);
    record[19] = REG_GPIO_PXPIN(4);
    record[20] = REG_GPIO_PXDAT(4);
    record[21] = REG_GPIO_PXFUN(4);
    record[22] = REG_GPIO_PXSEL(4);
    record[23] = REG_GPIO_PXDIR(4);
    record[24] = REG_GPIO_PXTRG(4);
    record[25] = REG_GPIO_PXPIN(5);
    record[26] = REG_GPIO_PXDAT(5);
    record[27] = REG_GPIO_PXFUN(5);
    record[28] = REG_GPIO_PXSEL(5);
    record[29] = REG_GPIO_PXDIR(5);
    record[30] = REG_GPIO_PXTRG(5);
    record[31] = REG_TCU_TER;
    record[32] = REG_TCU_TSR;
    record[33] = ((uint32_t)REG_TCU_TCSR(1) << 16) | REG_TCU_TCNT(1);
    record[34] = ((uint32_t)REG_TCU_TDHR(1) << 16) | REG_TCU_TDFR(1);
    fiiox5_backlight_diag_state(backlight);
    for (unsigned int i = 0; i < ARRAYLEN(backlight); ++i)
        record[35 + i] = backlight[i];

    asm volatile("sync" ::: "memory");
    X5_LCD_TRACE_WORDS[1] = index + 1;
    asm volatile("sync" ::: "memory");
}
#endif

void fiiox5_lcd_diag_state(uint32_t *state)
{
    state[0] = lcd_diag_step;
    state[1] = lcd_diag_result;
    state[2] = lcd_ready;
    state[3] = lcd_bus_probe;
}
#else
void fiiox5_lcd_diag_state(uint32_t *state)
{
    state[0] = 0;
    state[1] = 0;
    state[2] = lcd_ready;
    state[3] = lcd_bus_probe;
}
#endif
static void lcd_controller_init_pio(void);
static bool slcd_wait(void);
static void slcd_probe_bus(void);
static void slcd_command_mode(void);
static void slcd_pixel_mode(void);
static bool panel_command(unsigned short command);
static bool panel_write(unsigned short reg, unsigned short value);
static bool panel_write_test_strip(void);

#ifdef FIIO_X5_LCD_GPIO_BITBANG
static void gpio_bus_init(void)
{
    REG_GPIO_PXFUNC(2) = LCD_BUS_MASK;
    REG_GPIO_PXTRGC(2) = LCD_BUS_MASK;
    REG_GPIO_PXSELC(2) = LCD_BUS_MASK;
    REG_GPIO_PXDIRS(2) = LCD_BUS_MASK;
    REG_GPIO_PXPES(2) = LCD_BUS_MASK;

    __gpio_set_pin(LCD_COMMAND_DATA);
    __gpio_set_pin(LCD_WRITE_STROBE);
}

static uint32_t gpio_map_data(unsigned int value)
{
    return ((value & 0x3fu) << 2) | ((value & 0xc0u) << 6);
}

static void gpio_bus_delay(void)
{
    unsigned int i;

    for (i = 0; i < gpio_bus_nops; ++i)
        asm volatile("nop");
}

static void gpio_bus_byte(unsigned int value, bool data)
{
    REG_GPIO_PXDATC(2) = LCD_DATA_MASK;
    REG_GPIO_PXDATS(2) = gpio_map_data(value);

    if (data)
        __gpio_set_pin(LCD_COMMAND_DATA);
    else
        __gpio_clear_pin(LCD_COMMAND_DATA);

    __gpio_clear_pin(LCD_WRITE_STROBE);
    gpio_bus_delay();
    __gpio_set_pin(LCD_WRITE_STROBE);
    gpio_bus_delay();
}

static void gpio_data16(unsigned short value)
{
    gpio_bus_byte(value >> 8, true);
    gpio_bus_byte(value, true);
}
#endif

#ifdef FIIO_X5_LCD_LIVE_DIAGNOSTIC
void fiiox5_lcd_diag_step(unsigned int step)
{
    lcd_diag_step = step;
    lcd_diag_result = step << 24;

    switch (step)
    {
        case 1:
            lcd_controller_init_pio();
            lcd_diag_result |= 1;
            break;

        case 2:
            __gpio_as_output(LCD_PANEL_POWER);
            __gpio_set_pin(LCD_PANEL_POWER);
            mdelay(5);
            lcd_diag_result |= 1;
            break;

        case 3:
            REG_GPIO_PXFUNS(2) = LCD_BUS_MASK;
            REG_GPIO_PXTRGC(2) = LCD_BUS_MASK;
            REG_GPIO_PXSELC(2) = LCD_BUS_MASK;
            REG_GPIO_PXPES(2) = LCD_BUS_MASK;
            lcd_diag_result |= 1;
            break;

        case 4:
            __gpio_as_output(LCD_CHIP_SELECT);
            __gpio_set_pin(LCD_CHIP_SELECT);
            slcd_probe_bus();
            lcd_diag_result |= 1;
            break;

        case 5:
            __gpio_as_output(LCD_RESET);
            __gpio_set_pin(LCD_RESET);
            mdelay(10);
            __gpio_clear_pin(LCD_RESET);
            mdelay(10);
            __gpio_set_pin(LCD_RESET);
            mdelay(20);
            lcd_diag_result |= 1;
            break;

        case 6:
            __gpio_as_output(LCD_COMMAND_DATA);
            __gpio_set_pin(LCD_COMMAND_DATA);
            __gpio_clear_pin(LCD_CHIP_SELECT);
            slcd_command_mode();
            lcd_diag_result |= 1;
            break;

        case 7:
        {
            unsigned int i;

            lcd_ready = false;
            for (i = 0; i < ARRAYLEN(panel_init); ++i)
            {
                if (!panel_write(panel_init[i].reg, panel_init[i].value))
                {
                    lcd_diag_result = 0x70010000 | i;
#ifdef FIIO_X5_LCD_TRACE_RETURN
                    lcd_trace_capture(step);
#endif
                    return;
                }

                if (panel_init[i].delay_us)
                    udelay(panel_init[i].delay_us);
            }

            if (!panel_command(0x0202))
            {
                lcd_diag_result = 0x70020000;
#ifdef FIIO_X5_LCD_TRACE_RETURN
                lcd_trace_capture(step);
#endif
                return;
            }

            udelay(200);
            slcd_pixel_mode();
            lcd_ready = slcd_wait();
            lcd_diag_result = lcd_ready ? 0x70000001 : 0x70030000;
            break;
        }

        case 8:
            if (lcd_ready)
                lcd_ready = panel_write_test_strip();
            lcd_diag_result = lcd_ready ? 0x80000001 : 0x80010000;
            break;

        case 9:
            (void)backlight_hw_init();
            backlight_hw_on();
            lcd_diag_result = 0x90000001;
            break;

        case 10:
            backlight_hw_static_test();
            lcd_diag_result = 0xa0000001;
            break;
    }

#ifdef FIIO_X5_LCD_TRACE_RETURN
    lcd_trace_capture(step);
#endif
}
#endif

static void lcd_controller_init_pio(void)
{
    __cpm_stop_lcd();
    REG_LCD_CTRL = LCD_CTRL_STOCK;
    REG_LCD_CFG = LCD_CFG_STOCK;
    REG_SLCD_CTRL = 0;
    REG_SLCD_CFG = SLCD_CFG_STOCK;
    REG_CPM_LPCDR = LCD_CLOCK_DIVIDER;
    REG_CPM_CPCCR |= CPCCR_CE;
    __cpm_start_lcd();
#if defined(FIIO_X5_LCD_ENA_ONLY) || defined(FIIO_X5_LCD_TRACE_RETURN)
    REG_LCD_CTRL |= LCD_CTRL_ENA;
#endif
}

static bool slcd_wait(void)
{
    unsigned int timeout = SLCD_WAIT_LIMIT;

    while ((REG_SLCD_STATE & SLCD_STATE_BUSY) && --timeout)
        ;

    return timeout != 0;
}


static bool slcd_probe_byte(unsigned int value, uint32_t *last_pin,
                            uint32_t *transitions, bool *busy_seen)
{
    unsigned int i;
    bool saw_busy = false;

    REG_SLCD_DATA = SLCD_COMMAND | (value & 0xff);
    for (i = 0; i < SLCD_PROBE_SAMPLE_LIMIT; ++i)
    {
        uint32_t state = REG_SLCD_STATE;
        uint32_t pin = REG_GPIO_PXPIN(2);

        *transitions |= (*last_pin ^ pin) & LCD_BUS_MASK;
        *last_pin = pin;
        if (state & SLCD_STATE_BUSY)
        {
            saw_busy = true;
            *busy_seen = true;
        }
        else if (saw_busy || i >= 32)
        {
            return true;
        }
    }

    return false;
}

static void slcd_probe_bus(void)
{
    uint32_t last_pin = REG_GPIO_PXPIN(2);
    uint32_t transitions = 0;
    bool busy_seen = false;
    bool complete;

    /* PC9 is high, so these slow writes cannot reach the panel. Slowing the
     * peripheral makes BUSY and pad transitions observable by software. */
    REG_CPM_LPCDR = LCD_PROBE_CLOCK_DIVIDER;
    REG_CPM_CPCCR |= CPCCR_CE;
    udelay(10);

    complete = slcd_probe_byte(0x55, &last_pin, &transitions, &busy_seen);
    complete &= slcd_probe_byte(0xaa, &last_pin, &transitions, &busy_seen);

    REG_CPM_LPCDR = LCD_CLOCK_DIVIDER;
    REG_CPM_CPCCR |= CPCCR_CE;
    udelay(10);

    lcd_bus_probe = (transitions & LCD_BUS_MASK) | (2u << 20);
    if (busy_seen)
        lcd_bus_probe |= LCD_PROBE_BUSY_SEEN;
    if (!complete)
        lcd_bus_probe |= LCD_PROBE_TIMEOUT;
}

static void slcd_command_mode(void)
{
    REG_SLCD_CFG = (REG_SLCD_CFG & ~SLCD_CFG_DWIDTH_MASK) |
                   SLCD_CFG_DWIDTH_8BIT_x1;
}

static void slcd_pixel_mode(void)
{
    REG_SLCD_CFG = (REG_SLCD_CFG & ~SLCD_CFG_DWIDTH_MASK) |
                   SLCD_CFG_DWIDTH_8BIT_x2;
}


void fiiox5_lcd_debug_state(uint32_t *state)
{
    state[0] = lcd_ready;
    state[1] = lcd_bus;
    state[2] = lcd_update_count;
    state[3] = lcd_dma_frames;
    state[4] = lcd_dma_failures;
    state[5] = lcd_dma_stuck | lcd_dma_step;
}

void fiiox5_lcd_perf_state(uint32_t *state)
{
    long now;
    unsigned long elapsed;

    mutex_lock(&lcd_mutex);
    now = current_tick;
    elapsed = now - lcd_perf_sample_tick;
    if (lcd_perf_sample_tick == 0 || elapsed >= HZ)
    {
        if (lcd_perf_sample_tick != 0 && elapsed != 0)
        {
            lcd_perf_rates[0] =
                (lcd_perf_requests - lcd_perf_sample_requests) * HZ / elapsed;
            lcd_perf_rates[1] =
                (lcd_perf_presented - lcd_perf_sample_presented) * HZ / elapsed;
            lcd_perf_rates[2] =
                (lcd_perf_flush_completed - lcd_perf_sample_flushes) * HZ /
                elapsed;
            lcd_perf_rates[3] =
                ((lcd_perf_presented_pixels - lcd_perf_sample_pixels) * HZ /
                 elapsed) / 1000;
            lcd_perf_rates[4] =
                (lcd_perf_unchanged - lcd_perf_sample_unchanged) * HZ /
                elapsed;
            lcd_perf_rates[5] =
                (lcd_perf_failed - lcd_perf_sample_failed) * HZ / elapsed;
        }
        lcd_perf_sample_tick = now;
        lcd_perf_sample_requests = lcd_perf_requests;
        lcd_perf_sample_presented = lcd_perf_presented;
        lcd_perf_sample_flushes = lcd_perf_flush_completed;
        lcd_perf_sample_pixels = lcd_perf_presented_pixels;
        lcd_perf_sample_unchanged = lcd_perf_unchanged;
        lcd_perf_sample_failed = lcd_perf_failed;
    }
    for (unsigned int i = 0; i < ARRAYLEN(lcd_perf_rates); ++i)
        state[i] = lcd_perf_rates[i];
    state[6] = lcd_bus;
    state[7] = lcd_dma_failures;
    mutex_unlock(&lcd_mutex);
}
static bool slcd_command_byte(unsigned int value)
{
    if (!slcd_wait())
        return false;

    __gpio_clear_pin(LCD_COMMAND_DATA);
    udelay(1);
    REG_SLCD_DATA = SLCD_COMMAND | (value & 0xff);
    udelay(1);

    if (!slcd_wait())
        return false;

    __gpio_set_pin(LCD_COMMAND_DATA);
    return true;
}

static bool slcd_data_byte(unsigned int value)
{
    if (!slcd_wait())
        return false;

    udelay(1);
    REG_SLCD_DATA = value & 0xff;
    udelay(1);
    return slcd_wait();
}

static bool panel_command(unsigned short command)
{
#ifdef FIIO_X5_LCD_GPIO_BITBANG
    if (lcd_bus != LCD_BUS_GPIO)
        return slcd_command_byte(command >> 8) && slcd_command_byte(command);
    gpio_bus_byte(command >> 8, false);
    gpio_bus_byte(command, false);
    return true;
#else
    return slcd_command_byte(command >> 8) &&
           slcd_command_byte(command);
#endif
}

static bool panel_write(unsigned short reg, unsigned short value)
{
#ifdef FIIO_X5_LCD_GPIO_BITBANG
    if (!panel_command(reg))
        return false;
    if (lcd_bus != LCD_BUS_GPIO)
        return slcd_data_byte(value >> 8) && slcd_data_byte(value);
    gpio_data16(value);
    return true;
#else
    return panel_command(reg) &&
           slcd_data_byte(value >> 8) &&
           slcd_data_byte(value);
#endif
}

static bool panel_set_window(int x, int y, int width, int height)
{
    /* Stock maps the 400x360 framebuffer into the 360x400 panel window as
     * (logical_x, logical_y) -> (419 - logical_y, logical_x). Register 0x0003
     * makes GRAM advance down the physical Y axis, then left on X. */
    unsigned short left = LCD_PHYSICAL_X_OFFSET + LCD_HEIGHT - y - height;
    unsigned short right = LCD_PHYSICAL_X_OFFSET + LCD_HEIGHT - y - 1;
    unsigned short top = x;
    unsigned short bottom = x + width - 1;

#ifndef FIIO_X5_LCD_GPIO_BITBANG
    slcd_command_mode();
#endif
    return panel_write(0x0210, left) &&
           panel_write(0x0211, right) &&
           panel_write(0x0212, top) &&
           panel_write(0x0213, bottom) &&
           panel_write(0x0200, right) &&
           panel_write(0x0201, top) &&
           panel_command(0x0202);
}

static bool panel_write_test_strip(void)
{
    unsigned int i;

    if (!panel_set_window(0, 0, 400, 16))
        return false;

    udelay(200);
#ifndef FIIO_X5_LCD_GPIO_BITBANG
    slcd_pixel_mode();
#endif
    for (i = 0; i < 16 * 400; ++i)
    {
#ifdef FIIO_X5_LCD_GPIO_BITBANG
        gpio_data16((i & 0x20) ? 0xffff : 0x0000);
#else
        if (!slcd_wait())
            return false;

        REG_SLCD_DATA = (i & 0x20) ? 0xffff : 0x0000;
#endif
    }

#ifdef FIIO_X5_LCD_GPIO_BITBANG
    return true;
#else
    return slcd_wait();
#endif
}

/* The controller gets the data pins and the write strobe. PC18 stays a GPIO:
 * the board selects command or data with it. */
static void slcd_take_pins(void)
{
    const uint32_t pins = LCD_DATA_MASK | (1u << 19);

    REG_GPIO_PXFUNS(2) = pins;
    REG_GPIO_PXTRGC(2) = pins;
    REG_GPIO_PXSELC(2) = pins;
    REG_GPIO_PXPES(2) = pins;
}

static bool panel_power_on(void)
{
    unsigned int i;

    __gpio_as_output(LCD_PANEL_POWER);
    __gpio_set_pin(LCD_PANEL_POWER);
    mdelay(5);

#ifdef FIIO_X5_LCD_GPIO_BITBANG
    if (lcd_bus != LCD_BUS_GPIO)
    {
        slcd_command_mode();
        slcd_take_pins();
    }
    else
        gpio_bus_init();
#else
    REG_GPIO_PXFUNS(2) = LCD_BUS_MASK;
    REG_GPIO_PXTRGC(2) = LCD_BUS_MASK;
    REG_GPIO_PXSELC(2) = LCD_BUS_MASK;
    REG_GPIO_PXPES(2) = LCD_BUS_MASK;
#endif

    __gpio_as_output(LCD_CHIP_SELECT);
    __gpio_set_pin(LCD_CHIP_SELECT);

    __gpio_as_output(LCD_RESET);
    __gpio_set_pin(LCD_RESET);
    mdelay(10);
    __gpio_clear_pin(LCD_RESET);
    mdelay(10);
    __gpio_set_pin(LCD_RESET);
    mdelay(20);

    __gpio_as_output(LCD_COMMAND_DATA);
    __gpio_set_pin(LCD_COMMAND_DATA);

    __gpio_clear_pin(LCD_CHIP_SELECT);
#ifndef FIIO_X5_LCD_GPIO_BITBANG
    slcd_command_mode();
#endif

    if (FIIO_X5_LCD_BRINGUP_STAGE == 1)
        return true;

    for (i = 0; i < ARRAYLEN(panel_init); ++i)
    {
        if (!panel_write(panel_init[i].reg, panel_init[i].value))
            return false;

        if (panel_init[i].delay_us)
            udelay(panel_init[i].delay_us);
    }

    if (!panel_command(0x0202))
        return false;

    udelay(200);
#ifdef FIIO_X5_LCD_GPIO_BITBANG
    if (lcd_bus != LCD_BUS_GPIO)
    {
        slcd_pixel_mode();
        return slcd_wait();
    }
    return true;
#else
    slcd_pixel_mode();
    return slcd_wait();
#endif
}

static bool lcd_dma_autostart(void);

void lcd_init_device(void)
{
    mutex_init(&lcd_mutex);
    semaphore_init(&lcd_scan_started, 1, 0);
    lcd_ready = false;
    memset(lcd_shadow_valid, 0, sizeof(lcd_shadow_valid));
    lcd_bus = LCD_BUS_GPIO;
    lcd_update_count = 0;
    lcd_perf_requests = 0;
    lcd_perf_unchanged = 0;
    lcd_perf_presented = 0;
    lcd_perf_failed = 0;
    lcd_perf_flush_completed = 0;
    lcd_perf_presented_pixels = 0;
    lcd_perf_sample_requests = 0;
    lcd_perf_sample_unchanged = 0;
    lcd_perf_sample_presented = 0;
    lcd_perf_sample_failed = 0;
    lcd_perf_sample_flushes = 0;
    lcd_perf_sample_pixels = 0;
    lcd_perf_sample_tick = 0;
    memset(lcd_perf_rates, 0, sizeof(lcd_perf_rates));

#ifdef FIIO_X5_LCD_LIVE_DIAGNOSTIC
#ifdef FIIO_X5_LCD_TRACE_RETURN
    lcd_trace_init();
#endif
    return;
#endif

#ifndef FIIO_X5_LCD_GPIO_BITBANG
    lcd_controller_init_pio();
#endif

    lcd_ready = lcd_dma_autostart() || panel_power_on();
    if (lcd_ready)
    {
        (void)backlight_hw_init();
        backlight_hw_on();
    }
}

void lcd_update(void)
{
    lcd_update_rect(0, 0, LCD_WIDTH, LCD_HEIGHT);
}

static bool lcd_shadow_pixel_valid(unsigned int index)
{
    return (lcd_shadow_valid[index >> 3] & (1u << (index & 7))) != 0;
}

static void lcd_shadow_stage_rect(int x, int y, int width, int height,
                                  lcd_fbaddr_fn fbaddr)
{
    int row;
    int column;

    for (row = 0; row < height; ++row)
    {
        unsigned int index = (y + row) * LCD_WIDTH + x;

        for (column = 0; column < width; ++column, ++index)
        {
            lcd_shadow[index] = *(fb_data *)fbaddr(x + column, y + row);
            lcd_shadow_valid[index >> 3] &= ~(1u << (index & 7));
        }
    }
}

static void lcd_shadow_validate_rect(int x, int y, int width, int height)
{
    int row;
    int column;

    for (row = 0; row < height; ++row)
    {
        unsigned int index = (y + row) * LCD_WIDTH + x;

        for (column = 0; column < width; ++column, ++index)
            lcd_shadow_valid[index >> 3] |= 1u << (index & 7);
    }
}

static bool lcd_damage_tile_changed(int left, int top, int right, int bottom,
                                    lcd_fbaddr_fn fbaddr)
{
    int x;
    int y;

    for (y = top; y < bottom; ++y)
    {
        unsigned int index = y * LCD_WIDTH + left;

        for (x = left; x < right; ++x, ++index)
        {
            if (!lcd_shadow_pixel_valid(index) ||
                lcd_shadow[index] != *(fb_data *)fbaddr(x, y))
                return true;
        }
    }

    return false;
}

/* Send an already clipped rectangle. lcd_mutex must be held by the caller. */
static bool lcd_flush_rect_locked(int x, int y, int width, int height,
                                  lcd_fbaddr_fn fbaddr)
{
    int row;
    int column;


    /* Freeze this damage run before touching the slow panel bus. The GUI may
     * draw the next frame while the transfer is in progress. */
    ++lcd_update_count;
    lcd_shadow_stage_rect(x, y, width, height, fbaddr);

    if (!panel_set_window(x, y, width, height))
    {
        lcd_ready = false;
        return false;
    }

#if !defined(FIIO_X5_LCD_GPIO_BITBANG)
    slcd_pixel_mode();
#endif

    /* GRAM advances from right to left across the 360-pixel physical axis.
     * Stream logical columns so each physical row receives exactly one
     * complete logical Y column. */
    for (column = 0; column < width; ++column)
    {
        for (row = 0; row < height; ++row)
        {
            fb_data *pixel = &lcd_shadow[(y + row) * LCD_WIDTH +
                                         x + column];
#if defined(FIIO_X5_LCD_GPIO_BITBANG)
            gpio_data16(*pixel);
#else
            if (!slcd_wait())
            {
                lcd_ready = false;
                return false;
            }

            REG_SLCD_DATA = *pixel;
#endif
        }
    }
#if !defined(FIIO_X5_LCD_GPIO_BITBANG)
    if (!slcd_wait())
    {
        lcd_ready = false;
        return false;
    }
#endif
    lcd_shadow_validate_rect(x, y, width, height);
    ++lcd_perf_flush_completed;
    lcd_perf_presented_pixels += (uint64_t)width * height;
    return true;
}

/* ---- Frame transfer by the LCD controller ---- */

static inline bool lcd_dma_busy(void)
{
    return (REG_SLCD_CTRL & SLCD_CTRL_DMA_START) ||
           (REG_SLCD_STATE & SLCD_STATE_BUSY);
}

static void lcd_dma_kick(void)
{
    uint32_t scans = lcd_sync_marks - lcd_pace_mark;

    lcd_pace_mark = lcd_sync_marks;
    ++lcd_pace[MIN(scans, ARRAYLEN(lcd_pace) - 1)];
    if (scans >= 1 && scans <= 3)
        lcd_pace_last = scans;
    REG_SLCD_CTRL |= SLCD_CTRL_DMA_START;
}

void LCD_FRAME_MARK_HANDLER(void)
{
    uint16_t now = REG_TCU_TCNT(LCD_UDELAY_TIMER);

    lcd_sync_period = now - lcd_sync_time;
    lcd_sync_time = now;
    ++lcd_sync_marks;
    /* While the frame before is still being sent this one waits for the next
     * mark */
    if (lcd_sync_pending && !lcd_dma_busy())
    {
        if (lcd_sync_delay_us)
            udelay(lcd_sync_delay_us);
        lcd_sync_pending = false;
        lcd_dma_kick();
    }
    if (lcd_scan_awaited)
    {
        lcd_scan_awaited = false;
        lcd_scan_usec = USEC_TIMER;
        semaphore_release(&lcd_scan_started);
    }
}

#define LCD_ANIM_HZ 62
unsigned int lcd_anim_clock(void)
{
    /* No marks come from a sleeping panel; lcd_power_up() adds these */
    if (lcd_asleep)
        return lcd_sync_marks +
               (unsigned long)(current_tick - lcd_sleep_tick) * LCD_ANIM_HZ / HZ;
    return lcd_sync && lcd_bus == LCD_BUS_DMA ? lcd_sync_marks :
           (unsigned long)current_tick * LCD_ANIM_HZ / HZ;
}

void lcd_anim_wait(unsigned int scan)
{
    if (lcd_asleep || !lcd_sync || lcd_bus != LCD_BUS_DMA)
    {
        sleep(0);
        return;
    }
    lcd_scan_awaited = true;
    /* Begun already: waiting for one more would cost a picture */
    if (lcd_sync_marks != scan)
    {
        lcd_scan_awaited = false;
        return;
    }
    /* One comes every 16 ms */
    if (semaphore_wait(&lcd_scan_started, HZ/20) == OBJ_WAIT_SUCCEEDED)
        fiiox5_lag_stage(LAG_WAKE, USEC_TIMER - lcd_scan_usec);
    lcd_scan_awaited = false;
}

static void lcd_sync_init(void)
{
    REG_GPIO_PXPES(1) = 1u << (LCD_FRAME_MARK & 31); /* no pull, like stock */
    __gpio_as_irq_rise_edge(LCD_FRAME_MARK);
    system_enable_irq(LCD_FRAME_MARK_IRQ);
}

/* Wait for the end of the transfer. Bounded, and safe with interrupts off. A
 * frame takes 14 ms. */
static bool lcd_dma_idle(void)
{
    for (unsigned int i = 0; i < 5000; ++i)
    {
        if (!lcd_dma_busy())
            return true;
        udelay(20);
        if (read_c0_status() & ST0_IE)
            yield();
    }
    lcd_dma_stuck = (REG_SLCD_CTRL << 16) | (REG_SLCD_STATE << 8);
    return false;
}

/* Send the waiting frame, without the mark if that does not come. */
static void lcd_sync_wait(void)
{
    long deadline = current_tick + HZ/20 + 1;
    bool missed = false;

    while (lcd_sync_pending && (read_c0_status() & ST0_IE) &&
           TIME_BEFORE(current_tick, deadline))
    {
        udelay(20);
        yield();
    }

    /* The frame before it may be on its way when interrupts are off */
    if (lcd_sync_pending)
        (void)lcd_dma_idle();

    int oldlevel = disable_irq_save();
    if (lcd_sync_pending)
    {
        lcd_sync_pending = false;
        missed = true;
        lcd_dma_kick();
    }
    restore_irq(oldlevel);

    if (!missed)
        lcd_sync_missed_in_row = 0;
    else
    {
        ++lcd_sync_missed;
        if (++lcd_sync_missed_in_row >= 3)
            lcd_sync = false;
    }
}

/* Wait until everything has been sent, a frame in the queue included. */
static bool lcd_dma_wait(void)
{
    if (lcd_sync_pending)
        lcd_sync_wait();
    return lcd_dma_idle();
}

/* Register values are those of the stock firmware (0x800212e4 in FW2.7), in
 * parts that can be tried one by one from Dev mode. */
static bool lcd_dma_init_part(char part)
{
    struct lcd_dma_descriptor *desc;

    switch (part)
    {
    case 'a':
        __cpm_start_lcd();
        udelay(10);
        REG_LCD_CTRL &= ~LCD_CTRL_ENA;
        break;
    case 'b':
        commit_discard_dcache_range(lcd_dma_descriptors,
                                    sizeof(lcd_dma_descriptors));
        commit_discard_dcache_range(lcd_dma_pixel0, sizeof(lcd_dma_pixel0));
        desc = (struct lcd_dma_descriptor *)UNCACHED_ADDR(lcd_dma_descriptors);
        desc[0].next = PHYSADDR((uint32_t)&lcd_dma_descriptors[1]);
        desc[0].source = 0;
        desc[0].id = 0;
        desc[0].command = LCD_CMD_CMD; /* no panel commands */
        desc[0].offset = 0;
        desc[0].page_width = 0;
        desc[0].command_count = 0;
        desc[0].size = 0;
        desc[1].next = PHYSADDR((uint32_t)&lcd_dma_descriptors[0]);
        desc[1].source = PHYSADDR((uint32_t)lcd_dma_pixel0);
        desc[1].id = 1;
        desc[1].command = 1; /* words */
        desc[1].offset = 0;
        desc[1].page_width = 0;
        desc[1].command_count = 0;
        desc[1].size = (1u << 16) | 1;
        for (unsigned int i = 0; i < 2; ++i)
        {
            unsigned int next = lcd_dma_double ? !i : i;

            desc[2 + i].next = PHYSADDR((uint32_t)&lcd_dma_descriptors[2 + next]);
            desc[2 + i].source = PHYSADDR((uint32_t)lcd_dma_frame[i]);
            desc[2 + i].id = 2 + i;
            desc[2 + i].command = LCD_FRAME_PIXELS;
            desc[2 + i].offset = 0;
            desc[2 + i].page_width = 0;
            desc[2 + i].command_count = 0;
            desc[2 + i].size = (LCD_HEIGHT << 16) | LCD_WIDTH;
        }
        asm volatile("sync" ::: "memory");
        break;
    case 'c':
        REG_LCD_CTRL = LCD_CTRL_STOCK;
        REG_LCD_VSYNC = 0;
        REG_LCD_DAV = LCD_HEIGHT;
        REG_LCD_VAT = (LCD_WIDTH << 16) | LCD_HEIGHT;
        REG_LCD_HSYNC = 0;
        REG_LCD_DAH = LCD_WIDTH;
        REG_LCD_CFG = LCD_CFG_STOCK;
        break;
    case 'd':
        REG_SLCD_CFG = SLCD_CFG_STOCK;
        REG_SLCD_CTRL = SLCD_CTRL_DMA_MODE | SLCD_CTRL_DMA_EN;
        break;
    case 'e':
        REG_LCD_OSDC = LCD_OSDC_F1EN | LCD_OSDC_F0EN | LCD_OSDC_ALPHAEN |
                       LCD_OSDC_ALPHAMD | LCD_OSDC_OSDEN;
        REG_LCD_OSDCTRL = LCD_OSDCTRL_OSDBPP_18_24;
        REG_LCD_RGBC = 0;
        REG_LCD_BGC = 0;
        REG_LCD_KEY0 = 0;
        REG_LCD_KEY1 = 0;
        REG_LCD_ALPHA = 0;
        REG_LCD_IPUR = LCD_IPUR_IPUREN | 0x100;
        REG_LCD_XYP0 = 0;
        REG_LCD_XYP1 = 0;
        REG_LCD_SIZE0 = (1u << 16) | 1;
        REG_LCD_SIZE1 = (LCD_HEIGHT << 16) | LCD_WIDTH;
        break;
    case 'f':
        __cpm_stop_lcd();
        break;
    case 'g':
        REG_CPM_LPCDR = LCD_CLOCK_DIVIDER;
        break;
    case 'h':
        REG_CPM_CPCCR |= CPCCR_CE;
        break;
    case 'i':
        __cpm_start_lcd();
        break;
    case 'j':
        REG_LCD_DA0 = PHYSADDR((uint32_t)&lcd_dma_descriptors[0]);
        REG_LCD_DA1 = PHYSADDR((uint32_t)&lcd_dma_descriptors[2]);
        break;
    case 'k':
        REG_LCD_CTRL |= LCD_CTRL_ENA;
        break;
    default:
        return false;
    }
    return true;
}

/* The boot loader leaves the controller running and set up like the stock
 * firmware does. Stopping its clock then may hang the player. */
static bool lcd_dma_preconfigured(void)
{
    return !(REG_CPM_CLKGR0 & CLKGR0_LCD) &&
           REG_LCD_CFG == LCD_CFG_STOCK &&
           REG_LCD_DAH == LCD_WIDTH && REG_LCD_DAV == LCD_HEIGHT;
}

static void lcd_dma_controller_init(void)
{
    const char *part = "abcdefghijk";

    if (lcd_dma_preconfigured())
        part = REG_SLCD_CTRL == (SLCD_CTRL_DMA_MODE | SLCD_CTRL_DMA_EN) ?
               "bajk" : "badjk"; /* the latter after lcd_dma_stop() */

    while (*part)
        (void)lcd_dma_init_part(*part++);
}

static inline uint32_t lcd_dma_colour(fb_data pixel)
{
    return ((uint32_t)(pixel & 0xf800) << 8) |
           ((uint32_t)(pixel & 0x07e0) << 5) |
           ((uint32_t)(pixel & 0x001f) << 3);
}

/* Turn a rectangle of the framebuffer into panel order. Eight rows at a time
 * fill one cache line per column. Returns false if it is what "shown" has. */
static bool lcd_dma_convert(uint32_t *frame, const uint32_t *shown,
                            int x, int y, int width, int height,
                            lcd_fbaddr_fn fbaddr)
{
    uint32_t changed = 0;

    while (height > 0)
    {
        int rows = MIN(height, 8 - (y & 7));
        const fb_data *src[8];

        for (int row = 0; row < rows; ++row)
            src[row] = fbaddr(x, y + row);

        for (int column = 0; column < width; ++column)
        {
            unsigned int index = (x + column) * LCD_HEIGHT + y;
            const uint32_t *old = &shown[index];
            uint32_t *dst = &frame[index];

            if (changed) /* no need to look at the old picture any more */
                for (int row = 0; row < rows; ++row)
                    dst[row] = lcd_dma_colour(src[row][column]);
            else
                for (int row = 0; row < rows; ++row)
                {
                    uint32_t colour = lcd_dma_colour(src[row][column]);

                    changed |= old[row] ^ colour;
                    dst[row] = colour;
                }
        }
        y += rows;
        height -= rows;
    }
    return changed != 0;
}

/* The panel window always covers the whole screen, so its write address wraps
 * to the start after each frame. */
static void lcd_dma_start(void)
{
    ++lcd_dma_frames;
    if (!lcd_dma_busy()) /* else it is in that mode, and not to be touched */
        slcd_pixel_mode();
    if (lcd_sync)
        lcd_sync_pending = true; /* the interrupt handler does the rest */
    else
        lcd_dma_kick();
}

static void lcd_dma_stale_none(void)
{
    lcd_dma_stale_count = 0;
}

static void lcd_dma_stale_all(void)
{
    lcd_dma_stale[0] = (struct lcd_rect){ 0, 0, LCD_WIDTH, LCD_HEIGHT };
    lcd_dma_stale_count = 1;
}

/* Clear both buffers and start the controller on the first one. */
static void lcd_dma_restart(bool two)
{
    REG_LCD_CTRL &= ~LCD_CTRL_ENA;
    memset(lcd_dma_frame, 0, sizeof(lcd_dma_frame));
    commit_dcache_range(lcd_dma_frame, sizeof(lcd_dma_frame));
    lcd_dma_double = two;
    lcd_dma_front = two ? 1 : 0; /* so that the first one is next */
    lcd_dma_stale_none();
    (void)lcd_dma_init_part('b');
    (void)lcd_dma_init_part('j');
    (void)lcd_dma_init_part('k');
}

static bool lcd_dma_send_blank(void)
{
    ++lcd_dma_frames;
    slcd_pixel_mode();
    lcd_dma_kick();
    if (!lcd_dma_wait())
        return false;
    if (lcd_dma_double)
        lcd_dma_front ^= 1;
    return true;
}

/* Use both buffers if the controller is seen to alternate between them. */
static bool lcd_dma_choose_buffers(void)
{
    uint32_t seen[4];

    lcd_dma_restart(true);
    for (unsigned int i = 0; i < ARRAYLEN(seen); ++i)
    {
        if (!lcd_dma_send_blank())
            return false;
        udelay(100);
        seen[i] = REG_LCD_SA1;
    }
    if (seen[0] != seen[1] && seen[0] == seen[2] && seen[1] == seen[3])
        return true;

    lcd_dma_restart(false);
    return lcd_dma_send_blank();
}

/* Give the pins back to the CPU and set the panel up again: the stream may
 * have stopped in the middle of a pixel. */
static void lcd_dma_stop(void)
{
    if (lcd_bus == LCD_BUS_GPIO)
        return;

    lcd_sync_pending = false; /* what is in the queue goes nowhere now */
    REG_LCD_CTRL &= ~LCD_CTRL_ENA;
    REG_SLCD_CTRL = 0;
    lcd_bus = LCD_BUS_GPIO;
    lcd_dma_step = 0;
    memset(lcd_shadow_valid, 0, sizeof(lcd_shadow_valid));
    lcd_ready = panel_power_on();
}

/* Only between frames. The clock keeps running. */
static bool lcd_dma_set_clock(unsigned int divider)
{
    REG_CPM_LPCDR = (REG_CPM_LPCDR & ~0x7ffu) | divider;
    udelay(100);
    return (REG_CPM_LPCDR & 0x7ffu) == divider;
}

/* Use the controller from the start as the boot loader left it, except for the
 * clock: with the one of the stock firmware a frame takes 14 ms instead of 25,
 * less than a scan of the panel. */
static uint32_t lcd_boot_clock;

static bool lcd_dma_autostart(void)
{
    if (!lcd_dma_preconfigured())
        return false;

    lcd_boot_clock = REG_CPM_LPCDR;
    lcd_dma_controller_init();
    lcd_bus = LCD_BUS_SLCD;
    if (panel_power_on())
    {
        /* The panel's memory holds noise: this sends empty frames. */
        if (lcd_dma_choose_buffers())
        {
            (void)lcd_dma_set_clock(LCD_CLOCK_DIVIDER);
            lcd_sync_init();
            lcd_bus = LCD_BUS_DMA;
            lcd_dma_step = 3;
            return true;
        }
    }
    ++lcd_dma_failures;
    REG_LCD_CTRL &= ~LCD_CTRL_ENA;
    REG_SLCD_CTRL = 0;
    lcd_bus = LCD_BUS_GPIO;
    return false;
}

/* Write back a part of a frame. For large ones flush the whole cache. */
static void lcd_dma_commit(const uint32_t *start, unsigned int pixels)
{
    if (pixels * sizeof(*start) > 2 * CACHE_SIZE)
        commit_dcache();
    else
        commit_dcache_range(start, pixels * sizeof(*start));
}

static bool lcd_dma_update_rects_locked(const struct lcd_rect *rects,
                                        int count, lcd_fbaddr_fn fbaddr,
                                        bool force)
{
    const uint32_t *shown = lcd_dma_frame[lcd_dma_front];
    unsigned int back = lcd_dma_double ? !lcd_dma_front : lcd_dma_front;
    uint32_t *frame = lcd_dma_frame[back];
    int first = LCD_WIDTH;
    int last = 0;
    bool changed = false;

    /* Do not touch the only buffer while it is being sent. Of two, the other
     * one is free unless the last frame still waits for its turn: then it is
     * the other one that is being sent. */
    if (lcd_dma_double ? lcd_sync_pending && !lcd_dma_idle() : !lcd_dma_wait())
        return false;

    /* Bring the buffer up to date where the new rectangles do not. The
     * framebuffer may hold things there that are not to be shown yet. */
    for (int i = 0; i < lcd_dma_stale_count; ++i)
    {
        const struct lcd_rect *old = &lcd_dma_stale[i];
        int n = 0;

        while (n < count &&
               (old->left < rects[n].left || old->right > rects[n].right ||
                old->top < rects[n].top || old->bottom > rects[n].bottom))
            ++n;
        if (n < count)
            continue;
        for (int column = old->left; column < old->right; ++column)
        {
            unsigned int index = column * LCD_HEIGHT + old->top;

            memcpy(&frame[index], &shown[index],
                   (old->bottom - old->top) * sizeof(*frame));
        }
        first = MIN(first, old->left);
        last = MAX(last, old->right);
    }

    for (int i = 0; i < count; ++i)
    {
        const struct lcd_rect *r = &rects[i];

        changed |= lcd_dma_convert(frame, shown, r->left, r->top,
                                   r->right - r->left, r->bottom - r->top,
                                   fbaddr);
        first = MIN(first, r->left);
        last = MAX(last, r->right);
    }

    if (first < last)
        lcd_dma_commit(&frame[first * LCD_HEIGHT],
                       (last - first) * LCD_HEIGHT);
    lcd_dma_stale_none();
    if (!changed && !force)
    {
        ++lcd_perf_unchanged;
        return true;
    }

    /* One frame may be on its way when this one gets in line for the next
     * mark, but not two. Waiting for its end here would leave an animation
     * 2 ms of each scan to spare. */
    if (lcd_dma_double)
    {
        if (lcd_sync_pending)
            lcd_sync_wait();
        if (!lcd_sync && !lcd_dma_idle())
            return false;
        memcpy(lcd_dma_stale, rects, count * sizeof(*rects));
        lcd_dma_stale_count = count;
    }
    lcd_dma_front = back;
    lcd_dma_start();
    ++lcd_perf_presented;
    ++lcd_perf_flush_completed;
    for (int i = 0; i < count; ++i)
        lcd_perf_presented_pixels +=
            (uint64_t)(rects[i].right - rects[i].left) *
            (rects[i].bottom - rects[i].top);
    return true;
}

static bool lcd_dma_update_locked(int x, int y, int width, int height,
                                  lcd_fbaddr_fn fbaddr, bool force)
{
    const struct lcd_rect rect = { x, y, x + width, y + height };

    return lcd_dma_update_rects_locked(&rect, 1, fbaddr, force);
}

static void *lcd_screen_address(int x, int y);

/* For another start of the player: the controller stops reading the RAM and is
 * left as the boot loader leaves it, with its clock running. */
void fiiox5_lcd_quiet(void)
{
    mutex_lock(&lcd_mutex);
    if (!lcd_asleep && lcd_bus == LCD_BUS_DMA)
        (void)lcd_dma_wait();
    __gpio_mask_irq(LCD_FRAME_MARK);
    lcd_sync_pending = false;
    REG_LCD_CTRL &= ~LCD_CTRL_ENA;
    if (lcd_boot_clock)
    {
        REG_CPM_LPCDR = lcd_boot_clock;
        udelay(100);
    }
}

/* The stock firmware's order (0x800227b0): display off, supply off, and the
 * bus as inputs so that it does not feed the panel. */
void lcd_sleep(void)
{
    mutex_lock(&lcd_mutex);
    if (lcd_ready && !lcd_asleep && lcd_bus == LCD_BUS_DMA && lcd_dma_wait())
    {
        __gpio_mask_irq(LCD_FRAME_MARK);
        slcd_command_mode();
        (void)panel_write(0x0007, 0x0000);
        udelay(200);
        __gpio_clear_pin(LCD_PANEL_POWER);
        REG_GPIO_PXFUNC(2) = LCD_BUS_MASK;
        REG_GPIO_PXSELC(2) = LCD_BUS_MASK;
        REG_GPIO_PXDIRC(2) = LCD_BUS_MASK;
        REG_GPIO_PXPES(2) = LCD_BUS_MASK;
        __gpio_as_input(LCD_RESET);
        lcd_sleep_tick = current_tick;
        lcd_asleep = true;
    }
    mutex_unlock(&lcd_mutex);
}

/* Returns with the framebuffer on the panel; takes about 80 ms */
static bool lcd_power_up(void)
{
    bool ok;

    mutex_lock(&lcd_mutex);
    if (!lcd_asleep)
    {
        mutex_unlock(&lcd_mutex);
        return false;
    }
    lcd_sync_marks = lcd_anim_clock();
    lcd_asleep = false;
    lcd_bus = LCD_BUS_SLCD;
    ok = panel_power_on();
    if (ok)
    {
        lcd_sync_init();
        lcd_bus = LCD_BUS_DMA;
        ok = lcd_dma_update_locked(0, 0, LCD_WIDTH, LCD_HEIGHT,
                                   lcd_screen_address, true) &&
             lcd_dma_wait();
    }
    if (!ok)
    {
        ++lcd_dma_failures;
        lcd_dma_stop();
    }
    mutex_unlock(&lcd_mutex);
    if (!ok)
        lcd_update();
    return true;
}

void lcd_awake(void)
{
    if (lcd_power_up())
        send_event(LCD_EVENT_ACTIVATION, NULL);
}

bool lcd_active(void)
{
    return !lcd_asleep;
}

/* The screen itself, whatever viewport the calling thread finds current */
static void *lcd_screen_address(int x, int y)
{
    return lcd_framebuffer_default.fb_ptr + y * LCD_WIDTH + x;
}

static void lcd_dma_set_source(unsigned int buffer, const uint32_t *source)
{
    struct lcd_dma_descriptor *desc =
        (struct lcd_dma_descriptor *)UNCACHED_ADDR(lcd_dma_descriptors);

    desc[2 + buffer].source = PHYSADDR((uint32_t)source);
    asm volatile("sync" ::: "memory");
}

static fb_data lcd_slide_frame[LCD_WIDTH * LCD_HEIGHT]
    __attribute__((aligned(32)));

static void *lcd_slide_address(int x, int y)
{
    return lcd_slide_frame + y * LCD_WIDTH + x;
}

/* Two screens side by side, put together in a frame of their own first: the
 * panel is fed by columns, so its rows cannot be sent one by one. */
bool lcd_slide_rect(int x, int y, int width, int height, int split,
                    const fb_data *left, int left_x,
                    const fb_data *right, int right_x)
{
    bool ok = false;

    if (width <= 0 || height <= 0)
        return true;
    mutex_lock(&lcd_mutex);
    if (lcd_asleep)
        ok = true;
    else if (lcd_ready && lcd_bus == LCD_BUS_DMA)
    {
        for (int row = y; row < y + height; ++row)
        {
            fb_data *to = lcd_slide_frame + row * LCD_WIDTH + x;

            memcpy(to, left + row * LCD_WIDTH + left_x,
                   split * sizeof(*to));
            memcpy(to + split, right + row * LCD_WIDTH + right_x,
                   (width - split) * sizeof(*to));
        }
        ok = lcd_dma_update_locked(x, y, width, height, lcd_slide_address,
                                   false);
        if (!ok)
        {
            ++lcd_dma_failures;
            lcd_dma_stop();
        }
    }
    mutex_unlock(&lcd_mutex);
    return ok;
}

/* Change the speed of the transfer until the next start: 0x0d is the default,
 * 0x18 is what the boot loader leaves. */
bool fiiox5_lcd_clock(unsigned int divider)
{
    bool ok = false;

    if (divider < LCD_CLOCK_DIVIDER || divider > 0x18)
        return false;
    mutex_lock(&lcd_mutex);
    if (lcd_bus == LCD_BUS_DMA && lcd_dma_wait())
        ok = lcd_dma_set_clock(divider);
    mutex_unlock(&lcd_mutex);
    return ok;
}

/* Frames by the number of scans since the one before, and start over */
void fiiox5_lcd_pace(uint32_t *state)
{
    int oldlevel = disable_irq_save();
    memcpy(state, lcd_pace, sizeof(lcd_pace));
    memset(lcd_pace, 0, sizeof(lcd_pace));
    restore_irq(oldlevel);
}

/* Bring-up in steps: 1 = controller only, the CPU keeps the pins;
 * 2 = panel set up again through the controller; 3 = first frame, and all
 * updates from then on. 0 = back to the CPU. */
bool fiiox5_lcd_dma_step(unsigned int step)
{
    bool ok = true;

    mutex_lock(&lcd_mutex);
    if (step == 0)
    {
        if (lcd_bus == LCD_BUS_GPIO)
            lcd_dma_step = 0;
        else
        {
            (void)lcd_dma_wait();
            lcd_dma_stop();
        }
        ok = lcd_ready;
    }
    else if (!lcd_ready || step != lcd_dma_step + 1)
        ok = false;
    else if (step == 1)
    {
        /* One buffer and no waiting for the panel in these trials */
        lcd_dma_double = false;
        lcd_dma_front = 0;
        lcd_dma_stale_none();
        lcd_sync = false;
        lcd_dma_controller_init();
    }
    else if (step == 2)
    {
        lcd_bus = LCD_BUS_SLCD;
        ok = panel_power_on();
    }
    else if (step == 3)
    {
        ok = lcd_dma_update_locked(0, 0, LCD_WIDTH, LCD_HEIGHT,
                                   lcd_screen_address,
                                   true) && lcd_dma_wait();
        if (ok)
            lcd_bus = LCD_BUS_DMA;
    }
    else
        ok = false;

    if (ok)
        lcd_dma_step = step;
    else if (lcd_bus != LCD_BUS_GPIO)
    {
        ++lcd_dma_failures;
        lcd_dma_stop();
    }
    mutex_unlock(&lcd_mutex);

    if (step == 0)
        lcd_update();
    return ok;
}

/* One part of step 1; '=' accepts the parts done so far as step 1. */
bool fiiox5_lcd_dma_part(char part)
{
    bool ok = false;

    mutex_lock(&lcd_mutex);
    if (lcd_ready && lcd_bus == LCD_BUS_GPIO)
    {
        lcd_dma_double = false;
        lcd_dma_front = 0;
        lcd_dma_stale_none();
        lcd_sync = false;
        if (part == '=')
        {
            lcd_dma_step = 1;
            ok = true;
        }
        else
            ok = lcd_dma_init_part(part);
    }
    mutex_unlock(&lcd_mutex);
    return ok;
}

/* Bars from left to right: red, green, blue, white, black, grey ramp, inside
 * a one pixel white frame. A red square marks the top left corner. */
void fiiox5_lcd_test_pattern(void)
{
    static const fb_data bars[5] = { 0xf800, 0x07e0, 0x001f, 0xffff, 0x0000 };

    for (int y = 0; y < LCD_HEIGHT; ++y)
    {
        fb_data *row = lcd_screen_address(0, y);

        for (int x = 0; x < LCD_WIDTH; ++x)
        {
            int bar = x * 6 / LCD_WIDTH;
            int level = y * 32 / LCD_HEIGHT;

            if (x == 0 || y == 0 || x == LCD_WIDTH - 1 || y == LCD_HEIGHT - 1)
                row[x] = 0xffff;
            else if (x >= 2 && x < 22 && y >= 2 && y < 22)
                row[x] = x < 4 || y < 4 || x >= 20 || y >= 20 ? 0 : 0xf800;
            else if (bar < 5)
                row[x] = bars[bar];
            else
                row[x] = (level << 11) | (level << 6) | level;
        }
    }
    lcd_update();
}

/* Microseconds for a full frame on the bus in use, 0 on failure */
unsigned int fiiox5_lcd_bench(void)
{
    unsigned int frames = lcd_bus == LCD_BUS_DMA ? 50 : 2;
    bool ok = true;
    long start;

    mutex_lock(&lcd_mutex);
    if (lcd_bus == LCD_BUS_DMA)
        ok = lcd_dma_wait();
    start = current_tick;
    /* An even number, so that the buffers keep their turns */
    for (unsigned int i = 0; i < frames && ok; ++i)
    {
        if (lcd_bus == LCD_BUS_DMA)
        {
            ++lcd_dma_frames;
            slcd_pixel_mode();
            lcd_dma_kick();
            ok = lcd_dma_wait();
        }
        else
            ok = lcd_flush_rect_locked(0, 0, LCD_WIDTH, LCD_HEIGHT,
                                lcd_screen_address);
    }
    start = current_tick - start;
    mutex_unlock(&lcd_mutex);
    return ok ? start * (1000000 / HZ) / frames : 0;
}

/* Microseconds to convert a full frame into panel order */
unsigned int fiiox5_lcd_convert_bench(void)
{
    long start;

    mutex_lock(&lcd_mutex);
    (void)lcd_dma_wait();
    start = current_tick;
    for (unsigned int i = 0; i < 20; ++i)
    {
        unsigned int back = lcd_dma_double ? !lcd_dma_front : lcd_dma_front;

        (void)lcd_dma_convert(lcd_dma_frame[back],
                              lcd_dma_frame[lcd_dma_front],
                              0, 0, LCD_WIDTH, LCD_HEIGHT,
                              lcd_screen_address);
        lcd_dma_commit(lcd_dma_frame[back], LCD_FRAME_PIXELS);
    }
    start = current_tick - start;
    /* It now holds the framebuffer, not what is shown: copy it all next time */
    if (lcd_dma_double)
    {
        lcd_dma_stale_all();
    }
    mutex_unlock(&lcd_mutex);
    return start * (1000000 / HZ) / 20;
}

/* Marks from the panel in half a second, frames sent without one, whether
 * frames wait for the mark, and the number of buffers in use */
void fiiox5_lcd_sync_state(uint32_t *state)
{
    uint32_t marks = lcd_sync_marks;

    sleep(HZ/2);
    state[0] = lcd_sync_marks - marks;
    state[1] = lcd_sync_missed;
    state[2] = lcd_sync;
    state[3] = lcd_dma_double ? 2 : 1;
    state[4] = lcd_sync_period / 3;
}

/* Move the mark to another panel line, and add a delay after it. */
bool fiiox5_lcd_sync_tune(unsigned int line, unsigned int delay_us)
{
    bool ok = false;

    if (line > 0x1ff || delay_us > 12000)
        return false;
    mutex_lock(&lcd_mutex);
    if (lcd_bus == LCD_BUS_DMA && lcd_dma_wait())
    {
        slcd_command_mode();
        ok = panel_write(LCD_FRAME_MARK_REG, LCD_FRAME_MARK_ENABLE | line) &&
             panel_command(0x0202);
        lcd_sync_delay_us = delay_us;
    }
    mutex_unlock(&lcd_mutex);
    return ok;
}

/* A bar that runs down the screen for five seconds. Where a frame shows half
 * drawn the bar has a step; the columns tell the place, 40 pixels each. */
void fiiox5_lcd_sync_test(void)
{
    long end = current_tick + 5 * HZ;

    for (int top = 0; TIME_BEFORE(current_tick, end);
         top = (top + 8) % (LCD_HEIGHT - 40))
    {
        for (int y = 0; y < LCD_HEIGHT; ++y)
        {
            fb_data *row = lcd_screen_address(0, y);
            bool bar = y >= top && y < top + 40;

            for (int x = 0; x < LCD_WIDTH; ++x)
                row[x] = bar ? 0x3cdf : x % 40 == 0 ? 0x4208 : 0;
        }
        lcd_update();
        yield();
    }
}

/* Turn waiting for the panel on or off. */
void fiiox5_lcd_sync_set(bool on)
{
    mutex_lock(&lcd_mutex);
    if (lcd_bus == LCD_BUS_DMA && lcd_dma_wait())
    {
        lcd_sync_missed_in_row = 0;
        lcd_sync = on;
    }
    mutex_unlock(&lcd_mutex);
}

/* Length of each half of the write strobe when the CPU drives the bus */
void fiiox5_lcd_gpio_delay(unsigned int nops)
{
    gpio_bus_nops = MIN(nops, 1000u);
}

void lcd_update_rect(int x, int y, int width, int height)
{
    bool dirty[LCD_DAMAGE_ROWS][LCD_DAMAGE_COLS];
    int first_tile_x;
    int first_tile_y;
    int last_tile_x;
    int last_tile_y;
    int dirty_count = 0;
    int tile_count = 0;
    int tile_x;
    int tile_y;
    bool all_ok = true;
    lcd_fbaddr_fn fbaddr;

    if (FIIO_X5_LCD_BRINGUP_STAGE <= 2 || !lcd_ready)
        return;
    if (lcd_hold_rect(x, y, width, height))
        return;
    if (lcd_asleep)
    {
        /* It gets everything when it wakes. A panic wants it now. */
        if (read_c0_status() & ST0_IE)
            return;
        (void)lcd_power_up();
    }

    if (x < 0)
    {
        width += x;
        x = 0;
    }
    if (y < 0)
    {
        height += y;
        y = 0;
    }
    if (x + width > LCD_WIDTH)
        width = LCD_WIDTH - x;
    if (y + height > LCD_HEIGHT)
        height = LCD_HEIGHT - y;
    if (width <= 0 || height <= 0)
        return;

    first_tile_x = x / LCD_DAMAGE_TILE_WIDTH;
    first_tile_y = y / LCD_DAMAGE_TILE_HEIGHT;
    last_tile_x = (x + width - 1) / LCD_DAMAGE_TILE_WIDTH;
    last_tile_y = (y + height - 1) / LCD_DAMAGE_TILE_HEIGHT;

    mutex_lock(&lcd_mutex);
    if (!lcd_ready)
    {
        mutex_unlock(&lcd_mutex);
        return;
    }

    ++lcd_perf_requests;
    fbaddr = FB_CURRENTVP_BUFFER->get_address_fn;

    if (lcd_bus == LCD_BUS_SLCD)
    {
        /* Between bring-up steps: the first frame will show it. */
        mutex_unlock(&lcd_mutex);
        return;
    }
    if (lcd_bus == LCD_BUS_DMA)
    {
        if (lcd_dma_update_locked(x, y, width, height, fbaddr, false))
        {
            mutex_unlock(&lcd_mutex);
            return;
        }
        /* Carry on below with the whole screen on the slow path. */
        ++lcd_dma_failures;
        lcd_dma_stop();
        x = y = 0;
        width = LCD_WIDTH;
        height = LCD_HEIGHT;
        first_tile_x = first_tile_y = 0;
        last_tile_x = LCD_DAMAGE_COLS - 1;
        last_tile_y = LCD_DAMAGE_ROWS - 1;
    }

    memset(dirty, 0, sizeof(dirty));

    for (tile_y = first_tile_y; tile_y <= last_tile_y; ++tile_y)
    {
        int top = MAX(y, tile_y * LCD_DAMAGE_TILE_HEIGHT);
        int bottom = MIN(y + height,
                         (tile_y + 1) * LCD_DAMAGE_TILE_HEIGHT);

        for (tile_x = first_tile_x; tile_x <= last_tile_x; ++tile_x)
        {
            int left = MAX(x, tile_x * LCD_DAMAGE_TILE_WIDTH);
            int right = MIN(x + width,
                            (tile_x + 1) * LCD_DAMAGE_TILE_WIDTH);

            dirty[tile_y][tile_x] =
                lcd_damage_tile_changed(left, top, right, bottom, fbaddr);
            dirty_count += dirty[tile_y][tile_x] ? 1 : 0;
            ++tile_count;
        }
    }

    if (dirty_count == 0)
    {
        ++lcd_perf_unchanged;
        mutex_unlock(&lcd_mutex);
        return;
    }

    /* Large scene changes are cheaper as one panel transaction. */
    if (dirty_count * 2 >= tile_count)
    {
        if (lcd_flush_rect_locked(x, y, width, height, fbaddr))
            ++lcd_perf_presented;
        else
            ++lcd_perf_failed;
        mutex_unlock(&lcd_mutex);
        return;
    }

    for (tile_y = first_tile_y; tile_y <= last_tile_y && lcd_ready; ++tile_y)
    {
        int top = MAX(y, tile_y * LCD_DAMAGE_TILE_HEIGHT);
        int bottom = MIN(y + height,
                         (tile_y + 1) * LCD_DAMAGE_TILE_HEIGHT);

        tile_x = first_tile_x;
        while (tile_x <= last_tile_x)
        {
            int run_first;
            int run_last;
            int left;
            int right;

            while (tile_x <= last_tile_x && !dirty[tile_y][tile_x])
                ++tile_x;
            if (tile_x > last_tile_x)
                break;

            run_first = tile_x;
            while (tile_x <= last_tile_x && dirty[tile_y][tile_x])
                ++tile_x;
            run_last = tile_x - 1;

            left = MAX(x, run_first * LCD_DAMAGE_TILE_WIDTH);
            right = MIN(x + width,
                        (run_last + 1) * LCD_DAMAGE_TILE_WIDTH);
            if (!lcd_flush_rect_locked(left, top, right - left,
                                       bottom - top, fbaddr))
            {
                all_ok = false;
                break;
            }
        }
    }

    if (all_ok && lcd_ready)
        ++lcd_perf_presented;
    else
        ++lcd_perf_failed;
    mutex_unlock(&lcd_mutex);
}

/* From lcd-slide.c: within the screen, none empty, not held */
void lcd_update_rects(const struct lcd_rect *rects, int count)
{
    mutex_lock(&lcd_mutex);
    if (lcd_ready && !lcd_asleep && lcd_bus == LCD_BUS_DMA)
    {
        bool ok = lcd_dma_update_rects_locked(rects, count,
                             FB_CURRENTVP_BUFFER->get_address_fn, false);

        ++lcd_perf_requests;
        if (!ok)
        {
            ++lcd_dma_failures;
            lcd_dma_stop();
        }
        mutex_unlock(&lcd_mutex);
        if (!ok)
            lcd_update();
        return;
    }
    mutex_unlock(&lcd_mutex);
    for (int i = 0; i < count; ++i)
        lcd_update_rect(rects[i].left, rects[i].top,
                        rects[i].right - rects[i].left,
                        rects[i].bottom - rects[i].top);
}

void fiiox5_lcd_emergency_update(void)
{
#ifdef FIIO_X5_LCD_GPIO_BITBANG
    void *(*fbaddr)(int x, int y);

    if (!lcd_ready)
        return;

    /* Recovery runs with IRQs disabled and deliberately bypasses lcd_mutex:
     * it must still paint a final screen if another thread wedged the
     * experimental fast path while owning the lock. */
    backlight_hw_emergency();
    memset(lcd_shadow_valid, 0, sizeof(lcd_shadow_valid));
    if (lcd_bus != LCD_BUS_GPIO)
    {
        (void)lcd_dma_wait();
        lcd_dma_stop();
    }
    gpio_bus_init();
    if (!panel_set_window(0, 0, LCD_WIDTH, LCD_HEIGHT))
        return;

    fbaddr = lcd_framebuffer_default.get_address_fn;
    for (int column = 0; column < LCD_WIDTH; ++column)
        for (int row = 0; row < LCD_HEIGHT; ++row)
            gpio_data16(*(fb_data *)fbaddr(column, row));
#endif
}
