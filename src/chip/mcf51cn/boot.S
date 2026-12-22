/*
 * Kojot bootloader for the MCF51CN128: vectors and the jump into a
 * firmware slot. The C part (boot/boot.c) arms the COP watchdog and
 * decides which slot to start.
 *
 * Flash 0x000-0x0FF  vectors
 *       0x100-0x3DF  unused (erased)
 *       0x3E0-0x3FF  unit data (MAC) and oscillator trim: NOT part of this
 *                    image, tools/put-unit-data.py copies them in
 *       0x400-0x40F  flash configuration field: left erased (0xFF) =
 *                    no backdoor key, no protection, NOT secured
 *       0x410-0xFFF  code
 */

        .section .vectors, "ax"
        .global _vectors
_vectors:
        .long   0x00805F00              /* 0: initial SP (below the status block) */
        .long   _start                  /* 1: initial PC */
        .rept   62
        .long   _trap                   /* nothing should ever fault in here */
        .endr

        .section .note.GNU-stack, "", @progbits
        .section .text.start, "ax"
        .global _start
_start:
        move.w  #0x2700, %sr
        lea     0x00805F00, %sp
        jsr     boot_main               /* returns the slot base, or 0 */
        tst.l   %d0
        beq.s   _trap
        move.l  %d0, %a0
        move.l  0x40(%a0), %sp          /* slot vector 0: SP */
        move.l  0x44(%a0), %a1          /* slot vector 1: PC */
        jmp     (%a1)

/* No usable firmware: wait here. The COP watchdog restarts the bootloader
 * about once a second; the BDM probe can halt the CPU at any time. */
        .global _trap
_trap:
        bra.s   _trap
