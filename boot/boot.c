/*
 * Kojot bootloader. Runs at reset (boot.S in the chip layer), checks both firmware
 * slots and returns the base address of the one to start (boot.S jumps).
 * It never writes flash: trial boots are counted in SRAM (struct bootinfo),
 * and the firmware itself marks slots confirmed or bad.
 */
#include "fwimg.h"
#include "chip.h"

uint32_t boot_main(void);

uint32_t boot_main(void)
{
    struct bootinfo *bi = (struct bootinfo *)BOOTINFO_ADDR;
    const uint8_t *flash;
    int s;

    /* watchdog setup, and after a soft or watchdog reset the PLL may
     * still be running: put the clocks back to their reset state */
    chip_boot_init();

    /* flash starts at address 0; hide that from the compiler */
    __asm__ volatile ("sub.l %0,%0" : "=d" (flash));
    s = boot_select(flash, bi);
    return s < 0 ? 0 : SLOT_BASE_OF(s);
}
