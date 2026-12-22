/*
 * Internal flash programming. Flash commands must not run from flash, so
 * the command routine lives in .ramfunc, which the linker puts in .data
 * (copied to SRAM at boot). Interrupts are never enabled in this firmware.
 */
#include "chip.h"
#include "sys.h"
#include "flash.h"

__attribute__((section(".ramfunc"), noinline))
static uint8_t cfm_run(uint8_t cmd, uint32_t addr, uint32_t data)
{
    uint8_t st;

    CFM_CFMUSTAT = CFMUSTAT_PVIOL | CFMUSTAT_ACCERR;
    REG32(FLASH_BACKDOOR + addr) = data;
    CFM_CFMCMD = cmd;
    CFM_CFMUSTAT = CFMUSTAT_CBEIF;
    do {
        st = CFM_CFMUSTAT;
    } while (!(st & CFMUSTAT_CCIF));
    return st & (CFMUSTAT_PVIOL | CFMUSTAT_ACCERR);
}

int flash_init(void)
{
    uint32_t fin = sys_hz / 2u, div;
    uint8_t clkd = 0;

    if (CFM_CFMCLKD & CFMCLKD_DIVLD)
        return 0;                       /* already set since reset */
    if (fin > 12800000u) {
        fin /= 8u;
        clkd = CFMCLKD_PRDIV8;
    }
    /* flash clock must be 150-200 kHz */
    for (div = 0; div < 64; div++) {
        uint32_t f = fin / (div + 1u);
        if (f >= 150000u && f <= 200000u)
            break;
    }
    if (div == 64)
        return -1;
    CFM_CFMCLKD = (uint8_t)(clkd | div);
    CFM_CFMPROT = 0;
    return 0;
}

int flash_erase_page(uint32_t addr)
{
    int r;
    wdog_kick();
    r = cfm_run(CFMCMD_PAGE_ERASE, addr & ~3u, 0xFFFFFFFFu) ? -1 : 0;
    wdog_kick();
    return r;
}

int flash_program(uint32_t addr, uint32_t w)
{
    return cfm_run(CFMCMD_PROGRAM, addr, w) ? -1 : 0;
}

const uint8_t *flash_mem(void)
{
    const uint8_t *p;
    __asm__ volatile ("sub.l %0,%0" : "=d" (p));    /* flash is at 0 */
    return p;
}
