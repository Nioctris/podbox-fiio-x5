OUTPUT_ARCH(mips)
ENTRY(main)

SECTIONS
{
    . = 0x80001000;
    .text : {
        KEEP(*(.text.start))
        *(.text*)
    }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    . = ALIGN(16);
    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        __bss_end = .;
    }
    __loader_end = .;
    ASSERT(__loader_end <= 0x80004000,
           "factory loader exceeds reserved 0x80001000..0x80003fff prefix")
    /DISCARD/ : { *(.comment*) *(.note*) *(.reginfo*) *(.MIPS.abiflags*) }
}
