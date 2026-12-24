/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2016 by Roman Stolyarov
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

#include "config.h"
#include "gcc_extensions.h"
#include "cpu.h"
#include "ata-sd-target.h"
#include "dma-target.h"
#include "led.h"
#include "sdmmc.h"
#include "logf.h"
#include "storage.h"
#include "string.h"
#include "panic.h"

#define SD_INTERRUPT 0   // COMPLETELY BROKEN!
#ifdef FIIO_X5
/* Keep initial X5 bring-up on the bounded PIO path. The inherited JZ4760
 * DMA interrupt path is explicitly known to hang and is not needed to
 * validate card power, enumeration, or the first sector read. */
#define SD_DMA_ENABLE 0
#define SD_DMA_INTERRUPT 0
#else
#define SD_DMA_ENABLE 1
#define SD_DMA_INTERRUPT 1  // HANGS RANDOMLY!
#endif
#define SD_AUTO_CLOCK 1

/* A drive on the USB socket comes after the slots */
#if CONFIG_STORAGE_HAS(USB)
#define SD_SLOTS (NUM_DRIVES - 1)
#else
#define SD_SLOTS NUM_DRIVES
#endif

#if SD_SLOTS > 2
#error "JZ4760 SD driver supports <= 2 slots only"
#endif

static long               last_disk_activity = -1;
static tCardInfo          card[SD_SLOTS];
static char               active[SD_SLOTS];

#if defined(CONFIG_STORAGE_MULTI) || defined(HAVE_HOTSWAP)
static int                sd_drive_nr = 0;
#else
#define                   sd_drive_nr 0
#endif

static struct mutex       sd_mtx[SD_SLOTS];
#if SD_DMA_INTERRUPT || SD_INTERRUPT
static struct semaphore   sd_wakeup[SD_SLOTS];
#endif

static int                use_4bit[SD_SLOTS];
static int                use_sbc[SD_SLOTS];

#ifdef FIIO_X5
static volatile int       sd_debug_last_cmd[SD_SLOTS];
static volatile int       sd_debug_last_result[SD_SLOTS];
static volatile int       sd_debug_init_result[SD_SLOTS];
static volatile int       sd_debug_last_unpack[SD_SLOTS];
static volatile uint32_t  sd_debug_last_status[SD_SLOTS];
static unsigned char      sd_debug_last_response[SD_SLOTS][5];
static volatile uint32_t  sd_debug_bb_attempt;
static volatile uint32_t  sd_debug_bb_stage;
static volatile uint64_t  sd_debug_bb_cmd55;
static volatile uint64_t  sd_debug_bb_cmd41;
static volatile uint32_t  sd_debug_bb_ocr;
static volatile uint32_t  sd_debug_res_words[3];
static volatile uint32_t  sd_debug_cmd_stat[SD_SLOTS];
static volatile uint32_t  sd_debug_cmd_ireg_before[SD_SLOTS];
static volatile uint32_t  sd_debug_cmd_ireg_after[SD_SLOTS];
struct fiiox5_sd_wire_trace
{
    uint32_t cmd;
    uint32_t cmdat;
    uint32_t samples;
    uint32_t clk_edges;
    uint32_t cmd_edges;
    uint32_t wire_hi;
    uint32_t wire_lo;
    uint32_t stat;
    uint32_t ireg;
    uint32_t response_hi;
    uint32_t response_lo;
};
static struct fiiox5_sd_wire_trace sd_debug_wire[3];
#endif

//#define DEBUG(x...)         logf(x)
#define DEBUG(x, ...)

/* volumes */
#define SD_SLOT_1  0       /* SD card 1 */
#define SD_SLOT_2  1       /* SD card 2 */

#ifdef FIIO_X5
#define MSC_CHN(n) (1-(n))
#else
#define MSC_CHN(n) (2-n)
#endif

static inline void sd_start_msc_clock(const int drive)
{
    switch (MSC_CHN(drive))
    {
    case 0: __cpm_start_msc0(); break;
    case 1: __cpm_start_msc1(); break;
    default: __cpm_start_msc2(); break;
    }
}

static inline void sd_stop_msc_clock(const int drive)
{
    switch (MSC_CHN(drive))
    {
    case 0: __cpm_stop_msc0(); break;
    case 1: __cpm_stop_msc1(); break;
    default: __cpm_stop_msc2(); break;
    }
}

static inline unsigned int sd_dma_rx_request(const int drive)
{
    switch (MSC_CHN(drive))
    {
    case 0: return DMAC_DRSR_RS_MSC0IN;
    case 1: return DMAC_DRSR_RS_MSC1IN;
    default: return DMAC_DRSR_RS_MSC2IN;
    }
}

static inline unsigned int sd_dma_tx_request(const int drive)
{
    switch (MSC_CHN(drive))
    {
    case 0: return DMAC_DRSR_RS_MSC0OUT;
    case 1: return DMAC_DRSR_RS_MSC1OUT;
    default: return DMAC_DRSR_RS_MSC2OUT;
    }
}

#define SD_IRQ_MASK(n)                \
do {                                  \
          REG_MSC_IMASK(n) = 0xffff;  \
          REG_MSC_IREG(n) = 0xffff;   \
} while (0)

/* JZ4760B IREG is write-one-to-clear, matching the stock X5 driver. */
#define SD_IRQ_CLEAR(n, bits) \
    (REG_MSC_IREG(n) = (bits))

/* Error codes */
enum sd_result_t
{
    SD_NO_RESPONSE        = -1,
    SD_NO_ERROR           = 0,
    SD_ERROR_OUT_OF_RANGE,
    SD_ERROR_ADDRESS,
    SD_ERROR_BLOCK_LEN,
    SD_ERROR_ERASE_SEQ,
    SD_ERROR_ERASE_PARAM,
    SD_ERROR_WP_VIOLATION,
    SD_ERROR_CARD_IS_LOCKED,
    SD_ERROR_LOCK_UNLOCK_FAILED,
    SD_ERROR_COM_CRC,
    SD_ERROR_ILLEGAL_COMMAND,
    SD_ERROR_CARD_ECC_FAILED,
    SD_ERROR_CC,
    SD_ERROR_GENERAL,
    SD_ERROR_UNDERRUN,
    SD_ERROR_OVERRUN,
    SD_ERROR_CID_CSD_OVERWRITE,
    SD_ERROR_STATE_MISMATCH,
    SD_ERROR_HEADER_MISMATCH,
    SD_ERROR_TIMEOUT,
    SD_ERROR_CRC,
    SD_ERROR_DRIVER_FAILURE,
    SD_ERROR_ACMD_REJECT,
};

/* Standard MMC/SD clock speeds */
#define MMC_CLOCK_SLOW    200000      /* stock X5 initializes near 187.5 kHz */
#define SD_CLOCK_FAST   24000000      /* 24 MHz for SD Cards */
#define SD_CLOCK_HIGH   48000000      /* 48 MHz for SD Cards */

/* Proprietary commands, illegal/reserved according to SD Specification 2.00 */
    /* class 1 */
#define SD_READ_DAT_UNTIL_STOP  11   /* adtc [31:0]  dadr       R1  */

    /* class 3 */
#define SD_WRITE_DAT_UNTIL_STOP 20   /* adtc [31:0]  data addr  R1  */

    /* class 4 */
#define SD_PROGRAM_CID          26   /* adtc                    R1  */
#define SD_PROGRAM_CSD          27   /* adtc                    R1  */

    /* class 9 */
#define SD_GO_IRQ_STATE         40   /* bcr                     R5  */

enum sd_rsp_t
{
    RESPONSE_NONE    = 0,
    RESPONSE_R1      = 1,
    RESPONSE_R1B     = 2,
    RESPONSE_R2      = 3,
    RESPONSE_R3      = 4,
    RESPONSE_R4      = 5,
    RESPONSE_R5      = 6,
    RESPONSE_R6      = 7,
    RESPONSE_R7      = 8,
};

/* These are unpacked versions of the actual responses */
struct sd_response_r1
{
    unsigned char  cmd;
    unsigned int   status;
};

struct sd_response_r3
{
    unsigned int ocr;
};

#define SD_CARD_BUSY    0x80000000    /* Card Power up status bit */

struct sd_request
{
    int               cmd;        /* Command to send */
    unsigned int      arg;        /* Argument to send */
    enum sd_rsp_t     rtype;      /* Response type expected */

    /* Data transfer (these may be modified at the low level) */
    unsigned short    nob;        /* Number of blocks to transfer*/
    unsigned short    block_len;  /* Block length */
    unsigned char     *buffer;    /* Data buffer */
    unsigned int      cnt;        /* Data length, for PIO */

    /* Results */
    unsigned char     response[18]; /* Buffer to store response - CRC is optional */
    enum sd_result_t result;
};

/**************************************************************************
 * Utility functions
 **************************************************************************/

#define PARSE_U32(_buf,_index) \
    (((unsigned int)_buf[_index]) << 24) | (((unsigned int)_buf[_index+1]) << 16) | \
        (((unsigned int)_buf[_index+2]) << 8) | ((unsigned int)_buf[_index+3]);

#define PARSE_U16(_buf,_index) \
    (((unsigned short)_buf[_index]) << 8) | ((unsigned short)_buf[_index+1]);

static int sd_unpack_r1(struct sd_request *request, struct sd_response_r1 *r1)
{
    unsigned char *buf = request->response;

    if (request->result)
        return request->result;

    r1->cmd    = buf[0];
    r1->status = PARSE_U32(buf,1);

    DEBUG("sd_unpack_r1: cmd=%d status=%08x", r1->cmd, r1->status);

    if (SD_R1_STATUS(r1->status)) {
        if (r1->status & SD_R1_OUT_OF_RANGE)       return SD_ERROR_OUT_OF_RANGE;
        if (r1->status & SD_R1_ADDRESS_ERROR)      return SD_ERROR_ADDRESS;
        if (r1->status & SD_R1_BLOCK_LEN_ERROR)    return SD_ERROR_BLOCK_LEN;
        if (r1->status & SD_R1_ERASE_SEQ_ERROR)    return SD_ERROR_ERASE_SEQ;
        if (r1->status & SD_R1_ERASE_PARAM)        return SD_ERROR_ERASE_PARAM;
        if (r1->status & SD_R1_WP_VIOLATION)       return SD_ERROR_WP_VIOLATION;
        //if (r1->status & SD_R1_CARD_IS_LOCKED)     return SD_ERROR_CARD_IS_LOCKED;
        if (r1->status & SD_R1_LOCK_UNLOCK_FAILED) return SD_ERROR_LOCK_UNLOCK_FAILED;
        if (r1->status & SD_R1_COM_CRC_ERROR)      return SD_ERROR_COM_CRC;
        if (r1->status & SD_R1_ILLEGAL_COMMAND)    return SD_ERROR_ILLEGAL_COMMAND;
        if (r1->status & SD_R1_CARD_ECC_FAILED)    return SD_ERROR_CARD_ECC_FAILED;
        if (r1->status & SD_R1_CC_ERROR)           return SD_ERROR_CC;
        if (r1->status & SD_R1_ERROR)              return SD_ERROR_GENERAL;
        if (r1->status & SD_R1_UNDERRUN)           return SD_ERROR_UNDERRUN;
        if (r1->status & SD_R1_OVERRUN)            return SD_ERROR_OVERRUN;
        if (r1->status & SD_R1_CSD_OVERWRITE)      return SD_ERROR_CID_CSD_OVERWRITE;
    }

    if (buf[0] != request->cmd)
        return SD_ERROR_HEADER_MISMATCH;

    /* This should be last - it's the least dangerous error */

    return SD_NO_ERROR;
}

static int sd_unpack_r6(struct sd_request *request, struct sd_response_r1 *r1, unsigned long *rca)
{
    unsigned char *buf = request->response;

    if (request->result)
        return request->result;

    if (buf[0] != 0x03)
        return SD_ERROR_HEADER_MISMATCH;

    *rca = PARSE_U16(buf,1);  /* Save RCA returned by the SD Card */

    *(buf+1) = 0;
    *(buf+2) = 0;

    return sd_unpack_r1(request, r1);
}

static int sd_unpack_r3(struct sd_request *request, struct sd_response_r3 *r3)
{
    unsigned char *buf = request->response;

    if (request->result) return request->result;

    r3->ocr = PARSE_U32(buf,1);
    DEBUG("sd_unpack_r3: ocr=%08x", r3->ocr);

    if (buf[0] != 0x3f)
        return SD_ERROR_HEADER_MISMATCH;

    return SD_NO_ERROR;
}

/* Stop the MMC clock and wait while it happens */
static inline int jz_sd_stop_clock(const int drive)
{
    register int timeout = 1000;

    //DEBUG("stop MMC clock");
#if SD_AUTO_CLOCK
    REG_MSC_LPM(MSC_CHN(drive)) = 0; /* disable auto clock stop */
#endif

    REG_MSC_STRPCL(MSC_CHN(drive)) = MSC_STRPCL_CLOCK_CONTROL_STOP;

    while (timeout && (REG_MSC_STAT(MSC_CHN(drive)) & MSC_STAT_CLK_EN))
    {
        timeout--;
        if (timeout == 0)
        {
            logf("Timeout on stop clock waiting");
            return SD_ERROR_TIMEOUT;
        }
        udelay(1);
    }

    //DEBUG("clock off time is %d microsec", timeout);
    return SD_NO_ERROR;
}

/* Start the MMC clock and operation */
static inline int jz_sd_start_clock(const int drive)
{
    /* Auto-stop leaves the clock disabled after every command. The stock X5
     * driver restarts it together with each operation (STRPCL = 6). */
    REG_MSC_STRPCL(MSC_CHN(drive)) = MSC_STRPCL_CLOCK_CONTROL_START |
                                     MSC_STRPCL_START_OP;
    return SD_NO_ERROR;
}

static int jz_sd_check_status(const int drive, struct sd_request *request)
{
    (void)request;
    unsigned int status = REG_MSC_STAT(MSC_CHN(drive));

    /* Checking for response or data timeout */
    if (status & (MSC_STAT_TIME_OUT_RES | MSC_STAT_TIME_OUT_READ))
    {
        logf("%d SD timeout, MSC_STAT 0x%x CMD %d", drive, status,
               request->cmd);
        return SD_ERROR_TIMEOUT;
    }

    /* Checking for CRC error */
    if (status &
        (MSC_STAT_CRC_READ_ERROR | MSC_STAT_CRC_WRITE_ERROR |
         MSC_STAT_CRC_RES_ERR))
    {
        logf("SD CRC error, MSC_STAT 0x%x", status);
        return SD_ERROR_CRC;
    }

    /* Checking for FIFO empty */
    /*if(status & MSC_STAT_DATA_FIFO_EMPTY && request->rtype != RESPONSE_NONE)
    {
        logf("SD FIFO empty, MSC_STAT 0x%x", status);
        return SD_ERROR_UNDERRUN;
    }*/

    return SD_NO_ERROR;
}

/* Obtain response to the command and store it to response buffer */
static void jz_sd_get_response(const int drive, struct sd_request *request)
{
    int i;
    unsigned char *buf;
    unsigned short data, next;

    if (request->result != SD_NO_RESPONSE)
        return;

    DEBUG("fetch response for request %d, cmd %d", request->rtype,
          request->cmd);
    buf = request->response;
    request->result = SD_NO_ERROR;

    switch (request->rtype) {
        case RESPONSE_R1:
        case RESPONSE_R1B:
        case RESPONSE_R3:
        case RESPONSE_R4:
        case RESPONSE_R5:
        case RESPONSE_R6:
        case RESPONSE_R7:
            data = REG_MSC_RES(MSC_CHN(drive));
#ifdef FIIO_X5
            sd_debug_res_words[0] = data;
#endif
            buf[0] = (data >> 8) & 0xff;
            buf[1] = data & 0xff;
            data = REG_MSC_RES(MSC_CHN(drive));
#ifdef FIIO_X5
            sd_debug_res_words[1] = data;
#endif
            buf[2] = (data >> 8) & 0xff;
            buf[3] = data & 0xff;
            data = REG_MSC_RES(MSC_CHN(drive));
#ifdef FIIO_X5
            sd_debug_res_words[2] = data;
#endif
            buf[4] = data & 0xff;

            DEBUG("%d request %d, response [%02x %02x %02x %02x %02x]", drive,
                  request->rtype, buf[0], buf[1], buf[2],
                  buf[3], buf[4]);
            break;
        case RESPONSE_R2:
            /* The MSC response FIFO exposes a 136-bit R2 response as nine
             * overlapping 16-bit reads. Byte 0 is the response framing byte;
             * CID/CSD payload parsing starts at byte 1. */
            data = REG_MSC_RES(MSC_CHN(drive));
            for (i = 0; i < 4; ++i)
            {
                buf[1 + i * 4] = data & 0xff;
                next = REG_MSC_RES(MSC_CHN(drive));
                buf[2 + i * 4] = (next >> 8) & 0xff;
                buf[3 + i * 4] = next & 0xff;
                data = REG_MSC_RES(MSC_CHN(drive));
                buf[4 + i * 4] = (data >> 8) & 0xff;
            }
            DEBUG("request %d, response []", request->rtype);
            break;
        case RESPONSE_NONE:
            DEBUG("No response");
            break;

        default:
            DEBUG("unhandled response type for request %d",
                  request->rtype);
            break;
    }
}

#if SD_DMA_ENABLE
static int jz_sd_transmit_data_dma(const int drive, struct sd_request *req);
static int jz_sd_receive_data_dma(const int drive, struct sd_request *req);
#endif

static int jz_sd_receive_data(const int drive, struct sd_request *req)
{
    unsigned int nob = req->nob;
    unsigned int wblocklen = (unsigned int) (req->block_len + 3) >> 2;    /* length in word */
    unsigned char *buf = req->buffer;
    unsigned int *wbuf = (unsigned int *) buf;
    unsigned int waligned = (((unsigned int) buf & 0x3) == 0);    /* word aligned ? */
    unsigned int stat, data, cnt;

#if SD_DMA_ENABLE
    /* Use DMA if we can */
    if ((int)req->buffer & 0x3 == 0 && req->cnt >= 512)
        return jz_sd_receive_data_dma(drive, req);
#endif

    for (; nob >= 1; nob--)
    {
        long deadline = current_tick + (HZ * 65);

        do {
            stat = REG_MSC_STAT(MSC_CHN(drive));

            if (stat & MSC_STAT_TIME_OUT_READ)
                return SD_ERROR_TIMEOUT;
            else if (stat & MSC_STAT_CRC_READ_ERROR)
                return SD_ERROR_CRC;
            else if ((stat & MSC_STAT_DATA_FIFO_AFULL) ||
                     !(stat & MSC_STAT_DATA_FIFO_EMPTY))
                /* Ready to read data */
                break;

            yield();
        } while (TIME_BEFORE(current_tick, deadline));

        /* Read data from RXFIFO. It could be FULL or PARTIAL FULL */
        DEBUG("Receive Data = %d", wblocklen);
        cnt = wblocklen;
        while (cnt)
        {
            if (REG_MSC_STAT(MSC_CHN(drive)) & MSC_STAT_DATA_FIFO_EMPTY)
            {
                if (TIME_AFTER(current_tick, deadline))
                    return SD_ERROR_TIMEOUT;
                continue;
            }

            data = REG_MSC_RXFIFO(MSC_CHN(drive));
            if (waligned)
                *wbuf++ = data;
            else
            {
                *buf++ = (unsigned char) (data >> 0);
                *buf++ = (unsigned char) (data >> 8);
                *buf++ = (unsigned char) (data >> 16);
                *buf++ = (unsigned char) (data >> 24);
            }
            cnt--;
        }
    }

    return SD_NO_ERROR;
}

static int jz_sd_transmit_data(const int drive, struct sd_request *req)
{
    unsigned int nob = req->nob;
    unsigned int wblocklen = (unsigned int) (req->block_len + 3) >> 2;    /* length in word */
    unsigned char *buf = req->buffer;
    unsigned int *wbuf = (unsigned int *) buf;
    unsigned int waligned = (((unsigned int) buf & 0x3) == 0);    /* word aligned ? */
    unsigned int stat, data, cnt;

#if SD_DMA_ENABLE
    /* Use DMA if we can */
    if ((int)req->buffer & 0x3 == 0 && req->cnt >= 512)
        return jz_sd_transmit_data_dma(drive, req);
#endif

    for (; nob >= 1; nob--)
    {
        long deadline = current_tick + (HZ * 65);

        do {
            stat = REG_MSC_STAT(MSC_CHN(drive));

            if (stat &
                (MSC_STAT_CRC_WRITE_ERROR |
                 MSC_STAT_CRC_WRITE_ERROR_NOSTS))
                return SD_ERROR_CRC;
            else if (!(stat & MSC_STAT_DATA_FIFO_FULL))
                /* Ready to write data */
                break;

            yield();
        } while (TIME_BEFORE(current_tick, deadline));

        /* Write data to TXFIFO */
        cnt = wblocklen;
        while (cnt)
        {
            if (REG_MSC_STAT(MSC_CHN(drive)) & MSC_STAT_DATA_FIFO_FULL)
            {
                if (TIME_AFTER(current_tick, deadline))
                    return SD_ERROR_TIMEOUT;
                continue;
            }

            if (waligned)
                REG_MSC_TXFIFO(MSC_CHN(drive)) = *wbuf++;
            else
            {
                data = *buf++;
                data |= *buf++ << 8;
                data |= *buf++ << 16;
                data |= *buf++ << 24;
                REG_MSC_TXFIFO(MSC_CHN(drive)) = data;
            }

            cnt--;
        }
    }

    return SD_NO_ERROR;
}

#if SD_DMA_ENABLE
static int jz_sd_receive_data_dma(const int drive, struct sd_request *req)
{
    /* flush dcache */
    discard_dcache_range(req->buffer, req->cnt);

    /* setup dma channel */
    REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(drive)) = 0;
    REG_DMAC_DSAR(DMA_SD_RX_CHANNEL(drive)) = PHYSADDR(MSC_RXFIFO(MSC_CHN(drive))); /* DMA source addr */
    REG_DMAC_DTAR(DMA_SD_RX_CHANNEL(drive)) = PHYSADDR((unsigned long)req->buffer); /* DMA dest addr */
    REG_DMAC_DTCR(DMA_SD_RX_CHANNEL(drive)) = (req->cnt + 3) >> 2;                  /* DMA transfer count */
    REG_DMAC_DRSR(DMA_SD_RX_CHANNEL(drive)) = sd_dma_rx_request(drive);

    REG_DMAC_DCMD(DMA_SD_RX_CHANNEL(drive)) =
#if SD_DMA_INTERRUPT
        DMAC_DCMD_TIE | /* Enable DMA interrupt */
#endif
        DMAC_DCMD_DAI | DMAC_DCMD_SWDH_32 | DMAC_DCMD_DWDH_32 |
        DMAC_DCMD_DS_32BIT;
    REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(drive)) = DMAC_DCCSR_EN | DMAC_DCCSR_NDES;

    /* wait for dma completion */
#if SD_DMA_INTERRUPT
    semaphore_wait(&sd_wakeup[drive], TIMEOUT_BLOCK);
#else
    while (REG_DMAC_DTCR(DMA_SD_RX_CHANNEL(drive)))
           yield();
#endif

    /* clear status and disable channel */
    REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(drive)) = 0;

    /* flush dcache again */
    discard_dcache_range(req->buffer, req->cnt);

    return SD_NO_ERROR;
}

static int jz_sd_transmit_data_dma(const int drive, struct sd_request *req)
{
    /* flush dcache */
    commit_discard_dcache_range(req->buffer, req->cnt);

    /* setup dma channel */
    REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(drive)) = 0;
    REG_DMAC_DSAR(DMA_SD_TX_CHANNEL(drive)) = PHYSADDR((unsigned long) req->buffer); /* DMA source addr */
    REG_DMAC_DTAR(DMA_SD_TX_CHANNEL(drive)) = PHYSADDR(MSC_TXFIFO(MSC_CHN(drive)));  /* DMA dest addr */
    REG_DMAC_DTCR(DMA_SD_TX_CHANNEL(drive)) = (req->cnt + 3) >> 2;                       /* DMA transfer count */
    REG_DMAC_DRSR(DMA_SD_TX_CHANNEL(drive)) = sd_dma_tx_request(drive);

    REG_DMAC_DCMD(DMA_SD_TX_CHANNEL(drive)) =
#if SD_DMA_INTERRUPT
        DMAC_DCMD_TIE | /* Enable DMA interrupt */
#endif
        DMAC_DCMD_SAI | DMAC_DCMD_SWDH_32 | DMAC_DCMD_DWDH_32 |
        DMAC_DCMD_DS_32BIT;
    REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(drive)) = DMAC_DCCSR_EN | DMAC_DCCSR_NDES;

    /* wait for dma completion */
#if SD_DMA_INTERRUPT
    semaphore_wait(&sd_wakeup[drive], TIMEOUT_BLOCK);
#else
    while (REG_DMAC_DTCR(DMA_SD_TX_CHANNEL(drive)))
           yield();
#endif

    /* clear status and disable channel */
    REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(drive)) = 0;

    return SD_NO_ERROR;
}

#if SD_DMA_INTERRUPT
void DMA_CALLBACK(DMA_SD_RX_CHANNEL0)(void)
{
    if (REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_1)) & DMAC_DCCSR_AR)
    {
        REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_1)) &= ~DMAC_DCCSR_AR;
        panicf("SD RX DMA address error");
    }

    if (REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_1)) & DMAC_DCCSR_HLT)
    {
        REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_1)) &= ~DMAC_DCCSR_HLT;
        panicf("SD RX DMA halt");
    }

    if (REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_1)) & DMAC_DCCSR_TT)
    {
        REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_1)) &= ~DMAC_DCCSR_TT;
        //sd_rx_dma_callback();
        semaphore_release(&sd_wakeup[SD_SLOT_1]);
    }
}

void DMA_CALLBACK(DMA_SD_RX_CHANNEL1)(void)
{
    if (REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_2)) & DMAC_DCCSR_AR)
    {
        REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_2)) &= ~DMAC_DCCSR_AR;
        panicf("SD RX DMA address error");
    }

    if (REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_2)) & DMAC_DCCSR_HLT)
    {
        REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_2)) &= ~DMAC_DCCSR_HLT;
        panicf("SD RX DMA halt");
    }

    if (REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_2)) & DMAC_DCCSR_TT)
    {
        REG_DMAC_DCCSR(DMA_SD_RX_CHANNEL(SD_SLOT_2)) &= ~DMAC_DCCSR_TT;
        //sd_rx_dma_callback();
        semaphore_release(&sd_wakeup[SD_SLOT_2]);
    }
}

void DMA_CALLBACK(DMA_SD_TX_CHANNEL0)(void)
{
    if (REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_1)) & DMAC_DCCSR_AR)
    {
        REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_1)) &= ~DMAC_DCCSR_AR;
        panicf("SD TX DMA address error");
    }

    if (REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_1)) & DMAC_DCCSR_HLT)
    {
        REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_1)) &= ~DMAC_DCCSR_HLT;
        panicf("SD TX DMA halt");
    }

    if (REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_1)) & DMAC_DCCSR_TT)
    {
        REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_1)) &= ~DMAC_DCCSR_TT;
        //sd_tx_dma_callback();
        semaphore_release(&sd_wakeup[SD_SLOT_1]);
    }
}

void DMA_CALLBACK(DMA_SD_TX_CHANNEL1)(void)
{
    if (REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_2)) & DMAC_DCCSR_AR)
    {
        REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_2)) &= ~DMAC_DCCSR_AR;
        panicf("SD TX DMA address error");
    }

    if (REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_2)) & DMAC_DCCSR_HLT)
    {
        REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_2)) &= ~DMAC_DCCSR_HLT;
        panicf("SD TX DMA halt");
    }

    if (REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_2)) & DMAC_DCCSR_TT)
    {
        REG_DMAC_DCCSR(DMA_SD_TX_CHANNEL(SD_SLOT_2)) &= ~DMAC_DCCSR_TT;
        //sd_tx_dma_callback();
	semaphore_release(&sd_wakeup[SD_SLOT_2]);
    }
}
#endif                /* SD_DMA_INTERRUPT */
#endif                /* SD_DMA_ENABLE */

static inline unsigned int jz_sd_calc_clkrt(const int drive, unsigned int rate)
{
    unsigned int clkrt = 0;
    unsigned int clk_src = __cpm_get_mscclk();

    if (!card[drive].sd2plus && rate > SD_CLOCK_FAST)
        rate = SD_CLOCK_FAST;

    while (rate < clk_src)
    {
        clkrt++;
        clk_src >>= 1;
    }
    return clkrt;
}

/* Set the MMC clock frequency */
static void jz_sd_set_clock(const int drive, unsigned int rate)
{
    int clkrt;

    clkrt = jz_sd_calc_clkrt(drive, rate);
    REG_MSC_CLKRT(MSC_CHN(drive)) = clkrt;

    DEBUG("set clock to %u Hz clkrt=%d", rate, clkrt);
}

/********************************************************************************************************************
** Name:      int jz_sd_exec_cmd()
** Function:  send command to the card, and get a response
** Input:     struct sd_request *req: SD request
** Output:    0:  right        >0:  error code
********************************************************************************************************************/
static int ICODE_ATTR jz_sd_exec_cmd(const int drive,
                                    struct sd_request *request)
{
    unsigned int cmdat = 0;
    int retval;
#if !SD_INTERRUPT
    long deadline = current_tick + (HZ * 5);
    unsigned int poll_limit = 100000000;
#endif
    bool has_data = (request->buffer != NULL);
#if defined(FIIO_X5) && defined(FIIO_X5_SD_WIRE_TRACE)
    struct fiiox5_sd_wire_trace *wire = NULL;
    unsigned int previous_clk = 0;
    unsigned int previous_cmd = 0;
#endif

    /* Indicate we have no result yet */
    request->result = SD_NO_RESPONSE;

#if !SD_AUTO_CLOCK
    /* Stop clock when programming things */
    jz_sd_stop_clock(drive); /* stop SD clock */
#endif

    /* Generic handling for all requests with data rx/tx */
    if (has_data) {
        cmdat |= MSC_CMDAT_DATA_EN;
//            if (request->nob > 1 && use_sbc[drive])
//                cmdat |= MSC_CMDAT_SEND_AS_STOP;
#if SD_DMA_ENABLE
        if (request->cnt >= 512)
            cmdat |= MSC_CMDAT_DMA_EN;
#endif
    }

    /* Retire every stale completion/error latch before the next command. */
    REG_MSC_IMASK(MSC_CHN(drive)) = 0xffff;
    REG_MSC_IREG(MSC_CHN(drive)) = 0xffff;
#ifdef FIIO_X5
    REG_MSC_IMASK(MSC_CHN(drive)) &= ~MSC_IMASK_END_CMD_RES;
#endif

#if SD_INTERRUPT
    /* unmask interrupts we care about */
    REG_MSC_IMASK(MSC_CHN(drive)) = ~(MSC_IMASK_END_CMD_RES | MSC_IMASK_DATA_TRAN_DONE | MSC_IMASK_PRG_DONE);
#endif

    /* Per-command type handling */
    switch (request->cmd)
    {
            /* bc - broadcast - no response */
        case SD_GO_IDLE_STATE:
            cmdat |= MSC_CMDAT_INIT; /* Initialization sequence sent prior to command */
            /* Intentional Fallthrough */

        case SD_SET_DSR:
            break;

            /* bcr - broadcast with response */
        case SD_APP_OP_COND:
        case SD_ALL_SEND_CID:
        case SD_GO_IRQ_STATE:
            break;

            /* adtc - addressed with data transfer */
        case SD_SEND_SCR:
        case SD_READ_DAT_UNTIL_STOP:
        case SD_READ_SINGLE_BLOCK:
        case SD_READ_MULTIPLE_BLOCK:
        case SD_SWITCH_FUNC:
            /* These READ data */
            break;

        case SD_WRITE_DAT_UNTIL_STOP:
        case SD_WRITE_BLOCK:
        case SD_WRITE_MULTIPLE_BLOCK:
        case SD_PROGRAM_CID:
        case SD_PROGRAM_CSD:
                /* These WRITE data */
            cmdat |= MSC_CMDAT_WRITE;
            break;

//        case SD_LOCK_UNLOCK:  // can be a read or write, needs busy too.

        case SD_STOP_TRANSMISSION:
            // cmdat |= MSC_CMDAT_STOP_ABORT;
            break;

        /* ac - no data transfer */
        default:
            break;
    }

    /* Set response type */
    switch (request->rtype)
    {
        case RESPONSE_NONE:
            break;
        case RESPONSE_R1B:
            cmdat |= MSC_CMDAT_BUSY;
            /* FALLTHRU */
        case RESPONSE_R1:
            cmdat |= MSC_CMDAT_RESPONSE_R1;
            break;
        case RESPONSE_R2:
            cmdat |= MSC_CMDAT_RESPONSE_R2;
            break;
        case RESPONSE_R3:
            cmdat |= MSC_CMDAT_RESPONSE_R3;
            break;
        case RESPONSE_R4:
            cmdat |= MSC_CMDAT_RESPONSE_R4;
            break;
        case RESPONSE_R5:
            cmdat |= MSC_CMDAT_RESPONSE_R5;
            break;
        case RESPONSE_R6:
            cmdat |= MSC_CMDAT_RESPONSE_R6;
            break;
        case RESPONSE_R7:
            cmdat |= MSC_CMDAT_RESPONSE_R7;
            break;
        default:
            break;
    }

    /* use 4-bit bus width when possible */
    if (use_4bit[drive])
        cmdat |= MSC_CMDAT_BUS_WIDTH_4BIT;

    /* Set block length and nob if there is data */
    if (has_data) {
        REG_MSC_BLKLEN(MSC_CHN(drive)) = request->block_len;
        REG_MSC_NOB(MSC_CHN(drive)) = request->nob;
    }

    /* Set command index */
    REG_MSC_CMD(MSC_CHN(drive)) = request->cmd;

    /* Set argument */
    REG_MSC_ARG(MSC_CHN(drive)) = request->arg;

    /* Set command */
    REG_MSC_CMDAT(MSC_CHN(drive)) = cmdat;

#if defined(FIIO_X5) && defined(FIIO_X5_SD_WIRE_TRACE)
    if (drive == 0)
    {
        int slot = request->cmd == SD_GO_IDLE_STATE ? 0 :
                   request->cmd == SD_SEND_IF_COND ? 1 :
                   request->cmd == SD_APP_CMD ? 2 : -1;
        if (slot >= 0)
        {
            uint32_t pin = REG_GPIO_PXPIN(3);
            wire = &sd_debug_wire[slot];
            memset(wire, 0, sizeof(*wire));
            wire->cmd = request->cmd;
            wire->cmdat = cmdat;
            previous_clk = (pin >> 24) & 1;
            previous_cmd = (pin >> 25) & 1;
        }
    }
#endif

    DEBUG("%d Send cmd %d cmdat: %x arg: %x resp %d", drive, request->cmd,
          cmdat, request->arg, request->rtype);

    /* Start SD clock and send command to card */
    jz_sd_start_clock(drive);

    /* Wait for command completion */
#if SD_INTERRUPT
    semaphore_wait(&sd_wakeup[drive], HZ * 5);
#else
    while (!(REG_MSC_IREG(MSC_CHN(drive)) & MSC_IREG_END_CMD_RES))
    {
#if defined(FIIO_X5) && defined(FIIO_X5_SD_WIRE_TRACE)
        if (wire != NULL)
        {
            uint32_t pin = REG_GPIO_PXPIN(3);
            unsigned int clk = (pin >> 24) & 1;
            unsigned int command = (pin >> 25) & 1;

            ++wire->samples;
            if (clk != previous_clk)
                ++wire->clk_edges;
            if (command != previous_cmd)
                ++wire->cmd_edges;
            if (clk && !previous_clk &&
                ((cmdat & MSC_CMDAT_INIT) ? wire->clk_edges > 160 :
                                            wire->clk_edges <= 128))
            {
                wire->wire_hi = (wire->wire_hi << 1) |
                                (wire->wire_lo >> 31);
                wire->wire_lo = (wire->wire_lo << 1) | command;
            }
            previous_clk = clk;
            previous_cmd = command;
        }
#endif
        if ((poll_limit & 0x3fff) == 0)
            yield();
        if (--poll_limit == 0 || TIME_AFTER(current_tick, deadline))
            return SD_ERROR_TIMEOUT;
    }

#if defined(FIIO_X5) && defined(FIIO_X5_SD_WIRE_TRACE)
    if (wire != NULL)
    {
        wire->stat = REG_MSC_STAT(MSC_CHN(drive));
        wire->ireg = REG_MSC_IREG(MSC_CHN(drive));
    }
#endif
#endif

    /* Snapshot completion before any W1C changes response state. */
#ifdef FIIO_X5
    sd_debug_cmd_stat[drive] = REG_MSC_STAT(MSC_CHN(drive));
    sd_debug_cmd_ireg_before[drive] = REG_MSC_IREG(MSC_CHN(drive));
#endif

    /* Check for status */
    retval = jz_sd_check_status(drive, request);
    if (retval)
    {
        SD_IRQ_CLEAR(MSC_CHN(drive), MSC_IREG_END_CMD_RES);
#ifdef FIIO_X5
        sd_debug_cmd_ireg_after[drive] = REG_MSC_IREG(MSC_CHN(drive));
#endif
        return retval;
    }

    /* Complete command with no response */
    if (request->rtype == RESPONSE_NONE)
    {
        SD_IRQ_CLEAR(MSC_CHN(drive), MSC_IREG_END_CMD_RES);
#ifdef FIIO_X5
        sd_debug_cmd_ireg_after[drive] = REG_MSC_IREG(MSC_CHN(drive));
#endif
        return SD_NO_ERROR;
    }

    /* Reading MSC_RES consumes the response FIFO. Keep END_CMD_RES asserted
     * until after the read, matching the newer Ingenic driver and the X5
     * standalone probe that returned a valid CMD8 response. */
    jz_sd_get_response(drive, request);
    SD_IRQ_CLEAR(MSC_CHN(drive), MSC_IREG_END_CMD_RES);
#ifdef FIIO_X5
    sd_debug_cmd_ireg_after[drive] = REG_MSC_IREG(MSC_CHN(drive));
#endif
#if defined(FIIO_X5) && defined(FIIO_X5_SD_WIRE_TRACE)
    if (wire != NULL)
    {
        wire->response_hi = ((uint32_t)request->response[0] << 24) |
                            ((uint32_t)request->response[1] << 16) |
                            ((uint32_t)request->response[2] << 8) |
                            request->response[3];
        wire->response_lo = request->response[4];
    }
#endif

    /* Start data operation */
    if (has_data) {
        if (cmdat & MSC_CMDAT_WRITE) {
            retval = jz_sd_transmit_data(drive, request);
        } else {
            retval = jz_sd_receive_data(drive, request);
        }
        if (retval)
            return retval;

#if SD_INTERRUPT
        semaphore_wait(&sd_wakeup[drive], HZ * 5);
#else
        /* Wait for Data Done */
        while (!(REG_MSC_IREG(MSC_CHN(drive)) & MSC_IREG_DATA_TRAN_DONE))
            yield();
        SD_IRQ_CLEAR(MSC_CHN(drive), MSC_IREG_DATA_TRAN_DONE);
#endif
    }

    /* Wait for Prog Done event if necessary */
    if (cmdat & (MSC_CMDAT_BUSY | MSC_CMDAT_WRITE))
    {
#if SD_INTERRUPT
        semaphore_wait(&sd_wakeup[drive], HZ * 5);
#else
        while (!(REG_MSC_IREG(MSC_CHN(drive)) & MSC_IREG_PRG_DONE))
            yield();
        SD_IRQ_CLEAR(MSC_CHN(drive), MSC_IREG_PRG_DONE);
#endif
    }

    /* Command completed */
#if !SD_AUTO_CLOCK
    jz_sd_stop_clock(drive); /* stop SD clock */
#endif

    return SD_NO_ERROR;    /* return successfully */
}

/*******************************************************************************************************************
** Name:      int sd_chkcard()
** Function:  check whether card is insert entirely
** Input:     NULL
** Output:    1: insert entirely    0: not insert entirely
********************************************************************************************************************/
static int jz_sd_chkcard(const int drive)
{
    return (__gpio_get_pin((drive == SD_SLOT_1) ? PIN_SD1_CD : PIN_SD2_CD) == 0 ? 1 : 0);
}

/* MSC interrupt handlers */
#if SD_INTERRUPT
void MSC2(void)  /* SD_SLOT_1 */
{
    DEBUG("MSC2 interrupt");

    if (REG_MSC_IREG(MSC_CHN(SD_SLOT_1)) & MSC_IREG_END_CMD_RES) {
        SD_IRQ_CLEAR(MSC_CHN(SD_SLOT_1), MSC_IREG_END_CMD_RES);
        semaphore_release(&sd_wakeup[SD_SLOT_1]);
    }
    if (REG_MSC_IREG(MSC_CHN(SD_SLOT_1)) & MSC_IREG_PRG_DONE) {
        SD_IRQ_CLEAR(MSC_CHN(SD_SLOT_1), MSC_IREG_PRG_DONE);
        semaphore_release(&sd_wakeup[SD_SLOT_1]);
    }
    if (REG_MSC_IREG(MSC_CHN(SD_SLOT_1)) & MSC_IREG_DATA_TRAN_DONE) {
        SD_IRQ_CLEAR(MSC_CHN(SD_SLOT_1), MSC_IREG_DATA_TRAN_DONE);
        semaphore_release(&sd_wakeup[SD_SLOT_1]);
    }
}

/* MSC interrupt handlers */
void MSC1(void) /* SD_SLOT_2 */
{
    DEBUG("MSC1 interrupt");
    if (REG_MSC_IREG(MSC_CHN(SD_SLOT_2)) & MSC_IREG_END_CMD_RES) {
        SD_IRQ_CLEAR(MSC_CHN(SD_SLOT_2), MSC_IREG_END_CMD_RES);
        semaphore_release(&sd_wakeup[SD_SLOT_2]);
    }
    if (REG_MSC_IREG(MSC_CHN(SD_SLOT_2)) & MSC_IREG_PRG_DONE) {
        SD_IRQ_CLEAR(MSC_CHN(SD_SLOT_2), MSC_IREG_PRG_DONE);
        semaphore_release(&sd_wakeup[SD_SLOT_2]);
    }
    if (REG_MSC_IREG(MSC_CHN(SD_SLOT_2)) & MSC_IREG_DATA_TRAN_DONE) {
        SD_IRQ_CLEAR(MSC_CHN(SD_SLOT_2), MSC_IREG_DATA_TRAN_DONE);
        semaphore_release(&sd_wakeup[SD_SLOT_2]);
    }
}
#endif

#ifdef HAVE_HOTSWAP
static void sd_gpio_setup_irq(const int drive, bool inserted)
{
    int pin = (drive == SD_SLOT_1) ? PIN_SD1_CD : PIN_SD2_CD;
    int irq = (drive == SD_SLOT_1) ? IRQ_SD1_CD : IRQ_SD2_CD;
    if(inserted)
        __gpio_as_irq_rise_edge(pin);
    else
        __gpio_as_irq_fall_edge(pin);
    system_enable_irq(irq);
}
#endif

/*******************************************************************************************************************
** Name:      void sd_hardware_init()
** Function:  initialize the hardware condiction that access sd card
** Input:     NULL
** Output:    NULL
********************************************************************************************************************/
static void jz_sd_hardware_init(const int drive)
{
    sd_start_msc_clock(drive);
#ifdef HAVE_HOTSWAP
    sd_gpio_setup_irq(drive, jz_sd_chkcard(drive));
#endif
    __msc_reset(MSC_CHN(drive));  /* reset mmc/sd controller */
    SD_IRQ_MASK(MSC_CHN(drive));  /* mask all IRQs */
    REG_MSC_RESTO(MSC_CHN(drive)) = 0xffff; /* stock response window */
#if SD_AUTO_CLOCK
    REG_MSC_LPM(MSC_CHN(drive)) = MSC_SET_LPM; /* enable auto clock stop */
    REG_MSC_STRPCL(MSC_CHN(drive)) = MSC_STRPCL_CLOCK_CONTROL_START; /* Enable clocks */
#else
    REG_MSC_LPM(MSC_CHN(drive)) = MSC_SET_LPM;
    jz_sd_stop_clock(drive); /* stop SD clock */
#endif
    jz_sd_set_clock(drive, MMC_CLOCK_SLOW); /* Drop to lowest speed */
}

static void sd_send_cmd(const int drive, struct sd_request *request, int cmd, unsigned int arg,
                         unsigned short nob, unsigned short block_len,
                         enum sd_rsp_t rtype, unsigned char* buffer)
{
    int retval;

    request->cmd = cmd;
    request->arg = arg;
    request->rtype = rtype;
    request->nob = nob;
    request->block_len = block_len;
    request->buffer = buffer;
    request->cnt = nob * block_len;
    memset(&request->response, 0xa5, sizeof(request->response));
    request->result = SD_NO_RESPONSE;

 #ifdef FIIO_X5
    sd_debug_last_cmd[drive] = cmd;
 #endif
    retval = jz_sd_exec_cmd(drive, request);
#ifdef FIIO_X5
    sd_debug_last_result[drive] = retval;
    memcpy(sd_debug_last_response[drive], request->response, 5);
#endif
    if (retval)
        request->result = retval;
}

static void sd_simple_cmd(const int drive, struct sd_request *request, int cmd, unsigned int arg,
                           enum sd_rsp_t rtype)
{
    sd_send_cmd(drive, request, cmd, arg, 0, 0, rtype, NULL);
}

static int sd_exec_acmd(const int drive, struct sd_request *request, int cmd, unsigned int arg)
{
    struct sd_response_r1 r1;
    int retval;

    sd_simple_cmd(drive, request, SD_APP_CMD, card[drive].rca, RESPONSE_R1);
    retval = sd_unpack_r1(request, &r1);
    if (retval)
        return retval;

    if (!(r1.status & SD_R1_APP_CMD)) {
        logf("ACMD not accepted\n");
        return SD_ERROR_ACMD_REJECT;
    }

    sd_simple_cmd(drive, request, cmd, arg, RESPONSE_R1);
    return sd_unpack_r1(request, &r1);
}

static int sd_exec_acmd_buf(const int drive, struct sd_request *request, int cmd, unsigned int arg, enum sd_rsp_t rtype, unsigned short nob, unsigned short block_len, unsigned char *buffer)
{
    struct sd_response_r1 r1 = { 0 };
    int retval;

    sd_simple_cmd(drive, request, SD_APP_CMD, card[drive].rca, RESPONSE_R1);
    retval = sd_unpack_r1(request, &r1);
#ifdef FIIO_X5
    sd_debug_last_unpack[drive] = retval;
    sd_debug_last_status[drive] = r1.status;
#endif
    if (retval)
        return retval;

    if (!(r1.status & SD_R1_APP_CMD))
        return SD_ERROR_ACMD_REJECT;

    sd_send_cmd(drive, request, cmd, arg,
                nob, block_len, rtype, buffer);
    return request->result;
}

#define SD_INIT_DOING   0
#define SD_INIT_PASSED  1
#define SD_INIT_FAILED  2
static int sd_init_card_state(const int drive, struct sd_request *request)
{
    struct sd_response_r1 r1;
    struct sd_response_r3 r3;
    int retval, i, ocr = 0x40ff8000; /* Stock X5: SDHC plus 2.7-3.6v */

#ifdef HAVE_SDUC
    ocr |= 0x08000000; /* Add on SDUC */
#endif

    switch (request->cmd)
    {
        case SD_GO_IDLE_STATE: /* No response to parse */
            sd_simple_cmd(drive, request, SD_SEND_IF_COND, 0x1AA, RESPONSE_R7);
            break;

        case SD_SEND_IF_COND:
            retval = sd_unpack_r1(request, &r1);
//            if (retval)
//                return SD_INIT_FAILED;

            udelay(10000);
            retval = sd_exec_acmd_buf(drive, request, SD_APP_OP_COND, ocr,
                                      RESPONSE_R3, 0, 0, NULL);
            if (retval)
                return SD_INIT_FAILED;
            break;
        case SD_APP_OP_COND:
            retval = sd_unpack_r3(request, &r3);
            if (retval)
                return SD_INIT_FAILED;

            DEBUG("%d: read ocr value = 0x%08x", drive, r3.ocr);
            /* A floating response line is read as 0xffffffff. It has BUSY
             * set, but is not a possible OCR and must never advance to CMD2. */
            bool ocr_valid = (r3.ocr & 0x1e000000) == 0 &&
                             (r3.ocr & ocr & 0x00ff8000) != 0;
            if (ocr_valid)
                r3.ocr &= ~0x00007fff;
            if (ocr_valid)
                card[drive].ocr = r3.ocr;

            // XXX for SDUC, check that B27+B30 of OCR are set.
            if (!ocr_valid || !(r3.ocr & SD_CARD_BUSY || ocr == 0))
            {
                /* Re-issue AP_OP_COND */
                sleep(HZ / 50);
                retval = sd_exec_acmd_buf(drive, request, SD_APP_OP_COND, ocr,
                                          RESPONSE_R3, 0, 0, NULL);
                if (retval)
                    return SD_INIT_FAILED;
            }
            else
            {
                sd_simple_cmd(drive, request, SD_ALL_SEND_CID, 0, RESPONSE_R2);
            }
            break;
        case SD_ALL_SEND_CID:
            if (request->result)
                return SD_INIT_FAILED;

            for(i=0; i<4; i++)
                card[drive].cid[i] = ((request->response[1+i*4]<<24) | (request->response[2+i*4]<<16) |
                               (request->response[3+i*4]<< 8) | request->response[4+i*4]);

            logf("%d CID: %08lx%08lx%08lx%08lx", drive, card[drive].cid[0], card[drive].cid[1], card[drive].cid[2], card[drive].cid[3]);
            sd_simple_cmd(drive, request, SD_SEND_RELATIVE_ADDR, 0, RESPONSE_R6);
            break;

        case SD_SEND_RELATIVE_ADDR:
            retval = sd_unpack_r6(request, &r1, &card[drive].rca);
            DEBUG("sd_init_card_state: Get RCA from SD: 0x%04lx Status: %x", card[drive].rca, r1.status);
            card[drive].rca = card[drive].rca << 16;
            if (retval)
            {
                logf("sd_init_card_state: unable to SET_RELATIVE_ADDR error=%d",
                      retval);
                return SD_INIT_FAILED;
            }

            sd_simple_cmd(drive, request, SD_SEND_CSD, card[drive].rca, RESPONSE_R2);
            break;

        case SD_SEND_CSD:
            if (request->result)
                return SD_INIT_FAILED;
            for(i=0; i<4; i++)
                card[drive].csd[i] = ((request->response[1+i*4]<<24) | (request->response[2+i*4]<<16) |
                               (request->response[3+i*4]<< 8) | request->response[4+i*4]);

            sd_parse_csd(&card[drive]);

            logf("%d CSD: %08lx%08lx%08lx%08lx", drive, card[drive].csd[0], card[drive].csd[1], card[drive].csd[2], card[drive].csd[3]);

#if 0  // XXX SCR is not working yet
            retval = sd_exec_acmd_buf(drive, request, SD_SEND_SCR, 0,
                                      RESPONSE_R1,
                                      1, 8, &request->response[5]);
            if (!retval)
                retval = sd_unpack_r1(request, &r1);
            // XXX check retval?
            break;
        case SD_SEND_SCR:
//            if (request->result)
//                return SD_INIT_FAILED;
            for(i=0; i<2; i++)
                card[drive].scr[i] = ((request->buffer[0+i*4]<<24) | (request->buffer[1+i*4]<<16) |
                                      (request->buffer[2+i*4]<< 8) | request->buffer[3+i*4]);

            DEBUG("%d SCR: %08lx%08lx", drive, card[drive].scr[0], card[drive].scr[1]);

            use_sbc[drive] = card[drive].scr[0] & 2;
#endif

            logf("SD card %d is ready", drive);
            jz_sd_set_clock(drive, SD_CLOCK_FAST);
            return SD_INIT_PASSED;
        default:
            logf("sd_init_card_state: error!  Illegal last cmd %d", request->cmd);
            return SD_INIT_FAILED;
    }

    return SD_INIT_DOING;
}

static int sd_switch(const int drive, struct sd_request *request, int mode, int group,
              unsigned char value, unsigned char * resp)
{
    unsigned int arg;

    mode = !!mode;
    value &= 0xF;
    arg = (mode << 31 | 0x00FFFFFF);
    if (mode) {
        group--;
        arg &= ~(0xF << (group * 4));
        arg |= value << (group * 4);
    }
    sd_send_cmd(drive, request, SD_SWITCH_FUNC, arg, 1, 64, RESPONSE_R1, resp);

    return 0;
}

/*
 * Fetches and decodes switch information
 */
static int sd_read_switch(const int drive, struct sd_request *request)
{
    unsigned int status[64 / 4];

    memset((unsigned char *)status, 0, 64);
    sd_switch(drive, request, 0, 0, 1, (unsigned char*) status);

    if (((unsigned char *)status)[13] & 0x02)
        return 0;
    else
        return 1;
}

/*
 * Test if the card supports high-speed mode and, if so, switch to it.
 */
static int sd_switch_hs(const int drive, struct sd_request *request)
{
    unsigned int status[64 / 4];

    sd_switch(drive, request, 1, 1, 1, (unsigned char*) status);
    return 0;
}

static int sd_select_card(const int drive)
{
    struct sd_request request;
    struct sd_response_r1 r1;
    int retval;

    sd_simple_cmd(drive, &request, SD_SELECT_CARD, card[drive].rca,
               RESPONSE_R1B);
    retval = sd_unpack_r1(&request, &r1);
    if (retval)
        return retval;

    if (card[drive].sd2plus)
    {
        retval = sd_read_switch(drive, &request);
        if (!retval)
        {
            sd_switch_hs(drive, &request);
            jz_sd_set_clock(drive, SD_CLOCK_HIGH);
        }
    }

    bool sup_4bit = 1; //  XXX check against SCR

    if (sup_4bit) {
        retval = sd_exec_acmd(drive, &request, SD_SET_BUS_WIDTH, 2);
        if (retval)
            return retval;
        sd_enable_4bit_gpio(drive);
        use_4bit[drive] = 2;
        DEBUG("Use 4-bit bus width");
    }
    retval = sd_exec_acmd(drive, &request, SD_SET_CLR_CARD_DETECT, 0);
    if (retval)
        return retval;

    card[drive].initialized = 1;

    return 0;
}

static inline bool card_detect_target(const int drive)
{
    return (jz_sd_chkcard(drive) == 1);
}

static int __sd_init_device(const int drive)
{
    int retval = 0;
    bool detected;
    long deadline;
    struct sd_request init_req;

    /* Initialise card data as blank */
    memset(&card[drive], 0, sizeof(tCardInfo));

#ifdef FIIO_X5
    sd_debug_init_result[drive] = -99;
#endif

    use_4bit[drive] = 0;
    use_sbc[drive] = 0;
    active[drive] = 0;

    /* reset mmc/sd controller */
    jz_sd_hardware_init(drive);

    /* Don't bother if card isn't present */
    detected = card_detect_target(drive);
    logf("x5 sd=%d msc=%d detect=%d cd_pin=%d msccdr=%08lx",
         drive, MSC_CHN(drive), detected,
         __gpio_get_pin((drive == SD_SLOT_1) ? PIN_SD1_CD : PIN_SD2_CD),
         REG_CPM_MSCCDR);
    if (!detected)
    {
#ifdef FIIO_X5
        sd_debug_init_result[drive] = -2;
#endif
        return 0;
    }

    sd_simple_cmd(drive, &init_req, SD_GO_IDLE_STATE, 0, RESPONSE_NONE);
    udelay(1000);

    deadline = current_tick + HZ * 5;
    do {
       retval = sd_init_card_state(drive, &init_req);
    } while (TIME_BEFORE(current_tick, deadline) && (retval == SD_INIT_DOING));

    retval = (retval == SD_INIT_PASSED ? sd_select_card(drive) : -1);

#ifdef FIIO_X5
    sd_debug_init_result[drive] = retval;
#endif

    logf("x5 sd=%d result=%d initialized=%d blocks=%llu block_size=%lu",
         drive, retval, card[drive].initialized,
         (unsigned long long)card[drive].numblocks,
         (unsigned long)card[drive].blocksize);

    sd_stop_msc_clock(drive);

    return retval;
}

#ifdef FIIO_X5
void fiiox5_sd_debug_state(int drive, uint32_t *state)
{
    int channel = MSC_CHN(drive);

    state[0] = channel;
    state[1] = card_detect_target(drive);
    state[2] = card[drive].initialized;
    state[3] = sd_debug_init_result[drive];
    state[4] = sd_debug_last_cmd[drive];
    state[5] = sd_debug_last_result[drive];
    state[6] = (uint32_t)card[drive].numblocks;
    state[7] = REG_MSC_STAT(channel);
    state[8] = REG_MSC_IREG(channel);
    state[9] = REG_MSC_CMDAT(channel);
    state[10] = REG_MSC_CLKRT(channel);
    state[11] = REG_MSC_ARG(channel);
    state[12] = REG_CPM_MSCCDR;
    state[13] = REG_GPIO_PXFUN(drive == 0 ? 3 : 4);
    state[14] = REG_GPIO_PXSEL(drive == 0 ? 3 : 4);
    state[15] = REG_GPIO_PXDIR(drive == 0 ? 3 : 4);
    state[16] = sd_debug_last_response[drive][0];
    state[17] = sd_debug_last_response[drive][1];
    state[18] = sd_debug_last_response[drive][2];
    state[19] = sd_debug_last_response[drive][3];
    state[20] = sd_debug_last_response[drive][4];
    state[21] = sd_debug_last_unpack[drive];
    state[22] = sd_debug_last_status[drive];
    state[23] = sd_debug_bb_attempt;
    state[24] = sd_debug_bb_stage;
    state[25] = sd_debug_bb_cmd55 >> 32;
    state[26] = sd_debug_bb_cmd55;
    state[27] = sd_debug_bb_cmd41 >> 32;
    state[28] = sd_debug_bb_cmd41;
    state[29] = sd_debug_bb_ocr;
    state[30] = sd_debug_res_words[0];
    state[31] = sd_debug_res_words[1];
    state[32] = sd_debug_res_words[2];
    state[33] = REG_MSC_LPM(channel);
    state[34] = sd_debug_cmd_stat[drive];
    state[35] = sd_debug_cmd_ireg_before[drive];
    state[36] = sd_debug_cmd_ireg_after[drive];
}

void fiiox5_sd_debug_trace(uint32_t *state)
{
    memcpy(state, sd_debug_wire, sizeof(sd_debug_wire));
}

#define X5_MSC1_D0  (32 * 3 + 20)
#define X5_MSC1_CLK (32 * 3 + 24)
#define X5_MSC1_CMD (32 * 3 + 25)
#define X5_MSC0_D0  (32 * 4 + 20)
#define X5_MSC0_CLK (32 * 4 + 28)
#define X5_MSC0_CMD (32 * 4 + 29)

struct fiiox5_sd_bb_bus
{
    int port;
    int d0;
    int clk;
    int cmd;
    uint32_t mask;
};

static void fiiox5_sd_bb_clock(int clk)
{
    udelay(5);
    __gpio_set_pin(clk);
    udelay(5);
    __gpio_clear_pin(clk);
}

static void fiiox5_sd_bb_send(const struct fiiox5_sd_bb_bus *bus,
                              const unsigned char *packet)
{
    __gpio_as_output(bus->cmd);
    for (int byte = 0; byte < 6; ++byte)
    {
        for (unsigned int mask = 0x80; mask != 0; mask >>= 1)
        {
            if (packet[byte] & mask)
                __gpio_set_pin(bus->cmd);
            else
                __gpio_clear_pin(bus->cmd);
            fiiox5_sd_bb_clock(bus->clk);
        }
    }
    __gpio_set_pin(bus->cmd);
}

static void fiiox5_sd_bb_probe_bus(const struct fiiox5_sd_bb_bus *bus,
                                   uint32_t *state)
{
    static const unsigned char cmd0[6] =
        { 0x40, 0x00, 0x00, 0x00, 0x00, 0x95 };
    static const unsigned char cmd8[6] =
        { 0x48, 0x00, 0x00, 0x01, 0xaa, 0x87 };
    uint64_t response = 0;
    int response_bits = 0;
    int waited = 0;

    state[0] = REG_GPIO_PXPIN(bus->port) & bus->mask;
    __gpio_as_output(bus->clk);
    __gpio_as_output(bus->cmd);
    __gpio_as_input(bus->d0);
    __gpio_clear_pin(bus->clk);
    __gpio_set_pin(bus->cmd);
    __gpio_enable_pull(bus->cmd);
    __gpio_enable_pull(bus->d0);

    for (int clock = 0; clock < 80; ++clock)
        fiiox5_sd_bb_clock(bus->clk);
    fiiox5_sd_bb_send(bus, cmd0);
    for (int clock = 0; clock < 16; ++clock)
        fiiox5_sd_bb_clock(bus->clk);
    fiiox5_sd_bb_send(bus, cmd8);

    __gpio_as_input(bus->cmd);
    state[1] = __gpio_get_pin(bus->cmd);
    state[2] = __gpio_get_pin(bus->d0);
    for (waited = 0; waited < 128 && response_bits < 48; ++waited)
    {
        int bit;
        udelay(5);
        __gpio_set_pin(bus->clk);
        udelay(5);
        bit = __gpio_get_pin(bus->cmd);
        __gpio_clear_pin(bus->clk);

        if (response_bits == 0 && bit != 0)
            continue;
        response = (response << 1) | bit;
        ++response_bits;
    }
    for (int clock = 0; clock < 16; ++clock)
        fiiox5_sd_bb_clock(bus->clk);

    state[3] = response_bits;
    state[4] = waited;
    state[5] = (uint32_t)(response >> 32);
    state[6] = (uint32_t)response;
    state[7] = REG_GPIO_PXPIN(bus->port) & bus->mask;
}

void fiiox5_sd_bitbang_probe(uint32_t *state)
{
    static const struct fiiox5_sd_bb_bus msc1_pd =
        { 3, X5_MSC1_D0, X5_MSC1_CLK, X5_MSC1_CMD, 0x03f00000 };
    static const struct fiiox5_sd_bb_bus msc0_pe =
        { 4, X5_MSC0_D0, X5_MSC0_CLK, X5_MSC0_CMD, 0x30f00000 };

    mutex_lock(&sd_mtx[0]);
    mutex_lock(&sd_mtx[1]);
    sd_stop_msc_clock(0);
    sd_stop_msc_clock(1);

    fiiox5_sd_bb_probe_bus(&msc1_pd, state);
    sd_debug_bb_attempt = state[3];
    sd_debug_bb_stage = state[4];
    sd_debug_bb_cmd55 = ((uint64_t)state[5] << 32) | state[6];
    sd_debug_bb_cmd41 = 0;
    sd_debug_bb_ocr = (state[1] << 1) | state[2];
    fiiox5_sd_bb_probe_bus(&msc0_pe, state + 8);

    sd_init_gpio();
    __sd_init_device(0);
    mutex_unlock(&sd_mtx[1]);
    mutex_unlock(&sd_mtx[0]);
}
#endif

int sd_init(void)
{
    static bool inited = false;

#ifdef FIIO_X5
    if (!inited)
    {
        /* Stock firmware enables the common card supply/load switch on PF7
         * before either MSC service touches its controller. */
        fiiox5_sd_power_on();
        udelay(10000);
    }
#endif

    /* The RAM-only X5 image inherits a 576 MHz PLL with MSCCDR reset to
     * divide-by-one. Select the SoC's 24 MHz SD parent before CLKRT is used;
     * otherwise its three-bit divider wraps and card init runs far too fast.
     * The preserved controller probe returned valid CMD8/CMD55 responses at
     * this computed parent (MSCCDR=0x80000017 with the stock 576 MHz PLL). */
    __cpm_select_msc_clk(1);
    sd_init_gpio();     /* init GPIO */

#if SD_DMA_ENABLE
    __dmac_channel_enable_clk(DMA_SD_RX_CHANNEL(SD_SLOT_1));
    __dmac_channel_enable_clk(DMA_SD_RX_CHANNEL(SD_SLOT_2));
    __dmac_channel_enable_clk(DMA_SD_TX_CHANNEL(SD_SLOT_1));
    __dmac_channel_enable_clk(DMA_SD_TX_CHANNEL(SD_SLOT_2));
#endif

    if(!inited)
    {
#ifdef FIIO_X5
        __cpm_stop_msc2();   /* X5 PB24/PB26 slots use MSC1/MSC0. */
#else
        __cpm_stop_msc0();   /* xDuoo slots use MSC2 and MSC1. */
#endif

#if SD_DMA_INTERRUPT || SD_INTERRUPT
        semaphore_init(&sd_wakeup[SD_SLOT_1], 1, 0);
        semaphore_init(&sd_wakeup[SD_SLOT_2], 1, 0);
#endif
        mutex_init(&sd_mtx[SD_SLOT_1]);
        mutex_init(&sd_mtx[SD_SLOT_2]);

#if SD_INTERRUPT
        system_enable_irq(IRQ_MSC2);
        system_enable_irq(IRQ_MSC1);
#endif

#if SD_DMA_ENABLE && SD_DMA_INTERRUPT
        system_enable_irq(DMA_IRQ(DMA_SD_RX_CHANNEL(SD_SLOT_1)));
        system_enable_irq(DMA_IRQ(DMA_SD_RX_CHANNEL(SD_SLOT_2)));
        system_enable_irq(DMA_IRQ(DMA_SD_TX_CHANNEL(SD_SLOT_1)));
        system_enable_irq(DMA_IRQ(DMA_SD_TX_CHANNEL(SD_SLOT_2)));
#endif

        inited = true;
    }

    for (int drive = 0; drive < SD_SLOTS; drive++) {
        mutex_lock(&sd_mtx[drive]);
        __sd_init_device(drive);
        mutex_unlock(&sd_mtx[drive]);
    }

    return 0;
}

tCardInfo* card_get_info_target(const int drive)
{
    return &card[drive];
}

static inline void sd_start_transfer(const int drive)
{
    mutex_lock(&sd_mtx[drive]);
    sd_start_msc_clock(drive);

    active[drive] = 1;
    led(active[SD_SLOT_1] || active[SD_SLOT_2]);
}

static inline void sd_stop_transfer(const int drive)
{
    active[drive] = 0;
    led(active[SD_SLOT_1] || active[SD_SLOT_2]);

    sd_stop_msc_clock(drive);
    mutex_unlock(&sd_mtx[drive]);
}

int sd_transfer_sectors(IF_MD(const int drive,) sector_t start, int count, void* buf, bool write)
{
    struct sd_request request;
    struct sd_response_r1 r1;
    int retval = -1;
#ifndef HAVE_MULTIDRIVE
    const int drive = 0;
#endif

    sd_start_transfer(drive);

    if (!card_detect_target(drive) || count < 1)
        goto err;

    if (card[drive].initialized == 0 && __sd_init_device(drive) != 0)
        goto err;

    if ((start + count) > card[drive].numblocks)
        goto err;

    sd_simple_cmd(drive, &request, SD_SEND_STATUS, card[drive].rca, RESPONSE_R1);
    if ((retval = sd_unpack_r1(&request, &r1)))
        goto err;

    sd_simple_cmd(drive, &request, SD_SET_BLOCKLEN, SD_BLOCK_SIZE, RESPONSE_R1);
    if ((retval = sd_unpack_r1(&request, &r1)))
        goto err;

    if (use_sbc[drive] && count > 1) {
        sd_simple_cmd(drive, &request, SD_SET_BLOCK_COUNT, count, RESPONSE_R1);
        if ((retval = sd_unpack_r1(&request, &r1)))
            goto err;
    }

#ifdef STORAGE_64BIT_SECTOR
    // XXX check card[drive].ocr, b27+b30 == 11
    if (card[drive].numblocks > 0xffffffffULL) {
        uint32_t upper = start >> 32;
        sd_simple_cmd(drive, &request, SD_UC_ADDRESS_EXTENSION, upper, RESPONSE_R1);
        if ((retval = sd_unpack_r1(&request, &r1)))
            goto err;
    }
#endif

    sd_send_cmd(drive, &request,
                (count > 1) ?
                (write ? SD_WRITE_MULTIPLE_BLOCK : SD_READ_MULTIPLE_BLOCK) :
                (write ? SD_WRITE_BLOCK : SD_READ_SINGLE_BLOCK),
                card[drive].sd2plus ? start : (start * SD_BLOCK_SIZE),
                count, SD_BLOCK_SIZE, RESPONSE_R1, buf);
    retval = sd_unpack_r1(&request, &r1);

    if (retval || (!use_sbc[drive] && count > 1)) {
        sd_simple_cmd(drive, &request, SD_STOP_TRANSMISSION, 0, RESPONSE_R1B);
        retval = sd_unpack_r1(&request, &r1);
        if (!write && retval == SD_ERROR_OUT_OF_RANGE)
            retval = 0;
    }

err:
    last_disk_activity = current_tick;
    sd_stop_transfer(drive);

    return retval;
}

int sd_read_sectors(IF_MD(int drive,) sector_t start, int count, void* buf)
{
  return sd_transfer_sectors(IF_MD(drive,) start, count, buf, false);
}

int sd_write_sectors(IF_MD(int drive,) sector_t start, int count, const void* buf)
{
  return sd_transfer_sectors(IF_MD(drive,) start, count, (void*)buf, true);
}

long sd_last_disk_activity(void)
{
    return last_disk_activity;
}

int sd_spinup_time(void)
{
    return 0;
}

void sd_enable(bool on)
{
    (void)on;
}

bool sd_disk_is_active(void)
{
    return false;
}

int sd_soft_reset(void)
{
    return 0;
}

#ifdef HAVE_HOTSWAP
bool sd_removable(IF_MD_NONVOID(const int drive))
{
#ifdef HAVE_MULTIDRIVE
     (void)drive;
#endif
    return true;
}

static int sd_oneshot_callback(struct timeout *tmo)
{
    int slot = (int) tmo->data;
    int state = card_detect_target(slot);

    /* This is called only if the state was stable for 300ms - check state
     * and post appropriate event. */
    queue_broadcast(state ? SYS_HOTSWAP_INSERTED : SYS_HOTSWAP_EXTRACTED,
                    sd_drive_nr + slot);

    sd_gpio_setup_irq(slot, state);

    return 0;
}

/* called on insertion/removal interrupt */
void GPIO_SD1_CD(void)
{
    static struct timeout sd1_oneshot;
    timeout_register(&sd1_oneshot, sd_oneshot_callback, (3*HZ/10), SD_SLOT_1);
}

void GPIO_SD2_CD(void)
{
    static struct timeout sd2_oneshot;
    timeout_register(&sd2_oneshot, sd_oneshot_callback, (3*HZ/10), SD_SLOT_2);
}

bool sd_present(IF_MD_NONVOID(const int drive))
{
#ifndef HAVE_MULTIDRIVE
    const int drive = 0;
#endif
    return card_detect_target(drive);
}
#endif

#ifdef CONFIG_STORAGE_MULTI
int sd_num_drives(int first_drive)
{
    sd_drive_nr = first_drive;
    return SD_SLOTS;
}
#endif /* CONFIG_STORAGE_MULTI */

int sd_event(long id, intptr_t data)
{
    int rc = 0;

    switch (id)
    {
#ifdef HAVE_HOTSWAP
    case SYS_HOTSWAP_INSERTED:
    case SYS_HOTSWAP_EXTRACTED:
        /* Force card init for new card, re-init for re-inserted one or
         * clear if the last attempt to init failed with an error. */
        mutex_lock(&sd_mtx[data]); /* lock-out card activity */
        card[data].initialized = 0;
	if (id == SYS_HOTSWAP_INSERTED)
            __sd_init_device(data);
        mutex_unlock(&sd_mtx[data]);
        break;
#endif /* HAVE_HOTSWAP */
    default:
        rc = storage_event_default_handler(id, data, last_disk_activity,
                                           STORAGE_SD_BIT);
        break;
    }

    return rc;
}

#ifdef FIIO_X5
/* For another start of the player: nobody uses the cards any more */
void fiiox5_sd_hold(void)
{
    mutex_lock(&sd_mtx[SD_SLOT_1]);
    mutex_lock(&sd_mtx[SD_SLOT_2]);
}

/* After that, with interrupts off: both cards lose their
 * supply, and no pin feeds them meanwhile. Whoever comes next switches it on. */
void fiiox5_sd_quiet(void)
{
    static const unsigned int gate[] = { CLKGR0_MSC0, CLKGR0_MSC1 };

    for (unsigned int n = 0; n < ARRAYLEN(gate); n++)
    {
        if (REG_CPM_CLKGR0 & gate[n])
            continue;
        REG_MSC_STRPCL(n) = MSC_STRPCL_CLOCK_CONTROL_STOP;
        for (int i = 0; i < 1000 && (REG_MSC_STAT(n) & MSC_STAT_CLK_EN); i++)
            udelay(10);
    }
    REG_GPIO_PXDIRC(3) = 0x03f00000;
    REG_GPIO_PXPES(3)  = 0x03f00000;
    REG_GPIO_PXSELC(3) = 0x03f00000;
    REG_GPIO_PXFUNC(3) = 0x03f00000;
    REG_GPIO_PXDIRC(4) = 0x30f00000;
    REG_GPIO_PXPES(4)  = 0x30f00000;
    REG_GPIO_PXSELC(4) = 0x30f00000;
    REG_GPIO_PXFUNC(4) = 0x30f00000;
    REG_GPIO_PXDATC(FIIO_X5_SD_POWER_PORT) = FIIO_X5_SD_POWER_MASK;
    mdelay(100);
}
#endif
