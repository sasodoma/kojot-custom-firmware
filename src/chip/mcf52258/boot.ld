/* Kojot bootloader: flash 0x0000-0x3FFF, no initialized data. */
ENTRY(_start)

SECTIONS
{
    .vectors 0x00000000 : { KEEP(*(.vectors)) }
    .cfmconfig 0x00000400 : { KEEP(*(.cfmconfig)) }
    /* 0x418-0x43F: per-unit data (MAC at 0x420), filled in from the stock
     * flash backup by tools/put-unit-data.py */
    .unitdata 0x00000418 (NOLOAD) : { . = 0x28; }
    .text 0x00000440 : {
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
    ASSERT(__boot_end <= 0x4000, "bootloader too large")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
