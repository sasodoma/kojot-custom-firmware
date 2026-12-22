/*
 * One-time installer that the STOCK bootloader writes to flash 0x2000 (the
 * stock firmware's place) from a stock-format TFTP upgrade image. The stub
 * at 0x2000 copies the installer into SRAM and runs it there, because it
 * rewrites all of flash including itself. See inst/inst.c.
 */
ENTRY(_entry)

SECTIONS
{
    .vectors 0x2000 : {
        LONG(0x2000F000)            /* SP, read by the stock bootloader */
        LONG(_entry)                /* PC */
        KEEP(*(.stub))
        . = ALIGN(4);
        __flash_end = .;
    }

    .text 0x20000400 : AT(__flash_end) {
        __ram_start = .;
        *(.text .text.*)
        *(.rodata .rodata.*)
        *(.data .data.*)
        . = ALIGN(4);
        __ram_end = .;
    }
    __ram_load = LOADADDR(.text);
    __inst_end = __ram_load + SIZEOF(.text);

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(4);
        __bss_end = .;
    }

    ASSERT(__inst_end <= 0x24000, "installer overlaps the payload at 0x24000")
    ASSERT(__bss_end <= 0x2000E000, "installer RAM too full")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
