#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "flash.h"
#include "board.h"
/* fake internal flash: load with FLASH=file, written to /tmp/host-flash.bin on "reboot" */
uint8_t host_flash[FW_FLASH_SIZE];
int flash_init(void){return 0;}
int flash_erase_page(uint32_t a){a&=~(FLASH_PAGE-1u); if(a>=sizeof host_flash)return -1; memset(host_flash+a,0xFF,FLASH_PAGE); return 0;}
int flash_program(uint32_t a,uint32_t w){ if(a&3||a>=sizeof host_flash)return -1; uint8_t *p=host_flash+a;
 p[0]&=w>>24;p[1]&=w>>16;p[2]&=w>>8;p[3]&=w; return 0;}
const uint8_t *flash_mem(void){return host_flash;}
void dump_flash(void){FILE*f=fopen("/tmp/host-flash.bin","wb");fwrite(host_flash,1,sizeof host_flash,f);fclose(f);fprintf(stderr,"[flash written to /tmp/host-flash.bin]\n");}
