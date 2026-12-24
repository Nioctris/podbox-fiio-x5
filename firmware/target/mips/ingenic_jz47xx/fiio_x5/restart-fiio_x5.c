/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Starts factory.x5 of the first-generation FiiO X5 from the running player.
 * After a reset the boot loader looks at the Shortcuts button and starts the
 * stock firmware when it is not held; this way needs neither the button nor a
 * reset. The internal memory is not touched.
 *
 * A reset also stops the hardware, and here that has to be done by hand: what
 * still writes to the RAM or reads it (DMA, the LCD controller) would do so in
 * the middle of the new program.
 ****************************************************************************/

#include "config.h"
#include "backlight-target.h"
#include "cpu.h"
#include "kernel.h"
#include "mips.h"
#include "string.h"
#include "system.h"
#include "usb.h"
#include "usb_drv.h"
#include "power-fiio_x5.h"
#include "restart-fiio_x5.h"

static bool armed;

/* Runs from FIIOX5_RESTART_CODE, as the copy goes over this program: branches
 * only, no jumps to an address of the linker, and no stack.
 * a0 from, a1 to, a2 end of from, a3 stack */
extern const char fiiox5_restart_copy[], fiiox5_restart_copy_end[];
asm(
    "   .text                       \n"
    "   .align  2                   \n"
    "   .set    push                \n"
    "   .set    mips32              \n"
    "   .set    noreorder           \n"
    "   .set    noat                \n"
    "fiiox5_restart_copy:           \n"
    "1: lw      $8, 0($4)           \n"
    "   addiu   $4, $4, 4           \n"
    "   sw      $8, 0($5)           \n"
    "   bne     $4, $6, 1b          \n"
    "   addiu   $5, $5, 4           \n"
    "   lui     $8, 0x8000          \n"
    "   ori     $9, $8, 0x4000      \n"
    "2: cache   1, 0($8)            \n" /* D: write back, invalidate */
    "   addiu   $8, $8, 32          \n"
    "   bne     $8, $9, 2b          \n"
    "   nop                         \n"
    "   sync                        \n"
    "   mtc0    $0, $28             \n"
    "   mtc0    $0, $29             \n"
    "   lui     $8, 0x8000          \n"
    "3: cache   8, 0($8)            \n" /* I: invalidate */
    "   addiu   $8, $8, 32          \n"
    "   bne     $8, $9, 3b          \n"
    "   nop                         \n"
    "   mfc0    $8, $16, 7          \n" /* the branch target buffer */
    "   ssnop                       \n"
    "   ori     $8, $8, 2           \n"
    "   mtc0    $8, $16, 7          \n"
    "   ssnop                       \n"
    "   move    $29, $7             \n"
    "   lui     $8, 0x8000          \n"
    "   ori     $8, $8, 0x1000      \n" /* FIIOX5_FACTORY_ADDRESS */
    "   jr      $8                  \n"
    "   move    $31, $0             \n"
    "fiiox5_restart_copy_end:       \n"
    "   .set    pop                 \n"
);

void fiiox5_restart_arm(bool on)
{
    armed = on;
}

bool fiiox5_restart_armed(void)
{
    return armed;
}

/* Interrupts are off */
static void stop_dma_and_interrupts(void)
{
    __cpm_start_dmac();
    __cpm_start_mdma();
    for (int i = 0; i < NUM_DMA; i++)
        REG_DMAC_DCCSR(i) = 0;
    for (int i = 0; i < NUM_MDMA; i++)
        REG_MDMAC_DCCSR(i) = 0;

    REG_TCU_TECR = TECR_OST;
    REG_TCU_TMSR = TMCR_OSTMASK;
    REG_TCU_TFCR = TFCR_OSTFLAG;

    for (int i = 0; i < IRQ_INTC_MAX; i++)
        __intc_mask_irq(i);
    /* The flags stay: PXFLGC is also PXDATS and would raise the outputs, the
     * 5V of the socket among them */
    for (int port = 0; port < 6; port++)
        REG_GPIO_PXIMS(port) = 0xffffffff;
}

void fiiox5_restart(void)
{
    void (*copy)(const void *, void *, const void *, uint32_t) =
        (void *)FIIOX5_RESTART_CODE;

    /* What needs the other threads first. A device on the socket loses its
     * 5V, a computer sees the player go. */
    if (usb_host_probe_active())
        usb_drv_host_stop();
    else
        usb_drv_exit();
    fiiox5_lcd_quiet();
    fiiox5_power_hold();
    fiiox5_sd_hold();
    /* The cards lose their supply below: they may still be busy with what was
     * written last */
    sleep(HZ/2);

    disable_irq();
    backlight_hw_off();
    fiiox5_power_restore();
    stop_dma_and_interrupts();
    fiiox5_sd_quiet();

    memcpy((void *)FIIOX5_RESTART_CODE, fiiox5_restart_copy,
           fiiox5_restart_copy_end - fiiox5_restart_copy);
    commit_discard_idcache();
    copy(FIIOX5_RESTART_IMAGE, (void *)FIIOX5_FACTORY_ADDRESS,
         FIIOX5_RESTART_IMAGE + FIIOX5_FACTORY_SIZE, FIIOX5_RESTART_STACK - 64);
    while (1);
}
