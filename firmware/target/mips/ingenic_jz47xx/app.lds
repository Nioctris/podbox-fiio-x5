#define __ASSEMBLER__
#include "config.h"
#include "cpu.h"

OUTPUT_FORMAT("elf32-littlemips")
OUTPUT_ARCH(MIPS)
ENTRY(_start)
STARTUP(target/mips/ingenic_jz47xx/crt0.o)
INPUT(target/mips/exception-mips.o)
INPUT(target/mips/system-mips.o)

#define IRAMORIG      0x80000000
#define IRAMSIZE      0x4000
#define DRAMORIG      (IRAMORIG + IRAMSIZE)
#define DRAMSIZE      (MEMORYSIZE * 0x100000 - IRAMSIZE)

/* End of the audio buffer, where the codec buffer starts */
#define ENDAUDIOADDR  (DRAMORIG + DRAMSIZE - PLUGIN_BUFFER_SIZE - CODEC_SIZE)

/* The X5 recovery hwstub is parked at 0x82000000. Keep the single-region
 * buflib allocator below a guard page so playback cannot overwrite it. */
#ifdef FIIO_X5
#define AUDIOBUFEND    0x81fff000
#else
#define AUDIOBUFEND    ENDAUDIOADDR
#endif

/* Where the codec buffer ends, and the plugin buffer starts */
#define ENDCODECADDR  (ENDAUDIOADDR + CODEC_SIZE)

/* Place init code in the codec buffer */
#define INITBASE   ENDAUDIOADDR
#define INITSIZE   CODEC_SIZE

MEMORY
{
   DRAM : ORIGIN = DRAMORIG, LENGTH = DRAMSIZE
   IRAM : ORIGIN = IRAMORIG, LENGTH = IRAMSIZE
   INIT : ORIGIN = INITBASE, LENGTH = INITSIZE
}

SECTIONS
{
    . = DRAMORIG;

    .startup :
    {
        loadaddress = .;
        _loadaddress = .;
        *(.startup.text);
    } > DRAM

    .text :
    {
        *(.text*);
#ifndef HAVE_INIT_ATTR
        *(.init*);
#endif
    } > DRAM

    . = ALIGN(4);

    .rodata :
    {
        *(.rodata*);
    } > DRAM

    . = ALIGN(4);

    .data :
    {
        *(.data*);
        *(.sdata*);
    } > DRAM

    /* Set the load address of .iram at the same address as .bss
     * so RAM won't be wasted as .iram in the end will get copied
     * to IRAM. */
    .iram IRAMORIG: AT (_edata)
    {
        _iramstart = .;
        KEEP(*(.vectors.1));
        . = 0x100;
        KEEP(*(.vectors.2));
        . = 0x180;
        KEEP(*(.vectors.3));
        . = 0x200;
        KEEP(*(.vectors.4));
        KEEP(*(.vectors));

        *(.icode*);
        *(.irodata);
        *(.idata);
        KEEP(*(.vectors))
        *(.vectors);
        _iramend = .;
    } > IRAM
    _iramcopy = LOADADDR(.iram);

#ifdef HAVE_INIT_ATTR
    .init :
    {
        _initstart = .;
        *(.init*);
        _initend = .;
    } > INIT AT> DRAM
    _initcopy = LOADADDR(.init);
#endif

    . = ALIGN(4);

    .stack (NOLOAD):
    {
         *(.stack);
#ifndef FIIO_X5
         stackbegin = .;
         . += 0x1d00;
         stackend = .;
#endif
         _irqstackbegin = .;
         . += 0x400;
         _irqstackend = .;
    } > IRAM

    .bss (NOLOAD):
    {
         _edata = .;
         *(.sbss*);
         *(.bss*);
         *(.ibss*); /* Don't put this in IRAM as there's not enough space */
         *(COMMON);
         *(.scommon*);
         _end = .;
    } > DRAM

#ifdef FIIO_X5
    /* PodBox's main thread needs more than what is left of the IRAM */
    .mainstack (NOLOAD):
    {
         . = ALIGN(16);
         stackbegin = .;
         . += 0x4000;
         stackend = .;
    } > DRAM
#endif

    .audiobuf :
    {
        . = ALIGN(4);
        audiobuffer = .;
    } > DRAM

    audiobufend = AUDIOBUFEND;
    codecbuf = ENDAUDIOADDR;
    pluginbuf = ENDCODECADDR;

#ifdef FIIO_X5
    ASSERT(_end <= AUDIOBUFEND,
           "FiiO X5 image overlaps protected recovery memory")
#endif

    /DISCARD/ :
    {
        *(.MIPS.abiflags);
        *(.eh_frame);
        *(.rel.dyn);
    }
}

#if defined(HAVE_NOCROSSREFS_TO) && defined(HAVE_INIT_ATTR)
/* Prevent accidental references to the .init section from other sections */
NOCROSSREFS_TO(.init .text .iram);
#endif
