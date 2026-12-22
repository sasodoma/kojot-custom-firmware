/*
 * F28 installer entry: the stock bootloader jumps here (PC word at 0x1804)
 * with interrupts masked. Copy the installer into RAM and run it there.
 */
        .section .note.GNU-stack, "", @progbits
        .section .stub, "ax"
        .global _entry
_entry:
        move.w  #0x2700, %sr
        lea     0xFFFF8100, %a0         /* SRS: kick the COP the stock bootloader armed */
        move.b  #0x55, (%a0)
        move.b  #0xAA, (%a0)
        lea     0x00805E00, %sp       /* below boot info 0x805F00-0x805FFF */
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
5:      bra.s   5b
