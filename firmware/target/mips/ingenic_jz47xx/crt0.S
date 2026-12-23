/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2008 by Maurus Cuelenaere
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

/*
 * init.S
 *
 * Initialization code for JzRISC.
 *
 * Author: Seeger Chin
 * e-mail: seeger.chin@gmail.com
 *
 * Copyright (C) 2006 Ingenic Semiconductor Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 */

#include "config.h"
#include "mips.h"

    .text

    .extern system_early_init
    .extern main
    .global _start

#ifdef FIIO_X5_DIAGNOSTICS
    .macro X5_DIAG_MARK value
    li      t4, 0xf4003fe0
    li      t5, 0x58355452
    sw      t5, 0(t4)
    li      t5, \value
    sw      t5, 4(t4)
    nor     t5, t5, zero
    sw      t5, 8(t4)
    sync
    .endm
    .macro X5_DIAG_BEACON stage
    li      t4, 0xf4003fc0
    lw      t5, 0(t4)
    li      t6, (0xb0000000 + \stage)
    bne     t5, t6, .Lx5_beacon_skip_\@
    nop
    li      t4, 0x82000000
    jr      t4
    nop
.Lx5_beacon_skip_\@:
    .endm
#else
    .macro X5_DIAG_MARK value
    .endm
    .macro X5_DIAG_BEACON stage
    .endm
#endif

    .section .startup.text,"ax",%progbits
    .set    push
    .set    mips32
    .set    noreorder
    .set    noat

#ifdef BOOTLOADER
#ifndef XDUOO_X3
    /* These will get filled in by scramble */
    .word 0 /* Empty    */
    .word 0 /* Filesize */

    /* Relocate bootloader */
    la     t0, (_loadaddress-0xE00000)
    la     t1, _loadaddress
    la     t2, _bootend
_relocate_loop:
    lw     t3, 0(t0)
    addiu  t1, 4
    addiu  t0, 4
    bne    t1, t2, _relocate_loop
    sw     t3, -4(t1)
#endif
#endif

_start:
    X5_DIAG_MARK 0x58350080
    X5_DIAG_BEACON 0
    la      ra, _start
    /*
      ----------------------------------------------------
       Init CP0 registers.
      ----------------------------------------------------
    */
    mtc0    zero, C0_WATCHLO
    mtc0    zero, C0_WATCHHI

    li      t0, (M_StatusBEV  | M_StatusIM7 | M_StatusIM6 \
                | M_StatusIM5 | M_StatusIM4 | M_StatusIM3 \
                | M_StatusIM2 | M_StatusERL)
             /*
                 BEV = Enable Boot Exception Vectors
                 IMx = Interrupt mask
                 ERL = Denotes error level
             */
    mtc0    t0, C0_STATUS

    li      t0, M_CauseIV
    mtc0    t0, C0_CAUSE
#ifdef FIIO_X5
    /* hwstub leaves EBase pointing at its TCSM handlers. Rockbox installs its
     * vectors at IRAM base and must own exceptions before the tick starts. */
    li      t0, 0x80000000
    mtc0    t0, $15, 1
    ssnop
#endif
    X5_DIAG_MARK 0x58350081
    X5_DIAG_BEACON 1

    /*
      ----------------------------------------------------
       Init caches, assumes a 4way*128set*32byte I/D cache
      ----------------------------------------------------
    */
    li      t0, 3            # enable cache for kseg0 accesses
    mtc0    t0, C0_CONFIG    # CONFIG reg
    la      t0, 0x80000000   # an idx op should use an unmappable address
    ori     t1, t0, 0x4000   # 16kB cache
    mtc0    zero, C0_TAGLO   # TAGLO reg
    mtc0    zero, C0_TAGHI   # TAGHI reg

_cache_loop:
    cache   0x8, 0(t0)       # index store icache tag
    cache   0x9, 0(t0)       # index store dcache tag
    addiu   t0, t0, 0x20     # 32 bytes per cache line
    bne     t0, t1, _cache_loop
    ssnop

    /*
      ----------------------------------------------------
       Invalidate BTB
      ----------------------------------------------------
    */
    mfc0    t0, C0_CONFIG
    ssnop
    ori     t0, 2
    mtc0    t0, C0_CONFIG
    ssnop
    X5_DIAG_MARK 0x58350082
    X5_DIAG_BEACON 2

    /*
      ----------------------------------------------------
       Copy IRAM section
        * copy IRAM first before BSS gets cleared, as both
          have the same address
      ----------------------------------------------------
    */
    la     t0, _iramcopy
    la     t1, _iramstart
    la     t2, _iramend
_iram_loop:
    lw     t3, 0(t0)
    addiu  t1, 4
    addiu  t0, 4
    bne    t1, t2, _iram_loop
    sw     t3, -4(t1)
    X5_DIAG_MARK 0x58350083
    X5_DIAG_BEACON 3

#ifdef HAVE_INIT_ATTR
    /* Copy init code */
    la      t0, _initcopy
    la      t1, _initstart
    la      t2, _initend
_init_loop:
    lw     t3, 0(t0)
    addiu  t1, 4
    addiu  t0, 4
    bne    t1, t2, _init_loop
    sw     t3, -4(t1)
    X5_DIAG_MARK 0x58350084
    X5_DIAG_BEACON 4
#endif

    /*
      ----------------------------------------------------
       Clear BSS section
      ----------------------------------------------------
    */
    la     t0, _edata
    la     t1, _end
_bss_loop:
    addiu  t0, 4
    bne    t0, t1, _bss_loop
    sw     zero, -4(t0)
    X5_DIAG_MARK 0x58350085
    X5_DIAG_BEACON 5

    /*
      ----------------------------------------------------
       Set up stack
      ----------------------------------------------------
    */
    la      sp, stackend
    la      t0, stackbegin
    li      t2, 0xDEADBEEF

_stack_loop:
    addiu   t0, 4
    bne     t0, sp, _stack_loop
    sw      t2, -4(t0)
    X5_DIAG_MARK 0x58350086
    X5_DIAG_BEACON 6

    /*
      ----------------------------------------------------
       Set up interrupt stack
      ----------------------------------------------------
    */
    la     k0, _irqstackend
    la     t0, _irqstackbegin

_irq_stack_loop:
    addiu  t0, 4
    bne    t0, k0, _irq_stack_loop
    sw     t2, -4(t0)
    X5_DIAG_MARK 0x58350087
    X5_DIAG_BEACON 7

    /*
      ----------------------------------------------------
       Jump to C code
      ----------------------------------------------------
    */
    jal     system_early_init  /* Init clocks etc first */
    ssnop
    X5_DIAG_BEACON 8
    j       main
    move    ra, zero     /* init backtrace root */

    .set pop
