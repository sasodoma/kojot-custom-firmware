/*
 * MCF51CN128 firmware linked for one flash slot (SLOT_BASE comes from the
 * Makefile via --defsym). RAM 0x800000-0x805FFF:
 *   0x800000  vector table copy (128 vectors; the VBR must be 1 MB aligned)
 *   0x800200  .data (incl. the flash routine), .bss
 *   ...       stack, growing down from 0x805F00
 *   0x805F00  status block (sys.h), 0x805FE0 boot info (fwimg.h)
 */
ENTRY(_start)

SECTIONS
{
    .apphdr SLOT_BASE : { KEEP(*(.apphdr)) . = 0x40; }
    .vectors SLOT_BASE + 0x40 : { KEEP(*(.vectors)) }
    .text SLOT_BASE + 0x240 : {
        KEEP(*(.text.start))
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
        __text_end = .;
    }

    .data 0x00800200 : AT(__text_end) {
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

    ASSERT(SIZEOF(.vectors) == 0x200, "vector table must be 128 entries")
    ASSERT(__image_end <= SLOT_BASE + 0xF000 - 16, "firmware too large for a slot")
    ASSERT(__bss_end <= 0x00804700, "RAM too full: leave 6 KB for the stack (longest call chain: 1.3 KB)")
    __stack_top = 0x00805F00;
    __status_block = 0x00805F00;
    __vectors_ram = 0x00800000;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
