/*
 * Installer entry, runs from flash 0x2000 when the stock bootloader jumps
 * to "the stock firmware". Interrupts are already masked by the stock
 * bootloader; mask them again, copy the installer to SRAM and run it.
 */
#define MOVEC_D0(creg)  .word 0x4E7B, (creg)
#define CREG_RAMBAR     0x0C05

        .section .note.GNU-stack, "", @progbits
        .section .stub, "ax"
        .global _entry
_entry:
        move.w  #0x2700, %sr
        move.l  #0x20000021, %d0        /* SRAM at 0x20000000 */
        MOVEC_D0(CREG_RAMBAR)
        lea     0x2000F000, %sp
        lea     __ram_load, %a0
        lea     __ram_start, %a1
        lea     __ram_end, %a2
1:      cmpa.l  %a2, %a1
        bcc.s   2f
        move.l  (%a0)+, (%a1)+
        bra.s   1b
2:      lea     __bss_end, %a2
3:      cmpa.l  %a2, %a1
        bcc.s   4f
        clr.l   (%a1)+
        bra.s   3b
4:      jsr     inst_main               /* never returns */
5:      halt
        bra.s   5b
