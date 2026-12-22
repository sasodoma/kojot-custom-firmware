/* Internal flash (CFM): erase/program from SRAM, read through flash_mem(). */
#ifndef FLASH_H
#define FLASH_H

#include <stdint.h>

int  flash_init(void);                          /* 0 = ok */
int  flash_erase_page(uint32_t addr);           /* 4 KB page containing addr */
int  flash_program(uint32_t addr, uint32_t w);  /* one aligned, erased word */
const uint8_t *flash_mem(void);                 /* flash byte 0 */

#endif
