/*
 * Vectors and C runtime startup for the Kojot firmware on the MCF51CN128
 * (ColdFire V1). The firmware runs from a flash slot behind the bootloader
 * (boot.S), which owns the reset vector and the flash configuration field.
 */

#define MOVEC_D0(creg)  .word 0x4E7B, (creg)
#define CREG_VBR        0x0801
#define CREG_CPUCR      0x0802

        .section .vectors, "ax"
        .global _vectors
_vectors:
        .long   __stack_top             /* 0: initial SP */
        .long   _start                  /* 1: initial PC */
        .rept   126
        .long   _exc_entry              /* everything else -> report and restart */
        .endr


        .section .note.GNU-stack, "", @progbits
        .section .text.start, "ax"
        .global _start
_start:
        move.w  #0x2700, %sr            /* supervisor, interrupts masked */

        /* CPUCR: ARD | IRD. Address errors and illegal opcodes raise
         * exceptions (reported by exception_handler) instead of silently
         * resetting the MCU. sys_reset() clears this again. */
        move.l  #0xC0000000, %d0
        MOVEC_D0(CREG_CPUCR)

        lea     __stack_top, %sp

        /* The VBR must be 1 MB aligned: copy the vector table from the
         * slot to the start of RAM (0x800000) and point the VBR there. */
        lea     _vectors, %a0
        lea     __vectors_ram, %a1
        move.l  #128, %d1
0:      move.l  (%a0)+, (%a1)+
        subq.l  #1, %d1
        bne.s   0b
        move.l  #__vectors_ram, %d0
        MOVEC_D0(CREG_VBR)

        /* copy .data (incl. the flash routine) from its load address */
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
