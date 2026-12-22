/* Kojot bootloader for the MCF51CN128: flash 0x000-0xFFF, no initialized data. */
ENTRY(_start)

SECTIONS
{
    .vectors 0x00000000 : { KEEP(*(.vectors)) }
    /* 0x3E0-0x3FF unit data + trim and 0x400-0x40F flash config field
     * stay erased in the image (see boot.S) */
    .text 0x00000410 : {
        KEEP(*(.text.start))
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
        __boot_end = .;
    }
    .data : { *(.data .data.*) }
    .bss (NOLOAD) : { *(.bss .bss.* COMMON) }
    ASSERT(SIZEOF(.data) == 0, "bootloader must not have initialized data")
    ASSERT(SIZEOF(.bss) == 0, "bootloader must not have bss")
    ASSERT(SIZEOF(.vectors) <= 0x100, "bootloader vectors too large")
    ASSERT(__boot_end <= 0x1000, "bootloader too large")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
