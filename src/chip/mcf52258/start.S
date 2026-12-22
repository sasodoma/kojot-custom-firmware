/*
 * Vectors and C runtime startup for the Kojot switch firmware (MCF52258).
 * Flash builds run from a slot behind the bootloader (boot/), which owns
 * the reset vector and the flash configuration field.
 */

/* movec encodings written as raw words so any GAS version accepts them */
#define MOVEC_D0(creg)  .word 0x4E7B, (creg)
#define CREG_VBR        0x0801
#define CREG_FLASHBAR   0x0C04
#define CREG_RAMBAR     0x0C05

        .section .vectors, "ax"
        .global _vectors
_vectors:
        .long   __stack_top             /* 0: initial SP */
        .long   _start                  /* 1: initial PC */
        .rept   254
        .long   _exc_entry              /* everything else -> dump and halt */
        .endr


        .section .note.GNU-stack, "", @progbits
        .section .text.start, "ax"
        .global _start
_start:
        move.w  #0x2700, %sr            /* supervisor, interrupts masked */

        /* RAMBAR: SRAM at 0x20000000, valid, not write-protected */
        move.l  #0x20000021, %d0
        MOVEC_D0(CREG_RAMBAR)

        /* FLASHBAR: flash at 0, valid (same value as Freescale's init) */
        move.l  #0x00000061, %d0
        MOVEC_D0(CREG_FLASHBAR)

        /* IPSBAR at 0x40000000, valid (this is also the reset value) */
        move.l  #0x40000001, %d0
        move.l  %d0, 0x40000000

        lea     __stack_top, %sp

#ifdef SLOT_BUILD
        /* The VBR must be 1 MB aligned, so copy the vector table from the
         * slot to the start of SRAM and point the VBR there. */
        lea     _vectors, %a0
        lea     __vectors_ram, %a1
        move.l  #256, %d1
0:      move.l  (%a0)+, (%a1)+
        subq.l  #1, %d1
        bne.s   0b
        move.l  #__vectors_ram, %d0
#else
        /* RAM build: the image itself starts with the vector table */
        move.l  #_vectors, %d0
#endif
        MOVEC_D0(CREG_VBR)

        /* copy .data from its load address (no-op in the RAM build) */
        lea     __data_load, %a0
        lea     __data_start, %a1
        lea     __data_end, %a2
1:      cmp.l   %a2, %a1
        bcc.s   2f
        move.l  (%a0)+, (%a1)+
        bra.s   1b
2:
        /* zero .bss */
        lea     __bss_start, %a1
        lea     __bss_end, %a2
        moveq   #0, %d0
3:      cmp.l   %a2, %a1
        bcc.s   4f
        move.l  %d0, (%a1)+
        bra.s   3b
4:
        jsr     main
5:      bra.s   5b

/*
 * Common exception entry: pass a pointer to the exception frame
 * (format/vector/SR word, then PC) and the saved registers to C.
 */
        .global _exc_entry
_exc_entry:
        move.w  #0x2700, %sr
        lea     -60(%sp), %sp
        movem.l %d0-%d7/%a0-%a6, (%sp)
        move.l  %sp, %a0
        pea     60(%a0)                 /* -> exception frame */
        move.l  %a0, -(%sp)             /* -> saved regs d0..a6 */
        jsr     exception_handler
6:      bra.s   6b
