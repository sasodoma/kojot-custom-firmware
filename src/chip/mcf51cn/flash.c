/*
 * Internal flash programming (FTSR, 1 KB sectors, 32-bit program). The
 * CPU cannot fetch from flash while a command runs, so the command
 * routine lives in .ramfunc, which the linker puts in .data (copied to
 * RAM at boot). Interrupts are never enabled in this firmware.
 */
#include "chip.h"
#include "board.h"
#include "sys.h"
#include "flash.h"

__attribute__((section(".ramfunc"), noinline))
static uint8_t ftsr_run(uint8_t cmd, uint32_t addr, uint32_t data)
{
    uint8_t st;

    FTSR_FSTAT = FSTAT_FPVIOL | FSTAT_FACCERR;
    REG32(addr) = data;                     /* latch address and data */
    FTSR_FCMD = cmd;
    FTSR_FSTAT = FSTAT_FCBEF;               /* launch */
    __asm__ volatile ("nop");
    do {
        st = FTSR_FSTAT;
    } while (!(st & FSTAT_FCCF));
    return st & (FSTAT_FPVIOL | FSTAT_FACCERR);
}

int flash_init(void)
{
    uint32_t fin = bus_hz, div;
    uint8_t d = 0;

    if (FTSR_FCDIV & FCDIV_FDIVLD)
        return 0;                           /* already set since reset (write-once) */
    if (fin > 12800000u) {
        fin /= 8u;
        d = FCDIV_PRDIV8;
    }
    /* flash clock must be 150-200 kHz */
    for (div = 0; div < 64; div++) {
        uint32_t f = fin / (div + 1u);
        if (f >= 150000u && f <= 200000u)
            break;
    }
    if (div == 64)
        return -1;
    FTSR_FCDIV = (uint8_t)(d | div);
    return 0;
}

int flash_erase_page(uint32_t addr)
{
    int r;
    wdog_kick();
    r = ftsr_run(FCMD_SECTOR_ERASE, addr & ~(FLASH_PAGE - 1u), 0xFFFFFFFFu) ? -1 : 0;
    wdog_kick();
    return r;
}

int flash_program(uint32_t addr, uint32_t w)
{
    return ftsr_run(FCMD_PROGRAM, addr, w) ? -1 : 0;
}

const uint8_t *flash_mem(void)
{
    const uint8_t *p;
    __asm__ volatile ("sub.l %0,%0" : "=d" (p));    /* flash is at 0 */
    return p;
}
