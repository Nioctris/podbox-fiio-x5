/***************************************************************************
 * One-shot PLL1-172 BCLK-on/BCLK-stop OSS24 diagnostic for first-generation
 * FiiO X5. It restages accepted MCLK /7, I2SDIV /2 and OSS24, then briefly
 * clears and reasserts STPBK while replay/TDMS, DMA and FIFO traffic remain off.
 * It never changes PACK16, enables replay/DMA, flushes/writes the FIFO, alters
 * endpoints/UAC, or invokes storage/NAND paths.
 ****************************************************************************/

#include "config.h"

#ifdef FIIO_X5_PLL172_DIAGNOSTIC

#include "audio.h"
#include "cpu.h"
#include "kernel.h"
#include "pcm.h"
#include "pcm-internal.h"
#include "stdio.h"
#include "system.h"
#include "usb.h"
#include "pll172-diag-fiio-x5.h"
#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
#include "pcm-fiio-x5-direct.h"
#endif

#define PLL172_RECORD_ADDR       0xa1fff000u
#define PLL172_RECORD_MAGIC      0x42323431u /* B241: BCLK-on OSS24 v1 */
#define PLL172_RECORD_VERSION    1u
#define PLL172_TARGET_CPPCR1     0x560e0080u
#define PLL172_BASELINE_CPPCR1   0x480900c5u
#define PLL172_BASELINE_I2SCDR   0xc000000eu
#define PLL172_BASELINE_I2SCR    0x00000010u
#define PLL172_BASELINE_I2SDIV   0x00000003u
#define PLL172_BASELINE_AIC_CR   0x010c4000u
#define PLL172_QUIESCED_AIC_CR   0x010c0000u
#define PLL172_OSS24_AIC_CR      0x01240000u
#define PLL172_I2S_PIN_STATE      0x000002cdu
#define PLL172_MCLK_I2SCDR       0xc0000006u
#define PLL172_BCLK_I2SDIV       0x00000001u
/* Only PLL1S/LOCK are sanitized in a rollback write. ON/OFF are additionally
 * ignored for readback comparison because they are hardware status. */
#define PLL172_WRITE_SANITIZE    (CPPCR1_PLL1S | CPPCR1_LOCK)
#define PLL172_READ_VOLATILE     (PLL172_WRITE_SANITIZE | \
                                  CPPCR1_PLL1OFF | CPPCR1_PLL1ON)
#define PLL172_POLL_LIMIT        1000000u
#define PLL172_DEADLINE_TICKS    MAX(1, HZ / 10)
#define PLL172_WORKER_DELAY      MAX(1, HZ / 2)
#define PLL172_EVENT_GO          1
#define PLL172_LINE_MUTE_BIT     BIT25
#define PLL172_HP_MUTE_BIT       BIT12
#define PLL172_QUAL_SAW_LOW      BIT0
#define PLL172_QUAL_STABLE       BIT1
#define PLL172_BCLK_CDR_FIRST       BIT0
#define PLL172_BCLK_STOP_FIRST      BIT1
#define PLL172_BCLK_DIV_FIRST       BIT2
#define PLL172_BCLK_CDR_SECOND      BIT3
#define PLL172_BCLK_STOP_SECOND     BIT4
#define PLL172_BCLK_DIV_SECOND      BIT5
#define PLL172_BCLK_STAGE_MASK      (PLL172_BCLK_CDR_FIRST | \
                                     PLL172_BCLK_STOP_FIRST | \
                                     PLL172_BCLK_DIV_FIRST | \
                                     PLL172_BCLK_CDR_SECOND | \
                                     PLL172_BCLK_STOP_SECOND | \
                                     PLL172_BCLK_DIV_SECOND)
#define PLL172_BCLK_RESTORE_SHIFT   8
#define PLL172_BCLK_QUALIFIED       (PLL172_BCLK_STAGE_MASK | \
                                     (PLL172_BCLK_STAGE_MASK << \
                                      PLL172_BCLK_RESTORE_SHIFT))
#define PLL172_OSS24_CDR_FIRST       BIT0
#define PLL172_OSS24_STOP_FIRST      BIT1
#define PLL172_OSS24_DIV_FIRST       BIT2
#define PLL172_OSS24_OSS_FIRST       BIT3
#define PLL172_OSS24_PACK16_FIRST    BIT4
#define PLL172_OSS24_FIFO_FIRST      BIT5
#define PLL172_OSS24_CDR_SECOND      BIT8
#define PLL172_OSS24_STOP_SECOND     BIT9
#define PLL172_OSS24_DIV_SECOND      BIT10
#define PLL172_OSS24_OSS_SECOND      BIT11
#define PLL172_OSS24_PACK16_SECOND   BIT12
#define PLL172_OSS24_FIFO_SECOND     BIT13
#define PLL172_OSS24_STAGE_MASK      (PLL172_OSS24_CDR_FIRST | \
                                     PLL172_OSS24_STOP_FIRST | \
                                     PLL172_OSS24_DIV_FIRST | \
                                     PLL172_OSS24_OSS_FIRST | \
                                     PLL172_OSS24_PACK16_FIRST | \
                                     PLL172_OSS24_FIFO_FIRST | \
                                     PLL172_OSS24_CDR_SECOND | \
                                     PLL172_OSS24_STOP_SECOND | \
                                     PLL172_OSS24_DIV_SECOND | \
                                     PLL172_OSS24_OSS_SECOND | \
                                     PLL172_OSS24_PACK16_SECOND | \
                                     PLL172_OSS24_FIFO_SECOND)
#define PLL172_OSS24_RESTORE_SHIFT   16
#define PLL172_OSS24_QUALIFIED       (PLL172_OSS24_STAGE_MASK | \
                                     (PLL172_OSS24_STAGE_MASK << \
                                      PLL172_OSS24_RESTORE_SHIFT))
#define PLL172_BCLKON_CDR_FIRST       BIT0
#define PLL172_BCLKON_GATE_FIRST      BIT1
#define PLL172_BCLKON_DIV_FIRST       BIT2
#define PLL172_BCLKON_OSS_FIRST       BIT3
#define PLL172_BCLKON_PACK16_FIRST    BIT4
#define PLL172_BCLKON_DMA_FIRST       BIT5
#define PLL172_BCLKON_FIFO_FIRST      BIT6
#define PLL172_BCLKON_MUTE_FIRST      BIT7
#define PLL172_BCLKON_PINMUX_FIRST    BIT8
#define PLL172_BCLKON_I2SSR_FIRST     BIT9
#define PLL172_BCLKON_CDR_SECOND      BIT16
#define PLL172_BCLKON_GATE_SECOND     BIT17
#define PLL172_BCLKON_DIV_SECOND      BIT18
#define PLL172_BCLKON_OSS_SECOND      BIT19
#define PLL172_BCLKON_PACK16_SECOND   BIT20
#define PLL172_BCLKON_DMA_SECOND      BIT21
#define PLL172_BCLKON_FIFO_SECOND     BIT22
#define PLL172_BCLKON_MUTE_SECOND     BIT23
#define PLL172_BCLKON_PINMUX_SECOND   BIT24
#define PLL172_BCLKON_I2SSR_SECOND    BIT25
#define PLL172_BCLKON_STAGE_MASK      (PLL172_BCLKON_CDR_FIRST | \
                                     PLL172_BCLKON_GATE_FIRST | \
                                     PLL172_BCLKON_DIV_FIRST | \
                                     PLL172_BCLKON_OSS_FIRST | \
                                     PLL172_BCLKON_PACK16_FIRST | \
                                     PLL172_BCLKON_DMA_FIRST | \
                                     PLL172_BCLKON_FIFO_FIRST | \
                                     PLL172_BCLKON_MUTE_FIRST | \
                                     PLL172_BCLKON_PINMUX_FIRST | \
                                     PLL172_BCLKON_I2SSR_FIRST | \
                                     PLL172_BCLKON_CDR_SECOND | \
                                     PLL172_BCLKON_GATE_SECOND | \
                                     PLL172_BCLKON_DIV_SECOND | \
                                     PLL172_BCLKON_OSS_SECOND | \
                                     PLL172_BCLKON_PACK16_SECOND | \
                                     PLL172_BCLKON_DMA_SECOND | \
                                     PLL172_BCLKON_FIFO_SECOND | \
                                     PLL172_BCLKON_MUTE_SECOND | \
                                     PLL172_BCLKON_PINMUX_SECOND | \
                                     PLL172_BCLKON_I2SSR_SECOND)

/* Terminal states remain stable until reboot; the diagnostic is one-shot. */
enum pll172_state
{
    PLL172_IDLE = 0,
    PLL172_ARMED,
    PLL172_QUEUED,
    PLL172_RUNNING,
    PLL172_PASS,
    PLL172_PASS_AMBIGUOUS,
    PLL172_TARGET_TIMEOUT,
    PLL172_ROLLBACK_TIMEOUT,
    PLL172_REFUSED,
    PLL172_LIFECYCLE_FAILED,
};

enum pll172_phase
{
    PLL172_PHASE_EMPTY = 0,
    PLL172_PHASE_CAPTURED,
    PLL172_PHASE_QUIESCED,
    PLL172_PHASE_BEFORE_TARGET,
    PLL172_PHASE_AFTER_TARGET,
    PLL172_PHASE_TARGET_LOCKED,
    PLL172_PHASE_TARGET_TIMEOUT,
    PLL172_PHASE_BEFORE_MCLK,
    PLL172_PHASE_AFTER_MCLK,
    PLL172_PHASE_MCLK_QUALIFIED,
    PLL172_PHASE_MCLK_FAILED,
    PLL172_PHASE_BEFORE_BCLK_DIV,
    PLL172_PHASE_AFTER_BCLK_DIV,
    PLL172_PHASE_BCLK_DIV_QUALIFIED,
    PLL172_PHASE_BCLK_DIV_FAILED,
    PLL172_PHASE_BEFORE_OSS24,
    PLL172_PHASE_AFTER_OSS24,
    PLL172_PHASE_OSS24_QUALIFIED,
    PLL172_PHASE_OSS24_FAILED,
    PLL172_PHASE_BEFORE_BCLK_ON,
    PLL172_PHASE_AFTER_BCLK_ON,
    PLL172_PHASE_BCLK_ON_QUALIFIED,
    PLL172_PHASE_BCLK_ON_FAILED,
    PLL172_PHASE_BEFORE_BCLK_STOP,
    PLL172_PHASE_AFTER_BCLK_STOP,
    PLL172_PHASE_BCLK_STOP_QUALIFIED,
    PLL172_PHASE_BCLK_STOP_FAILED,
    PLL172_PHASE_BEFORE_OSS24_RESTORE,
    PLL172_PHASE_AFTER_OSS24_RESTORE,
    PLL172_PHASE_OSS24_RESTORE_QUALIFIED,
    PLL172_PHASE_OSS24_RESTORE_FAILED,
    PLL172_PHASE_BEFORE_BCLK_RESTORE,
    PLL172_PHASE_AFTER_BCLK_RESTORE,
    PLL172_PHASE_BCLK_RESTORE_QUALIFIED,
    PLL172_PHASE_BCLK_RESTORE_FAILED,
    PLL172_PHASE_BEFORE_MCLK_DETACH,
    PLL172_PHASE_AFTER_MCLK_DETACH,
    PLL172_PHASE_BEFORE_ROLLBACK,
    PLL172_PHASE_AFTER_ROLLBACK,
    PLL172_PHASE_ROLLBACK_LOCKED,
    PLL172_PHASE_ROLLBACK_TIMEOUT,
    PLL172_PHASE_RESTORED,
    PLL172_PHASE_TERMINAL,
};

enum pll172_error
{
    PLL172_ERR_MODE       = BIT0,
    PLL172_ERR_STUB       = BIT1,
    PLL172_ERR_AUDIO      = BIT2,
    PLL172_ERR_REPLAY     = BIT3,
    PLL172_ERR_DMA        = BIT4,
    PLL172_ERR_PLL        = BIT5,
    PLL172_ERR_GPIO       = BIT6,
    PLL172_ERR_TOKEN      = BIT7,
    PLL172_ERR_STATE      = BIT8,
    PLL172_ERR_TARGET     = BIT9,
    PLL172_ERR_ROLLBACK   = BIT10,
    PLL172_ERR_RESTORE    = BIT11,
    PLL172_ERR_QUIESCE    = BIT12,
    PLL172_ERR_RESET      = BIT13,
    PLL172_ERR_MCLK       = BIT14,
    PLL172_ERR_BCLK       = BIT15,
    PLL172_ERR_OSS24      = BIT16,
    PLL172_ERR_BCLK_ON    = BIT17,
};

struct pll172_record
{
    uint32_t magic;
    uint32_t version;
    uint32_t sequence;
    uint32_t state;
    uint32_t phase;
    uint32_t phase_inv;
    uint32_t token;
    uint32_t error;
    uint32_t start_tick;
    uint32_t end_tick;
    uint32_t usb_reset_generation;
    uint32_t before_thread;
    uint32_t before_cp0_status;
    uint32_t before_cpccr;
    uint32_t before_cppcr1;
    uint32_t before_i2scdr;
    uint32_t before_i2scr;
    uint32_t before_aic_fr;
    uint32_t before_aic_cr;
    uint32_t before_aic_i2sdiv;
    uint32_t before_aic_sr;
    uint32_t before_aic_i2ssr;
    uint32_t before_dma_dccsr;
    uint32_t before_dma_dsar;
    uint32_t before_dma_dtar;
    uint32_t before_dma_dtcr;
    uint32_t before_dma_drsr;
    uint32_t before_dma_dcmd;
    uint32_t before_dma_dmacr;
    uint32_t before_dma_ipr;
    uint32_t before_dma_cke;
    uint32_t before_dma_irq_mask;
    uint32_t before_gpio_state;
    uint32_t before_i2s_pin_state;
    uint32_t target_cppcr1;
    uint32_t target_polls;
    uint32_t bclk_target_i2sdiv;
    uint32_t target_qualification;
    uint32_t bclk_qualification;
    uint32_t oss24_target_aic_cr;
    uint32_t oss24_qualification;
    uint32_t bclk_on_i2scr;
    uint32_t bclk_on_aic_cr;
    uint32_t bclk_on_aic_sr;
    uint32_t bclk_on_aic_i2ssr;
    uint32_t bclk_on_qualification;
    uint32_t bclk_stop_i2scr;
    uint32_t bclk_stop_aic_cr;
    uint32_t bclk_stop_aic_sr;
    uint32_t bclk_stop_aic_i2ssr;
    uint32_t bclk_stop_qualification;
    uint32_t oss24_restore_aic_cr;
    uint32_t rollback_cppcr1;
    uint32_t rollback_polls;
    uint32_t bclk_restore_i2sdiv;
    uint32_t rollback_qualification;
    uint32_t after_usb_reset_generation;
    uint32_t after_cpccr;
    uint32_t after_cppcr1;
    uint32_t after_i2scdr;
    uint32_t after_i2scr;
    uint32_t after_aic_fr;
    uint32_t after_aic_cr;
    uint32_t after_aic_i2sdiv;
    uint32_t after_aic_sr;
    uint32_t after_aic_i2ssr;
    uint32_t after_dma_dccsr;
    uint32_t after_dma_dsar;
    uint32_t after_dma_dtar;
    uint32_t after_dma_dtcr;
    uint32_t after_dma_drsr;
    uint32_t after_dma_dcmd;
    uint32_t after_dma_dmacr;
    uint32_t after_dma_ipr;
    uint32_t after_dma_cke;
    uint32_t after_dma_irq_mask;
    uint32_t after_gpio_state;
    uint32_t after_i2s_pin_state;
    uint32_t reserved;
    uint32_t checksum;
};

_Static_assert(sizeof(struct pll172_record) == 320,
               "B241 breadcrumb layout must remain exactly 320 bytes");

static volatile struct pll172_record * const pll172_record =
    (volatile struct pll172_record *)PLL172_RECORD_ADDR;
static volatile enum pll172_state pll172_state = PLL172_IDLE;
static struct semaphore pll172_wakeup;
static long pll172_stack[DEFAULT_STACK_SIZE / sizeof(long)];
static bool pll172_worker_ready;
#ifndef FIIO_X5_PLL172_RECORD_ONLY
static volatile bool pll172_mutation_started;
#endif
static uint32_t pll172_sequence;

extern bool fiiox5_usb_pll172_probe_ready(void);
extern uint32_t fiiox5_usb_reset_generation(void);
extern bool fiiox5_debug_audio_probe_active(void);

static uint32_t pll172_checksum(void)
{
    const volatile uint32_t *word = (const volatile uint32_t *)pll172_record;
    uint32_t value = 0x811c9dc5u;
    size_t count = offsetof(struct pll172_record, checksum) / sizeof(uint32_t);

    for (size_t i = 0; i < count; ++i)
        value = (value ^ word[i]) * 0x01000193u;
    return value;
}

static void pll172_commit(void)
{
    /* The record is written through KSEG1, so no cache maintenance may write
     * a stale KSEG0 line over the retained breadcrumb. Order payload stores
     * before the checksum so a reset-boundary reader can reject torn state. */
    __asm__ volatile("sync" ::: "memory");
    pll172_record->checksum = pll172_checksum();
    __asm__ volatile("sync" ::: "memory");
}

static void pll172_set_phase(enum pll172_phase phase)
{
    pll172_record->phase = phase;
    pll172_record->phase_inv = ~((uint32_t)phase);
    pll172_commit();
}

static void pll172_reset_record(void)
{
    volatile uint32_t *word = (volatile uint32_t *)pll172_record;
    size_t count = sizeof(struct pll172_record) / sizeof(uint32_t);

    for (size_t i = 0; i < count; ++i)
        word[i] = 0;
    pll172_record->magic = PLL172_RECORD_MAGIC;
    pll172_record->version = PLL172_RECORD_VERSION;
    pll172_record->sequence = ++pll172_sequence;
    pll172_commit();
}

static uint32_t pll172_gpio_state(void)
{
    uint32_t state = 0;

    if (REG_GPIO_PXFUN(0) & PLL172_LINE_MUTE_BIT) state |= BIT0;
    if (REG_GPIO_PXDIR(0) & PLL172_LINE_MUTE_BIT) state |= BIT1;
    if (REG_GPIO_PXDAT(0) & PLL172_LINE_MUTE_BIT) state |= BIT2;
    if (REG_GPIO_PXFUN(1) & PLL172_HP_MUTE_BIT) state |= BIT8;
    if (REG_GPIO_PXDIR(1) & PLL172_HP_MUTE_BIT) state |= BIT9;
    if (REG_GPIO_PXDAT(1) & PLL172_HP_MUTE_BIT) state |= BIT10;
    return state;
}

/* Pack the stock I2S pin functions as three bits per pin:
 * FUN | (TRG << 1) | (SEL << 2), at PD12, PD13, PE5 and PE7 respectively.
 * The worker only reads this tuple; v140 never changes a pinmux register. */
static uint32_t pll172_i2s_pin_state(void)
{
    uint32_t state = 0;
    uint32_t pd_fun = REG_GPIO_PXFUN(3);
    uint32_t pd_trg = REG_GPIO_PXTRG(3);
    uint32_t pd_sel = REG_GPIO_PXSEL(3);
    uint32_t pe_fun = REG_GPIO_PXFUN(4);
    uint32_t pe_trg = REG_GPIO_PXTRG(4);
    uint32_t pe_sel = REG_GPIO_PXSEL(4);

#define PLL172_PIN_STATE(fun, trg, sel, bit, shift) \
    (((((fun) >> (bit)) & 1u) | ((((trg) >> (bit)) & 1u) << 1) | \
      ((((sel) >> (bit)) & 1u) << 2)) << (shift))
    state |= PLL172_PIN_STATE(pd_fun, pd_trg, pd_sel, 12, 0);
    state |= PLL172_PIN_STATE(pd_fun, pd_trg, pd_sel, 13, 3);
    state |= PLL172_PIN_STATE(pe_fun, pe_trg, pe_sel, 5, 6);
    state |= PLL172_PIN_STATE(pe_fun, pe_trg, pe_sel, 7, 9);
#undef PLL172_PIN_STATE
    return state;
}

static uint32_t pll172_preconditions(uint32_t cp0_status)
{
    const volatile uint32_t *stub = (const volatile uint32_t *)0xa2000000u;
    uint32_t error = 0;

    if (usb_get_mode() != USB_MODE_DEBUG || !usb_inserted() ||
        !fiiox5_usb_pll172_probe_ready() ||
        fiiox5_usb_reset_generation() !=
            pll172_record->usb_reset_generation)
        error |= PLL172_ERR_MODE;
    if (stub[0] != 0x04100001 || stub[2] != 0x27e2fff8 ||
        stub[3] != 0x0040d025)
        error |= PLL172_ERR_STUB;
    if (!(cp0_status & ST0_IE))
        error |= PLL172_ERR_STATE;
    if (audio_status() != 0 || pcm_is_playing() ||
        fiiox5_debug_audio_probe_active())
        error |= PLL172_ERR_AUDIO;
#ifdef FIIO_X5_USB_AUDIO_DIRECT_24
    if (fiiox5_pcm24_owned() || fiiox5_pcm24_active())
        error |= PLL172_ERR_AUDIO;
#endif
    if (REG_AIC_CR & AIC_CR_ERPL)
        error |= PLL172_ERR_REPLAY;
    if (REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) != 0 ||
        REG_DMAC_DTCR(DMA_AIC_TX_CHANNEL) != 0 ||
        (REG_DMAC_DMAIPR(0) & BIT0) != 0)
        error |= PLL172_ERR_DMA;
    if ((REG_CPM_CPPCR1 & (CPPCR1_PLL1EN | CPPCR1_PLL1S)) !=
        (CPPCR1_PLL1EN | CPPCR1_PLL1S))
        error |= PLL172_ERR_PLL;
    if ((REG_GPIO_PXFUN(0) & PLL172_LINE_MUTE_BIT) ||
        (REG_GPIO_PXFUN(1) & PLL172_HP_MUTE_BIT) ||
        !(REG_GPIO_PXDIR(0) & PLL172_LINE_MUTE_BIT) ||
        !(REG_GPIO_PXDIR(1) & PLL172_HP_MUTE_BIT) ||
        pll172_i2s_pin_state() != PLL172_I2S_PIN_STATE)
        error |= PLL172_ERR_GPIO;
    return error;
}

static uint32_t pll172_oss24_baseline_preconditions(void)
{
    if (REG_CPM_CPPCR1 != PLL172_BASELINE_CPPCR1 ||
        REG_CPM_I2SCDR != PLL172_BASELINE_I2SCDR ||
        REG_AIC_I2SCR != PLL172_BASELINE_I2SCR ||
        REG_AIC_I2SDIV != PLL172_BASELINE_I2SDIV ||
        REG_AIC_CR != PLL172_BASELINE_AIC_CR ||
        __aic_get_transmit_resident() != 0 ||
        REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) != 0 ||
        REG_DMAC_DTCR(DMA_AIC_TX_CHANNEL) != 0 ||
        (REG_DMAC_DMAIPR(0) & BIT0) != 0 ||
        pll172_i2s_pin_state() != PLL172_I2S_PIN_STATE)
        return PLL172_ERR_OSS24;
    return 0;
}

static void pll172_capture(void)
{
    pll172_record->before_thread = (uint32_t)(uintptr_t)thread_self();
    pll172_record->before_cp0_status = read_c0_status();
    pll172_record->before_cpccr = REG_CPM_CPCCR;
    pll172_record->before_cppcr1 = REG_CPM_CPPCR1;
    pll172_record->before_i2scdr = REG_CPM_I2SCDR;
    pll172_record->before_i2scr = REG_AIC_I2SCR;
    pll172_record->before_aic_fr = REG_AIC_FR;
    pll172_record->before_aic_cr = REG_AIC_CR;
    pll172_record->before_aic_i2sdiv = REG_AIC_I2SDIV;
    pll172_record->before_aic_sr = REG_AIC_SR;
    pll172_record->before_aic_i2ssr = REG_AIC_I2SSR;
    pll172_record->before_dma_dccsr = REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL);
    pll172_record->before_dma_dsar = REG_DMAC_DSAR(DMA_AIC_TX_CHANNEL);
    pll172_record->before_dma_dtar = REG_DMAC_DTAR(DMA_AIC_TX_CHANNEL);
    pll172_record->before_dma_dtcr = REG_DMAC_DTCR(DMA_AIC_TX_CHANNEL);
    pll172_record->before_dma_drsr = REG_DMAC_DRSR(DMA_AIC_TX_CHANNEL);
    pll172_record->before_dma_dcmd = REG_DMAC_DCMD(DMA_AIC_TX_CHANNEL);
    pll172_record->before_dma_dmacr = REG_DMAC_DMACR(0);
    pll172_record->before_dma_ipr = REG_DMAC_DMAIPR(0) & BIT0;
    pll172_record->before_dma_cke = REG_DMAC_DMACKE(0) & BIT0;
    pll172_record->before_dma_irq_mask =
        REG_INTC_ICMR(DMA_IRQ(DMA_AIC_TX_CHANNEL) / 32) &
        (1u << (DMA_IRQ(DMA_AIC_TX_CHANNEL) % 32));
    pll172_record->before_gpio_state = pll172_gpio_state();
    pll172_record->before_i2s_pin_state = pll172_i2s_pin_state();
    pll172_record->start_tick = current_tick;
    pll172_set_phase(PLL172_PHASE_CAPTURED);
}

static bool pll172_wait_lock(uint32_t expected_programming,
                             uint32_t *polls, uint32_t *saw_low,
                             uint32_t *stable)
{
    long start = current_tick;
    long deadline = start + PLL172_DEADLINE_TICKS;
    uint32_t count = 0;
    bool low = false;
    bool first_high = false;

    expected_programming &= ~PLL172_READ_VOLATILE;
    while (count < PLL172_POLL_LIMIT && !TIME_AFTER(current_tick, deadline))
    {
        uint32_t value = REG_CPM_CPPCR1;
        count++;
        if ((value & ~PLL172_READ_VOLATILE) != expected_programming)
            continue;
        if (!(value & CPPCR1_PLL1S))
        {
            low = true;
            continue;
        }
        first_high = true;
        break;
    }

    *polls = count;
    *saw_low = low;
    *stable = 0;
    if (!first_high)
        return false;

    udelay(100);
    uint32_t second = REG_CPM_CPPCR1;
    if ((second & ~PLL172_READ_VOLATILE) == expected_programming &&
        (second & CPPCR1_PLL1S))
    {
        *stable = 1;
        return true;
    }
    return false;
}

/* Keep BCLK stopped through baseline CDR restoration and its complete
 * non-GPIO readback. Only a clean candidate is allowed to restore STPBK. */
static void pll172_restore_core_stopped(void)
{
    uint32_t saved_cr = pll172_record->before_aic_cr;
    uint32_t saved_i2scdr = pll172_record->before_i2scdr;

    REG_AIC_I2SCR |= AIC_I2SCR_STPBK;
    REG_CPM_I2SCDR = saved_i2scdr;
    __cpm_enable_pll_change();
    REG_AIC_CR = (REG_AIC_CR & ~(AIC_CR_ERPL | AIC_CR_TDMS)) |
                 (saved_cr & (AIC_CR_ERPL | AIC_CR_TDMS));
}

static bool pll172_restore_bclk_baseline(void)
{
    uint32_t saved_i2scr = pll172_record->before_i2scr;

    REG_AIC_I2SCR = (REG_AIC_I2SCR & ~AIC_I2SCR_STPBK) |
                    (saved_i2scr & AIC_I2SCR_STPBK);
    return REG_AIC_I2SCR == saved_i2scr;
}

static void pll172_restore_gpio(void)
{
    if (pll172_record->before_gpio_state & BIT2)
        REG_GPIO_PXDATS(0) = PLL172_LINE_MUTE_BIT;
    else
        REG_GPIO_PXDATC(0) = PLL172_LINE_MUTE_BIT;
    if (pll172_record->before_gpio_state & BIT10)
        REG_GPIO_PXDATS(1) = PLL172_HP_MUTE_BIT;
    else
        REG_GPIO_PXDATC(1) = PLL172_HP_MUTE_BIT;
}

static void pll172_fail_silent(void)
{
    REG_GPIO_PXDATS(0) = PLL172_LINE_MUTE_BIT;
    REG_GPIO_PXDATS(1) = PLL172_HP_MUTE_BIT;
    REG_AIC_CR &= ~(AIC_CR_ERPL | AIC_CR_TDMS);
    REG_AIC_I2SCR |= AIC_I2SCR_STPBK;
    REG_CPM_I2SCDR &= ~I2SCDR_I2CS;
    __cpm_enable_pll_change();
}

void fiiox5_pll172_diag_usb_reset(void)
{
#ifndef FIIO_X5_PLL172_RECORD_ONLY
    /* Before the first safety write, reset/capture refusal must remain a
     * zero-write path. Once mutation begins, every later reset ISR immediately
     * reasserts the full fail-silent envelope; host live-generation attestation
     * separately makes the retained result non-accepting. */
    if (pll172_mutation_started)
        pll172_fail_silent();
#endif
}

static bool pll172_quiescence_matches(void)
{
    uint32_t muted_gpio = pll172_record->before_gpio_state | BIT2 | BIT10;

    return pll172_preconditions(read_c0_status()) == 0 &&
           pll172_gpio_state() == muted_gpio &&
           REG_AIC_CR ==
               (pll172_record->before_aic_cr &
                ~(AIC_CR_ERPL | AIC_CR_TDMS)) &&
           REG_AIC_I2SCR ==
               (pll172_record->before_i2scr | AIC_I2SCR_STPBK) &&
           __aic_get_transmit_resident() == 0 &&
           REG_CPM_I2SCDR ==
               (pll172_record->before_i2scdr & ~I2SCDR_I2CS) &&
           REG_AIC_I2SDIV == pll172_record->before_aic_i2sdiv &&
           pll172_i2s_pin_state() == pll172_record->before_i2s_pin_state &&
           (REG_CPM_CPCCR & ~CPCCR_CE) ==
               (pll172_record->before_cpccr & ~CPCCR_CE) &&
           REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) == 0 &&
           REG_DMAC_DTCR(DMA_AIC_TX_CHANNEL) == 0 &&
           REG_DMAC_DRSR(DMA_AIC_TX_CHANNEL) ==
               pll172_record->before_dma_drsr &&
           REG_DMAC_DMACR(0) == pll172_record->before_dma_dmacr &&
           (REG_DMAC_DMAIPR(0) & BIT0) == pll172_record->before_dma_ipr &&
           (REG_DMAC_DMACKE(0) & BIT0) == pll172_record->before_dma_cke &&
           (REG_INTC_ICMR(DMA_IRQ(DMA_AIC_TX_CHANNEL) / 32) &
            (1u << (DMA_IRQ(DMA_AIC_TX_CHANNEL) % 32))) ==
               pll172_record->before_dma_irq_mask;
}

static bool pll172_mclk_matches(void)
{
    uint32_t expected_i2scr = pll172_record->before_i2scr |
                              AIC_I2SCR_STPBK;
    bool first = REG_CPM_I2SCDR == PLL172_MCLK_I2SCDR &&
                 REG_AIC_I2SCR == expected_i2scr;

    udelay(100);
    return first && REG_CPM_I2SCDR == PLL172_MCLK_I2SCDR &&
           REG_AIC_I2SCR == expected_i2scr;
}

/* Both divider phases attest MCLK /7, stopped BCLK and the requested divider
 * twice. This is register-level evidence only: STPBK remains asserted. */
static uint32_t pll172_bclk_matches(uint32_t expected_i2sdiv)
{
    uint32_t qualification = 0;
    uint32_t expected_i2scr = pll172_record->before_i2scr |
                              AIC_I2SCR_STPBK;

    if (REG_CPM_I2SCDR == PLL172_MCLK_I2SCDR)
        qualification |= PLL172_BCLK_CDR_FIRST;
    if (REG_AIC_I2SCR == expected_i2scr)
        qualification |= PLL172_BCLK_STOP_FIRST;
    if (REG_AIC_I2SDIV == expected_i2sdiv)
        qualification |= PLL172_BCLK_DIV_FIRST;
    udelay(100);
    if (REG_CPM_I2SCDR == PLL172_MCLK_I2SCDR)
        qualification |= PLL172_BCLK_CDR_SECOND;
    if (REG_AIC_I2SCR == expected_i2scr)
        qualification |= PLL172_BCLK_STOP_SECOND;
    if (REG_AIC_I2SDIV == expected_i2sdiv)
        qualification |= PLL172_BCLK_DIV_SECOND;
    return qualification;
}

/* OSS24 is sampled twice with the accepted MCLK/BCLK stopped tuple. The
 * diagnostic never flushes the FIFO; an occupied FIFO is an immediate refusal. */
static uint32_t pll172_oss24_matches(uint32_t expected_aic_cr)
{
    uint32_t qualification = 0;
    uint32_t expected_i2scr = pll172_record->before_i2scr |
                              AIC_I2SCR_STPBK;

    if (REG_CPM_I2SCDR == PLL172_MCLK_I2SCDR)
        qualification |= PLL172_OSS24_CDR_FIRST;
    if (REG_AIC_I2SCR == expected_i2scr)
        qualification |= PLL172_OSS24_STOP_FIRST;
    if (REG_AIC_I2SDIV == PLL172_BCLK_I2SDIV)
        qualification |= PLL172_OSS24_DIV_FIRST;
    if (REG_AIC_CR == expected_aic_cr)
        qualification |= PLL172_OSS24_OSS_FIRST;
    if (!(REG_AIC_CR & AIC_CR_PACK16))
        qualification |= PLL172_OSS24_PACK16_FIRST;
    if (__aic_get_transmit_resident() == 0)
        qualification |= PLL172_OSS24_FIFO_FIRST;

    udelay(100);
    if (REG_CPM_I2SCDR == PLL172_MCLK_I2SCDR)
        qualification |= PLL172_OSS24_CDR_SECOND;
    if (REG_AIC_I2SCR == expected_i2scr)
        qualification |= PLL172_OSS24_STOP_SECOND;
    if (REG_AIC_I2SDIV == PLL172_BCLK_I2SDIV)
        qualification |= PLL172_OSS24_DIV_SECOND;
    if (REG_AIC_CR == expected_aic_cr)
        qualification |= PLL172_OSS24_OSS_SECOND;
    if (!(REG_AIC_CR & AIC_CR_PACK16))
        qualification |= PLL172_OSS24_PACK16_SECOND;
    if (__aic_get_transmit_resident() == 0)
        qualification |= PLL172_OSS24_FIFO_SECOND;
    return qualification;
}

static bool pll172_state_matches(bool check_gpio, bool bclk_stopped)
{
    uint32_t cpccr_mask = ~CPCCR_CE;
    uint32_t expected_i2scr = pll172_record->before_i2scr;

    if (bclk_stopped)
        expected_i2scr |= AIC_I2SCR_STPBK;
    return (REG_CPM_CPPCR1 & ~PLL172_READ_VOLATILE) ==
               (pll172_record->before_cppcr1 & ~PLL172_READ_VOLATILE) &&
           (REG_CPM_CPPCR1 & (CPPCR1_PLL1EN | CPPCR1_PLL1S)) ==
               (CPPCR1_PLL1EN | CPPCR1_PLL1S) &&
           (REG_CPM_CPCCR & cpccr_mask) ==
               (pll172_record->before_cpccr & cpccr_mask) &&
           REG_CPM_I2SCDR == pll172_record->before_i2scdr &&
           REG_AIC_I2SCR == expected_i2scr &&
           REG_AIC_FR == pll172_record->before_aic_fr &&
           REG_AIC_CR == pll172_record->before_aic_cr &&
           REG_AIC_I2SDIV == pll172_record->before_aic_i2sdiv &&
           REG_AIC_SR == pll172_record->before_aic_sr &&
           REG_AIC_I2SSR == pll172_record->before_aic_i2ssr &&
           REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) ==
               pll172_record->before_dma_dccsr &&
           REG_DMAC_DSAR(DMA_AIC_TX_CHANNEL) ==
               pll172_record->before_dma_dsar &&
           REG_DMAC_DTAR(DMA_AIC_TX_CHANNEL) ==
               pll172_record->before_dma_dtar &&
           REG_DMAC_DTCR(DMA_AIC_TX_CHANNEL) ==
               pll172_record->before_dma_dtcr &&
           REG_DMAC_DRSR(DMA_AIC_TX_CHANNEL) ==
               pll172_record->before_dma_drsr &&
           REG_DMAC_DCMD(DMA_AIC_TX_CHANNEL) ==
               pll172_record->before_dma_dcmd &&
           REG_DMAC_DMACR(0) == pll172_record->before_dma_dmacr &&
           (REG_DMAC_DMAIPR(0) & BIT0) == pll172_record->before_dma_ipr &&
           (REG_DMAC_DMACKE(0) & BIT0) == pll172_record->before_dma_cke &&
           (REG_INTC_ICMR(DMA_IRQ(DMA_AIC_TX_CHANNEL) / 32) &
            (1u << (DMA_IRQ(DMA_AIC_TX_CHANNEL) % 32))) ==
               pll172_record->before_dma_irq_mask &&
           pll172_i2s_pin_state() == pll172_record->before_i2s_pin_state &&
           (!check_gpio ||
            pll172_gpio_state() == pll172_record->before_gpio_state);
}

/* Capture both samples of the one new BCLK-open/closed tuple. The raw record
 * fields deliberately retain the first sample; qualification proves that the
 * second 100-us-separated sample held the same safe envelope. */
static uint32_t pll172_bclkon_sample(bool stopped, bool second,
                                     uint32_t *i2scr_out,
                                     uint32_t *aiccr_out,
                                     uint32_t *aicsr_out,
                                     uint32_t *i2ssr_out)
{
    uint32_t qualification = 0;
    uint32_t expected_i2scr = pll172_record->before_i2scr;
    uint32_t expected_gpio = pll172_record->before_gpio_state | BIT2 | BIT10;
    uint32_t i2scr = REG_AIC_I2SCR;
    uint32_t aiccr = REG_AIC_CR;
    uint32_t aicsr = REG_AIC_SR;
    uint32_t i2ssr = REG_AIC_I2SSR;
    uint32_t shift = second ? 16 : 0;

    if (stopped)
        expected_i2scr |= AIC_I2SCR_STPBK;
    if (REG_CPM_I2SCDR == PLL172_MCLK_I2SCDR)
        qualification |= PLL172_BCLKON_CDR_FIRST << shift;
    if (i2scr == expected_i2scr)
        qualification |= PLL172_BCLKON_GATE_FIRST << shift;
    if (REG_AIC_I2SDIV == PLL172_BCLK_I2SDIV)
        qualification |= PLL172_BCLKON_DIV_FIRST << shift;
    if (aiccr == PLL172_OSS24_AIC_CR &&
        !(aiccr & (AIC_CR_ERPL | AIC_CR_TDMS)))
        qualification |= PLL172_BCLKON_OSS_FIRST << shift;
    if (!(aiccr & AIC_CR_PACK16))
        qualification |= PLL172_BCLKON_PACK16_FIRST << shift;
    if (REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL) == 0 &&
        REG_DMAC_DTCR(DMA_AIC_TX_CHANNEL) == 0 &&
        REG_DMAC_DRSR(DMA_AIC_TX_CHANNEL) == pll172_record->before_dma_drsr &&
        REG_DMAC_DMACR(0) == pll172_record->before_dma_dmacr &&
        (REG_DMAC_DMAIPR(0) & BIT0) == pll172_record->before_dma_ipr &&
        (REG_DMAC_DMACKE(0) & BIT0) == pll172_record->before_dma_cke &&
        (REG_INTC_ICMR(DMA_IRQ(DMA_AIC_TX_CHANNEL) / 32) &
         (1u << (DMA_IRQ(DMA_AIC_TX_CHANNEL) % 32))) ==
            pll172_record->before_dma_irq_mask)
        qualification |= PLL172_BCLKON_DMA_FIRST << shift;
    if (__aic_get_transmit_resident() == 0)
        qualification |= PLL172_BCLKON_FIFO_FIRST << shift;
    if (pll172_gpio_state() == expected_gpio)
        qualification |= PLL172_BCLKON_MUTE_FIRST << shift;
    if (pll172_i2s_pin_state() == PLL172_I2S_PIN_STATE)
        qualification |= PLL172_BCLKON_PINMUX_FIRST << shift;
    if (!(i2ssr & (AIC_I2SSR_TBSY | AIC_I2SSR_RBSY)))
        qualification |= PLL172_BCLKON_I2SSR_FIRST << shift;

    if (i2scr_out) *i2scr_out = i2scr;
    if (aiccr_out) *aiccr_out = aiccr;
    if (aicsr_out) *aicsr_out = aicsr;
    if (i2ssr_out) *i2ssr_out = i2ssr;
    return qualification;
}

static uint32_t pll172_bclkon_matches(bool stopped)
{
    uint32_t i2scr;
    uint32_t aiccr;
    uint32_t aicsr;
    uint32_t i2ssr;
    uint32_t qualification = pll172_bclkon_sample(stopped, false, &i2scr,
                                                    &aiccr, &aicsr, &i2ssr);

    udelay(100);
    qualification |= pll172_bclkon_sample(stopped, true, NULL, NULL, NULL,
                                           NULL);
    if (stopped)
    {
        pll172_record->bclk_stop_i2scr = i2scr;
        pll172_record->bclk_stop_aic_cr = aiccr;
        pll172_record->bclk_stop_aic_sr = aicsr;
        pll172_record->bclk_stop_aic_i2ssr = i2ssr;
    }
    else
    {
        pll172_record->bclk_on_i2scr = i2scr;
        pll172_record->bclk_on_aic_cr = aiccr;
        pll172_record->bclk_on_aic_sr = aicsr;
        pll172_record->bclk_on_aic_i2ssr = i2ssr;
    }
    return qualification;
}

static void pll172_capture_after(void)
{
    pll172_record->end_tick = current_tick;
    pll172_record->after_usb_reset_generation =
        fiiox5_usb_reset_generation();
    pll172_record->after_cpccr = REG_CPM_CPCCR;
    pll172_record->after_cppcr1 = REG_CPM_CPPCR1;
    pll172_record->after_i2scdr = REG_CPM_I2SCDR;
    pll172_record->after_i2scr = REG_AIC_I2SCR;
    pll172_record->after_aic_fr = REG_AIC_FR;
    pll172_record->after_aic_cr = REG_AIC_CR;
    pll172_record->after_aic_i2sdiv = REG_AIC_I2SDIV;
    pll172_record->after_aic_sr = REG_AIC_SR;
    pll172_record->after_aic_i2ssr = REG_AIC_I2SSR;
    pll172_record->after_dma_dccsr =
        REG_DMAC_DCCSR(DMA_AIC_TX_CHANNEL);
    pll172_record->after_dma_dsar = REG_DMAC_DSAR(DMA_AIC_TX_CHANNEL);
    pll172_record->after_dma_dtar = REG_DMAC_DTAR(DMA_AIC_TX_CHANNEL);
    pll172_record->after_dma_dtcr = REG_DMAC_DTCR(DMA_AIC_TX_CHANNEL);
    pll172_record->after_dma_drsr = REG_DMAC_DRSR(DMA_AIC_TX_CHANNEL);
    pll172_record->after_dma_dcmd = REG_DMAC_DCMD(DMA_AIC_TX_CHANNEL);
    pll172_record->after_dma_dmacr = REG_DMAC_DMACR(0);
    pll172_record->after_dma_ipr = REG_DMAC_DMAIPR(0) & BIT0;
    pll172_record->after_dma_cke = REG_DMAC_DMACKE(0) & BIT0;
    pll172_record->after_dma_irq_mask =
        REG_INTC_ICMR(DMA_IRQ(DMA_AIC_TX_CHANNEL) / 32) &
        (1u << (DMA_IRQ(DMA_AIC_TX_CHANNEL) % 32));
    pll172_record->after_gpio_state = pll172_gpio_state();
    pll172_record->after_i2s_pin_state = pll172_i2s_pin_state();
}

static void pll172_probe_run(void)
{
    uint32_t old_programming;
    uint32_t polls;
    uint32_t saw_low;
    uint32_t stable;
    bool target_locked;
    bool rollback_locked;
    bool mclk_attempted = false;
    bool mclk_qualified = false;
    bool bclk_target_qualified = false;
    bool bclk_restore_qualified = false;
    bool oss24_target_qualified = false;
    bool oss24_restore_qualified = false;
    bool bclk_on_qualified = false;
    bool bclk_stop_qualified = false;
    int irq_flags;

    pll172_state = PLL172_RUNNING;
    pll172_record->state = pll172_state;
    pll172_record->error = pll172_preconditions(read_c0_status()) |
                            pll172_oss24_baseline_preconditions();
    if (pll172_record->error != 0)
    {
        pll172_state = PLL172_REFUSED;
        pll172_record->state = pll172_state;
        pll172_set_phase(PLL172_PHASE_TERMINAL);
        return;
    }

    pll172_capture();
    old_programming = pll172_record->before_cppcr1 & ~PLL172_WRITE_SANITIZE;

    /* Close the capture/reset race. The IRQ-driven reset generation and every
     * mutable prerequisite are checked with interrupts masked, and the first
     * safety write occurs before IRQ restore. A reset observed during capture
     * therefore terminates with zero diagnostic MMIO writes. */
    irq_flags = disable_irq_save();
    pll172_record->error = pll172_preconditions((uint32_t)irq_flags) |
                            pll172_oss24_baseline_preconditions();
    if (pll172_record->error != 0)
    {
        restore_irq(irq_flags);
        pll172_state = PLL172_REFUSED;
        pll172_record->state = pll172_state;
        pll172_capture_after();
        pll172_set_phase(PLL172_PHASE_TERMINAL);
        return;
    }

    /* Quiesce every consumer before the inherited divider/OSS staging and
     * v140 BCLK-gate pair. PLL1 has no live audio consumer, and STPBK remains
     * asserted until the explicitly reviewed BCLK-on edge. */
#ifndef FIIO_X5_PLL172_RECORD_ONLY
    pll172_mutation_started = true;
#endif
    REG_GPIO_PXDATS(0) = PLL172_LINE_MUTE_BIT;
    REG_GPIO_PXDATS(1) = PLL172_HP_MUTE_BIT;
    restore_irq(irq_flags);
    REG_AIC_CR &= ~(AIC_CR_ERPL | AIC_CR_TDMS);
    REG_AIC_I2SCR |= AIC_I2SCR_STPBK;
    REG_CPM_I2SCDR &= ~I2SCDR_I2CS;
    /* Apply consumer detachment before changing PLL1 itself. */
    __cpm_enable_pll_change();
    udelay(100);
    if (!pll172_quiescence_matches())
    {
        pll172_record->error |= PLL172_ERR_QUIESCE;
        pll172_state = PLL172_REFUSED;
        pll172_record->state = pll172_state;
        pll172_fail_silent();
        pll172_capture_after();
        pll172_set_phase(PLL172_PHASE_TERMINAL);
        return;
    }
    /* Close the final quiescence-to-target race. A reset ISR that ran during
     * the multi-register readback changes generation; the decision, target
     * write and its CE application are then one IRQ-masked software edge. */
    irq_flags = disable_irq_save();
    if (fiiox5_usb_reset_generation() !=
            pll172_record->usb_reset_generation ||
        !fiiox5_usb_pll172_probe_ready())
    {
        pll172_record->error |= PLL172_ERR_RESET;
        pll172_state = PLL172_LIFECYCLE_FAILED;
        pll172_record->state = pll172_state;
        pll172_fail_silent();
        pll172_capture_after();
        pll172_set_phase(PLL172_PHASE_TERMINAL);
        restore_irq(irq_flags);
        return;
    }
    pll172_set_phase(PLL172_PHASE_QUIESCED);
    pll172_set_phase(PLL172_PHASE_BEFORE_TARGET);
    REG_CPM_CPPCR1 = PLL172_TARGET_CPPCR1;
    pll172_record->target_cppcr1 = REG_CPM_CPPCR1;
    pll172_set_phase(PLL172_PHASE_AFTER_TARGET);
    __cpm_enable_pll_change();
    restore_irq(irq_flags);
    target_locked = pll172_wait_lock(PLL172_TARGET_CPPCR1, &polls,
                                     &saw_low, &stable);
    pll172_record->target_polls = polls;
    pll172_record->target_qualification =
        (saw_low ? PLL172_QUAL_SAW_LOW : 0) |
        (stable ? PLL172_QUAL_STABLE : 0);
    pll172_set_phase(target_locked ? PLL172_PHASE_TARGET_LOCKED :
                                     PLL172_PHASE_TARGET_TIMEOUT);

    /* Only after a fresh target low-to-high lock, select MCLK /7 with STPBK
     * set. The divider mutation is forbidden until this known v137 stage has
     * two stable register readbacks. */
    if (target_locked &&
        (pll172_record->target_qualification & PLL172_QUAL_SAW_LOW))
    {
        irq_flags = disable_irq_save();
        if (fiiox5_usb_reset_generation() !=
                pll172_record->usb_reset_generation ||
            !fiiox5_usb_pll172_probe_ready())
        {
            restore_irq(irq_flags);
            pll172_record->error |= PLL172_ERR_RESET;
            pll172_state = PLL172_LIFECYCLE_FAILED;
            pll172_record->state = pll172_state;
            pll172_fail_silent();
        }
        else
        {
            pll172_set_phase(PLL172_PHASE_BEFORE_MCLK);
            mclk_attempted = true;
            REG_CPM_I2SCDR = PLL172_MCLK_I2SCDR;
            __cpm_enable_pll_change();
            pll172_set_phase(PLL172_PHASE_AFTER_MCLK);
            restore_irq(irq_flags);
            mclk_qualified = pll172_mclk_matches();
            if (!mclk_qualified)
            {
                pll172_record->error |= PLL172_ERR_MCLK;
                pll172_set_phase(PLL172_PHASE_MCLK_FAILED);
            }
            else
            {
                pll172_set_phase(PLL172_PHASE_MCLK_QUALIFIED);

                /* Inherited v138 divider staging. The AIC divider applies
                 * directly; STPBK remains asserted and no CPM CE is needed.
                 * v140's distinct reviewed mutation is the later STPBK pair. */
                irq_flags = disable_irq_save();
                if (fiiox5_usb_reset_generation() !=
                        pll172_record->usb_reset_generation ||
                    !fiiox5_usb_pll172_probe_ready())
                {
                    restore_irq(irq_flags);
                    pll172_record->error |= PLL172_ERR_RESET;
                    pll172_state = PLL172_LIFECYCLE_FAILED;
                    pll172_record->state = pll172_state;
                    pll172_fail_silent();
                }
                else
                {
                    uint32_t qualification;

                    pll172_set_phase(PLL172_PHASE_BEFORE_BCLK_DIV);
                    REG_AIC_I2SDIV = PLL172_BCLK_I2SDIV;
                    pll172_record->bclk_target_i2sdiv = REG_AIC_I2SDIV;
                    pll172_set_phase(PLL172_PHASE_AFTER_BCLK_DIV);
                    restore_irq(irq_flags);
                    qualification = pll172_bclk_matches(PLL172_BCLK_I2SDIV);
                    pll172_record->bclk_qualification = qualification;
                    bclk_target_qualified =
                        qualification == PLL172_BCLK_STAGE_MASK;
                    pll172_set_phase(bclk_target_qualified ?
                                     PLL172_PHASE_BCLK_DIV_QUALIFIED :
                                     PLL172_PHASE_BCLK_DIV_FAILED);
                    if (!bclk_target_qualified)
                    {
                        pll172_record->error |= PLL172_ERR_BCLK;
                    }
                    else
                    {
                        /* Restage v139's OSS16 -> OSS24 field transition.
                         * PACK16 is already clear and is never written; BCLK
                         * stays stopped at /2 and the FIFO must remain empty. */
                        irq_flags = disable_irq_save();
                        if (fiiox5_usb_reset_generation() !=
                                pll172_record->usb_reset_generation ||
                            !fiiox5_usb_pll172_probe_ready())
                        {
                            restore_irq(irq_flags);
                            pll172_record->error |= PLL172_ERR_RESET;
                            pll172_state = PLL172_LIFECYCLE_FAILED;
                            pll172_record->state = pll172_state;
                            pll172_fail_silent();
                        }
                        else
                        {
                            uint32_t oss_qualification;

                            pll172_set_phase(PLL172_PHASE_BEFORE_OSS24);
                            REG_AIC_CR = (REG_AIC_CR & ~AIC_CR_OSS_MASK) |
                                         AIC_CR_OSS(24);
                            pll172_record->oss24_target_aic_cr = REG_AIC_CR;
                            pll172_set_phase(PLL172_PHASE_AFTER_OSS24);
                            restore_irq(irq_flags);
                            oss_qualification =
                                pll172_oss24_matches(PLL172_OSS24_AIC_CR);
                            pll172_record->oss24_qualification =
                                oss_qualification;
                            oss24_target_qualified = oss_qualification ==
                                PLL172_OSS24_STAGE_MASK;
                            pll172_set_phase(oss24_target_qualified ?
                                PLL172_PHASE_OSS24_QUALIFIED :
                                PLL172_PHASE_OSS24_FAILED);
                            if (!oss24_target_qualified)
                            {
                                pll172_record->error |= PLL172_ERR_OSS24;
                            }
                            else
                            {
                                uint32_t bclkon_qualification;

                                /* v140's sole new experimental pair: open
                                 * BCLK under the already-qualified OSS24 tuple,
                                 * then stop it again before any restore. TDMS,
                                 * replay, DMA and FIFO traffic remain off. */
                                irq_flags = disable_irq_save();
                                if (fiiox5_usb_reset_generation() !=
                                        pll172_record->usb_reset_generation ||
                                    !fiiox5_usb_pll172_probe_ready())
                                {
                                    restore_irq(irq_flags);
                                    pll172_record->error |= PLL172_ERR_RESET;
                                    pll172_state = PLL172_LIFECYCLE_FAILED;
                                    pll172_record->state = pll172_state;
                                    pll172_fail_silent();
                                }
                                else
                                {
                                    pll172_set_phase(PLL172_PHASE_BEFORE_BCLK_ON);
                                    REG_AIC_I2SCR &= ~AIC_I2SCR_STPBK;
                                    pll172_set_phase(PLL172_PHASE_AFTER_BCLK_ON);
                                    restore_irq(irq_flags);
                                    bclkon_qualification =
                                        pll172_bclkon_matches(false);
                                    pll172_record->bclk_on_qualification =
                                        bclkon_qualification;
                                    bclk_on_qualified = bclkon_qualification ==
                                        PLL172_BCLKON_STAGE_MASK;
                                    pll172_set_phase(bclk_on_qualified ?
                                        PLL172_PHASE_BCLK_ON_QUALIFIED :
                                        PLL172_PHASE_BCLK_ON_FAILED);
                                    if (!bclk_on_qualified)
                                    {
                                        pll172_record->error |=
                                            PLL172_ERR_BCLK_ON;
                                        pll172_fail_silent();
                                    }
                                }

                                if (bclk_on_qualified)
                                {
                                    irq_flags = disable_irq_save();
                                    if (fiiox5_usb_reset_generation() !=
                                            pll172_record->usb_reset_generation ||
                                        !fiiox5_usb_pll172_probe_ready())
                                    {
                                        restore_irq(irq_flags);
                                        pll172_record->error |= PLL172_ERR_RESET;
                                        pll172_state = PLL172_LIFECYCLE_FAILED;
                                        pll172_record->state = pll172_state;
                                        pll172_fail_silent();
                                    }
                                    else
                                    {
                                        pll172_set_phase(
                                            PLL172_PHASE_BEFORE_BCLK_STOP);
                                        REG_AIC_I2SCR |= AIC_I2SCR_STPBK;
                                        pll172_set_phase(
                                            PLL172_PHASE_AFTER_BCLK_STOP);
                                        restore_irq(irq_flags);
                                        bclkon_qualification =
                                            pll172_bclkon_matches(true);
                                        pll172_record->bclk_stop_qualification =
                                            bclkon_qualification;
                                        bclk_stop_qualified =
                                            bclkon_qualification ==
                                            PLL172_BCLKON_STAGE_MASK;
                                        pll172_set_phase(bclk_stop_qualified ?
                                            PLL172_PHASE_BCLK_STOP_QUALIFIED :
                                            PLL172_PHASE_BCLK_STOP_FAILED);
                                        if (!bclk_stop_qualified)
                                        {
                                            pll172_record->error |=
                                                PLL172_ERR_BCLK_ON;
                                            pll172_fail_silent();
                                        }
                                    }
                                }

                                if (bclk_on_qualified && bclk_stop_qualified)
                                {
                                    /* Restore only OSS while TDMS/replay remain
                                     * cleared. Raw AIC_CR restoration would reopen
                                     * TDMS before the stopped-core ordering. */
                                irq_flags = disable_irq_save();
                                if (fiiox5_usb_reset_generation() !=
                                        pll172_record->usb_reset_generation ||
                                    !fiiox5_usb_pll172_probe_ready())
                                {
                                    restore_irq(irq_flags);
                                    pll172_record->error |= PLL172_ERR_RESET;
                                    pll172_state = PLL172_LIFECYCLE_FAILED;
                                    pll172_record->state = pll172_state;
                                    pll172_fail_silent();
                                }
                                else
                                {
                                    pll172_set_phase(
                                        PLL172_PHASE_BEFORE_OSS24_RESTORE);
                                    REG_AIC_CR =
                                        (REG_AIC_CR & ~AIC_CR_OSS_MASK) |
                                        (pll172_record->before_aic_cr &
                                         AIC_CR_OSS_MASK);
                                    pll172_record->oss24_restore_aic_cr =
                                        REG_AIC_CR;
                                    pll172_set_phase(
                                        PLL172_PHASE_AFTER_OSS24_RESTORE);
                                    restore_irq(irq_flags);
                                    oss_qualification = pll172_oss24_matches(
                                        PLL172_QUIESCED_AIC_CR);
                                    pll172_record->oss24_qualification |=
                                        oss_qualification <<
                                        PLL172_OSS24_RESTORE_SHIFT;
                                    oss24_restore_qualified =
                                        oss_qualification ==
                                        PLL172_OSS24_STAGE_MASK;
                                    pll172_set_phase(oss24_restore_qualified ?
                                        PLL172_PHASE_OSS24_RESTORE_QUALIFIED :
                                        PLL172_PHASE_OSS24_RESTORE_FAILED);
                                    if (!oss24_restore_qualified)
                                    {
                                        pll172_record->error |=
                                            PLL172_ERR_OSS24;
                                    }
                                    else
                                    {
                                        /* Restore /4 only after the OSS16
                                         * quiescent readback has passed. */
                                        irq_flags = disable_irq_save();
                                        if (fiiox5_usb_reset_generation() !=
                                                pll172_record->usb_reset_generation ||
                                            !fiiox5_usb_pll172_probe_ready())
                                        {
                                            restore_irq(irq_flags);
                                            pll172_record->error |=
                                                PLL172_ERR_RESET;
                                            pll172_state =
                                                PLL172_LIFECYCLE_FAILED;
                                            pll172_record->state = pll172_state;
                                            pll172_fail_silent();
                                        }
                                        else
                                        {
                                            pll172_set_phase(
                                                PLL172_PHASE_BEFORE_BCLK_RESTORE);
                                            REG_AIC_I2SDIV =
                                                pll172_record->before_aic_i2sdiv;
                                            pll172_record->bclk_restore_i2sdiv =
                                                REG_AIC_I2SDIV;
                                            pll172_set_phase(
                                                PLL172_PHASE_AFTER_BCLK_RESTORE);
                                            restore_irq(irq_flags);
                                            qualification = pll172_bclk_matches(
                                                pll172_record->before_aic_i2sdiv);
                                            pll172_record->bclk_qualification |=
                                                qualification <<
                                                PLL172_BCLK_RESTORE_SHIFT;
                                            bclk_restore_qualified =
                                                qualification ==
                                                PLL172_BCLK_STAGE_MASK;
                                            pll172_set_phase(
                                                bclk_restore_qualified ?
                                                PLL172_PHASE_BCLK_RESTORE_QUALIFIED :
                                                PLL172_PHASE_BCLK_RESTORE_FAILED);
                                            if (!bclk_restore_qualified)
                                                pll172_record->error |=
                                                    PLL172_ERR_BCLK;
                                        }
                                    }
                                }
                            }
                            }
                        }
                    }
                }
            }
        }
    }

    /* Detach the temporary MCLK consumer before rollback regardless of a
     * divider non-PASS. A failed target divider is deliberately not retried;
     * it remains fail-silent with STPBK asserted until protected recovery. */
    if (mclk_attempted)
    {
        pll172_set_phase(PLL172_PHASE_BEFORE_MCLK_DETACH);
        REG_CPM_I2SCDR &= ~I2SCDR_I2CS;
        __cpm_enable_pll_change();
        udelay(100);
        if (REG_CPM_I2SCDR !=
            (PLL172_MCLK_I2SCDR & ~I2SCDR_I2CS))
        {
            pll172_record->error |= PLL172_ERR_MCLK;
            mclk_qualified = false;
        }
        pll172_set_phase(PLL172_PHASE_AFTER_MCLK_DETACH);
    }

    pll172_set_phase(PLL172_PHASE_BEFORE_ROLLBACK);
    REG_CPM_CPPCR1 = old_programming;
    pll172_record->rollback_cppcr1 = REG_CPM_CPPCR1;
    pll172_set_phase(PLL172_PHASE_AFTER_ROLLBACK);
    __cpm_enable_pll_change();
    rollback_locked = pll172_wait_lock(old_programming, &polls,
                                       &saw_low, &stable);
    pll172_record->rollback_polls = polls;
    pll172_record->rollback_qualification =
        (saw_low ? PLL172_QUAL_SAW_LOW : 0) |
        (stable ? PLL172_QUAL_STABLE : 0);
    pll172_set_phase(rollback_locked ? PLL172_PHASE_ROLLBACK_LOCKED :
                                       PLL172_PHASE_ROLLBACK_TIMEOUT);

    if (!rollback_locked)
    {
        pll172_record->error |= PLL172_ERR_ROLLBACK;
        pll172_state = PLL172_ROLLBACK_TIMEOUT;
        pll172_record->state = pll172_state;
        pll172_fail_silent();
    }
    else
    {
        /* A reset observed during target/rollback must never cross the restore
         * or unmute edge. Keep the generation check and complete restoration
         * in one IRQ-masked software generation. */
        irq_flags = disable_irq_save();
        if (fiiox5_usb_reset_generation() !=
                pll172_record->usb_reset_generation ||
            !fiiox5_usb_pll172_probe_ready())
        {
            restore_irq(irq_flags);
            pll172_record->error |= PLL172_ERR_RESET;
            pll172_state = PLL172_LIFECYCLE_FAILED;
            pll172_fail_silent();
        }
        else
        {
            /* Restore the core while BCLK and both analog mute latches stay
             * asserted. A failed target/rollback/MCLK/divider qualification
             * may never reach the baseline STPBK or GPIO restoration edge. */
            pll172_restore_core_stopped();
            udelay(100);
            if (!pll172_state_matches(false, true))
            {
                pll172_record->error |= PLL172_ERR_RESTORE;
                pll172_state = PLL172_REFUSED;
            }
            else if (!target_locked ||
                     !(pll172_record->target_qualification &
                       PLL172_QUAL_SAW_LOW) ||
                     !(pll172_record->rollback_qualification &
                       PLL172_QUAL_SAW_LOW) ||
                     !mclk_attempted || !mclk_qualified ||
                     !bclk_target_qualified || !bclk_restore_qualified ||
                     pll172_record->bclk_qualification !=
                     PLL172_BCLK_QUALIFIED ||
                     !oss24_target_qualified || !oss24_restore_qualified ||
                     pll172_record->oss24_qualification !=
                     PLL172_OSS24_QUALIFIED ||
                     !bclk_on_qualified || !bclk_stop_qualified ||
                     pll172_record->bclk_on_qualification !=
                     PLL172_BCLKON_STAGE_MASK ||
                     pll172_record->bclk_stop_qualification !=
                     PLL172_BCLKON_STAGE_MASK)
            {
                /* The final state selection below records the specific
                 * non-PASS result; leave BCLK/latches fail-silent here. */
            }
            else if (!pll172_restore_bclk_baseline())
            {
                pll172_record->error |= PLL172_ERR_RESTORE;
                pll172_state = PLL172_REFUSED;
            }
            else
            {
                udelay(100);
                if (!pll172_state_matches(false, false))
                {
                    pll172_record->error |= PLL172_ERR_RESTORE;
                    pll172_state = PLL172_REFUSED;
                }
                else
                {
                    pll172_restore_gpio();
                    pll172_set_phase(PLL172_PHASE_RESTORED);
                    if (!pll172_state_matches(true, false))
                    {
                        pll172_record->error |= PLL172_ERR_RESTORE;
                        pll172_state = PLL172_REFUSED;
                    }
                }
            }
            restore_irq(irq_flags);

            if (pll172_state == PLL172_REFUSED)
            {
                /* Any mismatch is terminal and re-establishes the full
                 * quiescent envelope rather than only analog mute. */
                pll172_fail_silent();
            }
            else if (!target_locked)
            {
                pll172_record->error |= PLL172_ERR_TARGET;
                pll172_state = PLL172_TARGET_TIMEOUT;
                /* A timeout may have restored inherited TDMS; non-PASS must
                 * still end in the full external-clock, BCLK-stopped envelope. */
                pll172_fail_silent();
            }
            else if (!(pll172_record->target_qualification &
                       PLL172_QUAL_SAW_LOW) ||
                     !(pll172_record->rollback_qualification &
                       PLL172_QUAL_SAW_LOW))
            {
                pll172_state = PLL172_PASS_AMBIGUOUS;
                /* Fresh-lock ambiguity is not permission to resume any AIC
                 * consumer, even when ordinary baseline registers compare. */
                pll172_fail_silent();
            }
            else if (!mclk_attempted || !mclk_qualified)
            {
                pll172_record->error |= PLL172_ERR_MCLK;
                pll172_state = PLL172_REFUSED;
                pll172_fail_silent();
            }
            else if (!bclk_target_qualified || !bclk_restore_qualified ||
                     pll172_record->bclk_qualification !=
                     PLL172_BCLK_QUALIFIED)
            {
                pll172_record->error |= PLL172_ERR_BCLK;
                pll172_state = PLL172_REFUSED;
                pll172_fail_silent();
            }
            else if (!oss24_target_qualified || !oss24_restore_qualified ||
                     pll172_record->oss24_qualification !=
                     PLL172_OSS24_QUALIFIED)
            {
                pll172_record->error |= PLL172_ERR_OSS24;
                pll172_state = PLL172_REFUSED;
                pll172_fail_silent();
            }
            else if (!bclk_on_qualified || !bclk_stop_qualified ||
                     pll172_record->bclk_on_qualification !=
                     PLL172_BCLKON_STAGE_MASK ||
                     pll172_record->bclk_stop_qualification !=
                     PLL172_BCLKON_STAGE_MASK)
            {
                pll172_record->error |= PLL172_ERR_BCLK_ON;
                pll172_state = PLL172_REFUSED;
                pll172_fail_silent();
            }
            else
            {
                pll172_state = PLL172_PASS;
            }
        }
        pll172_record->state = pll172_state;
    }

    /* Publish the complete after snapshot and terminal checksum atomically
     * against the IRQ-driven reset generation. A reset serviced later is also
     * carried in every status response and invalidates host acceptance. */
    irq_flags = disable_irq_save();
    pll172_capture_after();
    if (pll172_record->after_usb_reset_generation !=
        pll172_record->usb_reset_generation)
    {
        pll172_record->error |= PLL172_ERR_RESET;
        pll172_state = PLL172_LIFECYCLE_FAILED;
        pll172_record->state = pll172_state;
        pll172_fail_silent();
        pll172_capture_after();
    }
    pll172_set_phase(PLL172_PHASE_TERMINAL);
    restore_irq(irq_flags);
}

static void pll172_worker(void)
{
    while (true)
    {
        semaphore_wait(&pll172_wakeup, TIMEOUT_BLOCK);
        sleep(PLL172_WORKER_DELAY);
        pll172_probe_run();
    }
}

static bool pll172_ensure_worker(void) __attribute__((unused));
static bool pll172_ensure_worker(void)
{
    if (pll172_worker_ready)
        return true;

    semaphore_init(&pll172_wakeup, 1, 0);
    if (create_thread(pll172_worker, pll172_stack, sizeof(pll172_stack), 0,
                      "bclkon241 diag" IF_PRIO(, PRIORITY_BACKGROUND)
                      IF_COP(, CPU)) == 0)
        return false;
    pll172_worker_ready = true;
    return true;
}

#ifdef FIIO_X5_PLL172_RECORD_ONLY
bool fiiox5_pll172_diag_record_selftest(void)
{
    int flags = disable_irq_save();

    if (pll172_state != PLL172_IDLE)
    {
        restore_irq(flags);
        return false;
    }
    pll172_state = PLL172_REFUSED;
    restore_irq(flags);

    pll172_reset_record();
    pll172_record->usb_reset_generation = fiiox5_usb_reset_generation();
    pll172_record->after_usb_reset_generation =
        pll172_record->usb_reset_generation;
    pll172_record->state = pll172_state;
    pll172_record->error = PLL172_ERR_STATE;
    pll172_record->token = 0x1310c0deu;
    pll172_set_phase(PLL172_PHASE_TERMINAL);
    return true;
}
#endif

bool fiiox5_pll172_diag_arm(unsigned long *token, unsigned long *error)
{
#ifndef FIIO_X5_PLL172_RECORD_ONLY
    int flags;
#endif

    *token = 0;
#ifdef FIIO_X5_PLL172_RECORD_ONLY
    *error = PLL172_ERR_STATE;
    return false;
#else
    *error = 0;
    flags = disable_irq_save();
    if (pll172_state != PLL172_IDLE)
    {
        *error = PLL172_ERR_STATE;
        restore_irq(flags);
        return false;
    }
    restore_irq(flags);

    if (!pll172_ensure_worker())
    {
        *error = PLL172_ERR_STATE;
        return false;
    }

    /* Publish the reservation before checking mutable audio state. PCM clock
     * and DMA entry points reject new work from this point until reboot. */
    flags = disable_irq_save();
    if (pll172_state != PLL172_IDLE)
    {
        *error = PLL172_ERR_STATE;
        restore_irq(flags);
        return false;
    }
    pll172_state = PLL172_ARMED;
    restore_irq(flags);

    pll172_reset_record();
    pll172_record->usb_reset_generation = fiiox5_usb_reset_generation();
    pll172_record->error = pll172_preconditions(read_c0_status()) |
                            pll172_oss24_baseline_preconditions();
    if (pll172_record->error != 0)
    {
        pll172_state = PLL172_REFUSED;
        pll172_record->state = pll172_state;
        *error = pll172_record->error;
        pll172_set_phase(PLL172_PHASE_TERMINAL);
        return false;
    }

    pll172_record->token = (uint32_t)current_tick ^ 0x1740a55au ^
                           pll172_record->sequence;
    pll172_record->state = pll172_state;
    *token = pll172_record->token;
    pll172_commit();
    return true;
#endif
}

bool fiiox5_pll172_diag_go(unsigned long token, unsigned long *error)
{
#ifdef FIIO_X5_PLL172_RECORD_ONLY
    (void)token;
    *error = PLL172_ERR_STATE;
    return false;
#else
    int flags = disable_irq_save();

    *error = 0;
    if (pll172_state != PLL172_ARMED)
        *error |= PLL172_ERR_STATE;
    if ((uint32_t)token != pll172_record->token)
        *error |= PLL172_ERR_TOKEN;
    if (*error != 0)
    {
        restore_irq(flags);
        return false;
    }
    pll172_state = PLL172_QUEUED;
    pll172_record->state = pll172_state;
    pll172_commit();
    restore_irq(flags);
    semaphore_release(&pll172_wakeup);
    return true;
#endif
}

bool fiiox5_pll172_diag_active(void)
{
    return pll172_state == PLL172_QUEUED || pll172_state == PLL172_RUNNING ||
           (pll172_state >= PLL172_PASS &&
            pll172_record->phase != PLL172_PHASE_TERMINAL);
}

bool fiiox5_pll172_diag_reserved(void)
{
    return pll172_state != PLL172_IDLE;
}

static bool pll172_terminal(void)
{
    return pll172_state >= PLL172_PASS &&
           pll172_record->phase == PLL172_PHASE_TERMINAL &&
           pll172_record->phase_inv == ~((uint32_t)PLL172_PHASE_TERMINAL) &&
           pll172_record->checksum == pll172_checksum();
}

bool fiiox5_pll172_diag_record(unsigned int offset, uint32_t *words,
                                unsigned int count)
{
    const volatile uint32_t *record =
        (const volatile uint32_t *)pll172_record;
    unsigned int total = sizeof(struct pll172_record) / sizeof(uint32_t);

    if (!pll172_terminal() || offset > total || count > total - offset ||
        pll172_record->magic != PLL172_RECORD_MAGIC ||
        pll172_record->version != PLL172_RECORD_VERSION ||
        pll172_record->phase_inv != ~pll172_record->phase ||
        pll172_record->checksum != pll172_checksum())
        return false;

    for (unsigned int i = 0; i < count; ++i)
        words[i] = record[offset + i];
    return true;
}

void fiiox5_pll172_diag_status(char *buffer, size_t size)
{
    if (!pll172_terminal())
    {
        snprintf(buffer, size,
                 "BCLKON241 BUSY state=%lu phase=%lu seq=%lu\r\n",
                 (unsigned long)pll172_state,
                 (unsigned long)pll172_record->phase,
                 (unsigned long)pll172_record->sequence);
        return;
    }

    bool valid = pll172_record->magic == PLL172_RECORD_MAGIC &&
                 pll172_record->version == PLL172_RECORD_VERSION &&
                 pll172_record->phase_inv == ~pll172_record->phase &&
                 pll172_record->checksum == pll172_checksum();
    snprintf(buffer, size,
             "BCLKON241 TERMINAL valid=%lu magic=%08lx version=%lu seq=%lu "
             "state=%lu phase=%lu inv=%08lx err=%08lx sum=%08lx words=%lu "
             "livegen=%lu\r\n",
             (unsigned long)valid, (unsigned long)pll172_record->magic,
             (unsigned long)pll172_record->version,
             (unsigned long)pll172_record->sequence,
             (unsigned long)pll172_record->state,
             (unsigned long)pll172_record->phase,
             (unsigned long)pll172_record->phase_inv,
             (unsigned long)pll172_record->error,
             (unsigned long)pll172_record->checksum,
             (unsigned long)(sizeof(struct pll172_record) / sizeof(uint32_t)),
             (unsigned long)fiiox5_usb_reset_generation());
}

#endif /* FIIO_X5_PLL172_DIAGNOSTIC */
