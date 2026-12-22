/*
 * Kojot bootloader: vectors, flash configuration field, startup and the
 * jump into a firmware slot. The C part (boot.c) only decides which slot.
 */

#define MOVEC_D0(creg)  .word 0x4E7B, (creg)
#define CREG_VBR        0x0801
#define CREG_FLASHBAR   0x0C04
#define CREG_RAMBAR     0x0C05

        .section .vectors, "ax"
        .global _vectors
_vectors:
        .long   0x2000FF00              /* 0: initial SP */
        .long   _start                  /* 1: initial PC */
        .rept   254
        .long   _trap                   /* nothing should ever fault in here */
        .endr

/*
 * Flash configuration field at 0x400-0x417, all zero: no backdoor key,
 * no protection, flash NOT secured, so the BDM probe can always reflash.
 */
        .section .cfmconfig, "a"
        .long   0, 0, 0, 0, 0, 0

        .section .note.GNU-stack, "", @progbits
        .section .text.start, "ax"
        .global _start
_start:
        move.w  #0x2700, %sr
        move.l  #0x20000021, %d0        /* SRAM at 0x20000000 */
        MOVEC_D0(CREG_RAMBAR)
        move.l  #0x00000061, %d0        /* flash at 0 */
        MOVEC_D0(CREG_FLASHBAR)
        move.l  #0x40000001, %d0        /* IPSBAR (reset value) */
        move.l  %d0, 0x40000000
        moveq   #0, %d0
        MOVEC_D0(CREG_VBR)
        lea     0x2000FF00, %sp
        jsr     boot_main               /* returns the slot base, or 0 */
        tst.l   %d0
        beq.s   _trap
        move.l  %d0, %a0
        move.l  0x40(%a0), %sp          /* slot vector 0: SP */
        move.l  0x44(%a0), %a1          /* slot vector 1: PC */
        jmp     (%a1)

        .global _trap
_trap:
        halt                            /* stop here; the BDM probe can take over */
        bra.s   _trap
