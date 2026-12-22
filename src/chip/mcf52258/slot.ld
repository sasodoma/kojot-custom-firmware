/*
 * Firmware linked for one flash slot (SLOT_BASE comes from the Makefile
 * via --defsym). The vector table is copied to SRAM 0x20000000 at start
 * (the ColdFire VBR must be 1 MB aligned), so .data starts after it.
 */
ENTRY(_start)

SECTIONS
{
    .apphdr SLOT_BASE : { KEEP(*(.apphdr)) . = 0x40; }
    .vectors SLOT_BASE + 0x40 : { KEEP(*(.vectors)) }
    .text SLOT_BASE + 0x440 : {
        KEEP(*(.text.start))
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
        __text_end = .;
    }

    /* .data also holds the flash-programming routine (.ramfunc) */
    .data 0x20000400 : AT(__text_end) {
        __data_start = .;
        *(.data .data.* .ramfunc)
        . = ALIGN(4);
        __data_end = .;
    }
    __data_load = LOADADDR(.data);
    __image_end = __data_load + SIZEOF(.data);

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(4);
        __bss_end = .;
    }

    ASSERT(__image_end <= SLOT_BASE + 0x20000 - 16, "firmware too large for a slot")
    ASSERT(__bss_end <= 0x2000E000, "RAM too full: leave at least 7.75 KB for the stack")
    __stack_top = 0x2000FF00;
    __status_block = 0x2000FF00;
    __vectors_ram = 0x20000000;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
