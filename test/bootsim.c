/* Host test: run the bootloader's slot choice on a flash image.
 *   ./bootsim flash.bin [resets]
 * Starts from a power-on (no boot info) and then does <resets> resets in
 * a row without the firmware confirming itself, printing each choice. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fwimg.h"

static uint8_t flash[FW_FLASH_SIZE];

int main(int argc, char **argv)
{
    struct bootinfo bi;
    struct slotinfo si;
    int i, n = argc > 2 ? atoi(argv[2]) : 5, s;
    FILE *f;

    memset(flash, 0xFF, sizeof flash);
    if (argc < 2 || !(f = fopen(argv[1], "rb"))) {
        fprintf(stderr, "usage: bootsim flash.bin [resets]\n");
        return 2;
    }
    fread(flash, 1, sizeof flash, f);
    fclose(f);
    for (s = 0; s < 2; s++) {
        slot_check(flash, s, &si);
        printf("slot %c: %s%s seq %u len %u ver %s\n", 'A' + s, si.valid ? "valid" : "INVALID",
               si.confirmed ? " confirmed" : "", si.seq, si.len, si.verstr);
    }
    memset(&bi, 0xA5, sizeof bi);            /* power-on: SRAM garbage */
    for (i = 0; i <= n; i++) {
        s = boot_select(flash, &bi);
        printf("%s %d: start %c  tries A=%u B=%u failed=%s\n", i ? "reset" : "power-on", i,
               s < 0 ? '-' : 'A' + s, bi.tries[0], bi.tries[1],
               bi.failed == 0xFF ? "none" : bi.failed ? "B" : "A");
    }
    return 0;
}
