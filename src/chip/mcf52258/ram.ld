/* MCF52258: whole image loaded into SRAM over BDM, flash untouched.
 * Load the .bin at 0x20000000, set PC = 0x20000400, then go. */
MEMORY
{
    SRAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 0xFF00
}

ENTRY(_start)

SECTIONS
{
    .vectors 0x20000000 : { KEEP(*(.vectors)) } > SRAM
    .text 0x20000400 : {
        KEEP(*(.text.start))
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > SRAM

    .data : {
        __data_start = .;
        *(.data .data.* .ramfunc)
        . = ALIGN(4);
        __data_end = .;
    } > SRAM
    __data_load = LOADADDR(.data);

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > SRAM

    ASSERT(__bss_end <= 0x2000F400, "RAM image too large: leave room for the stack")
    __stack_top = 0x2000FF00;
    __status_block = 0x2000FF00;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
