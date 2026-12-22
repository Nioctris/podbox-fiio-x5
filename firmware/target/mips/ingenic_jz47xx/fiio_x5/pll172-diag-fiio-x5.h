/***************************************************************************
 * One-shot Dev-only PLL1-172 MCLK-with-BCLK-stopped diagnostic for X5.
 ****************************************************************************/
#ifndef PLL172_DIAG_FIIO_X5_H
#define PLL172_DIAG_FIIO_X5_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef FIIO_X5_PLL172_DIAGNOSTIC
bool fiiox5_pll172_diag_arm(unsigned long *token, unsigned long *error);
bool fiiox5_pll172_diag_go(unsigned long token, unsigned long *error);
void fiiox5_pll172_diag_status(char *buffer, size_t size);
bool fiiox5_pll172_diag_record(unsigned int offset, uint32_t *words,
                                unsigned int count);
bool fiiox5_pll172_diag_active(void);
bool fiiox5_pll172_diag_reserved(void);
void fiiox5_pll172_diag_usb_reset(void);
#ifdef FIIO_X5_PLL172_RECORD_ONLY
bool fiiox5_pll172_diag_record_selftest(void);
#endif
#endif

#endif
