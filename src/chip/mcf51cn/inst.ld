/*
 * F28 one-time installer. The STOCK F28 bootloader copies a stock-format
 * TFTP upgrade image to internal flash 0x1800-0x1FFFF (fixed address), checks
 * its CRC-8 and starts it through the SP/PC words at 0x1800/0x1804. The stub
 * copies the installer into RAM and runs it there, because it rewrites
 * flash 0x0000-0xFFFF including itself. See inst/inst-f28.c.
 */
ENTRY(_entry)

SECTIONS
{
    .vectors 0x1800 : {
        LONG(0x00805E00)            /* SP, read by the stock bootloader */
        LONG(_entry)                /* PC */
        KEEP(*(.stub))
        . = ALIGN(4);
        __flash_end = .;
    }

    .text 0x00800800 : AT(__flash_end) {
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

    ASSERT(__inst_end <= 0xE000, "installer overlaps the descriptor at 0xE000")
    ASSERT(__bss_end <= 0x805000, "installer RAM too full (stack needs 4 KB)")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
