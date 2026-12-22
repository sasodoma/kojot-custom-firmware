/* Host test: runs switch.c against a fake register file and prints the VTU entries. */
#include <stdint.h>
#include <string.h>
#include <stdarg.h>
#include "config.h"
#include "switch.h"
#include "ar8328.h"
#include "gpio.h"
#include "sys.h"
struct status_block __status_block; uint32_t sys_hz=80000000, bus_hz=40000000;
static uint32_t regs[2][0x2000];
int ar_read(int c,uint32_t a,uint32_t*v){*v=regs[c][a/4]; if(a==0)*v=0x1202; return 0;}
int ar_write(int c,uint32_t a,uint32_t v){ if(a==AR_VTU_FUNC1 && (v&7)==2) printf("chip%d VTU load vid %u func0 %08x\n",c,(v>>16)&0xfff,regs[c][AR_VTU_FUNC0/4]); regs[c][a/4]=v&~(1u<<31); return 0;}
uint32_t ar_rd(int c,uint32_t a){uint32_t v;ar_read(c,a,&v);return v;}
void ar_rmw(int c,uint32_t a,uint32_t cl,uint32_t s){regs[c][a/4]=(regs[c][a/4]&~cl)|s;}
int ar_wait(int c,uint32_t a,uint32_t m,uint32_t w){return 0;}
int mdio_read(int b,int p,int r,uint16_t*v){*v=0;return 0;} int mdio_write(int b,int p,int r,uint16_t v){return 0;}
int phy_dbg_write(int b,int p,uint16_t r,uint16_t v){return 0;} int phy_mmd_write(int b,int p,uint16_t d,uint16_t r,uint16_t v){return 0;}
int gpio_parse(const char*s,struct gpio_pin*p){return 0;} void gpio_output(const struct gpio_pin*p,int l){} void gpio_write(const struct gpio_pin*p,int l){}
void mdelay(uint32_t m){} uint32_t millis(void){return 0;} uint32_t micros(void){return 0;}
void printf_(const char*f,...){va_list a;va_start(a,f);vprintf(f,a);va_end(a);}

int main(){uint8_t mac[6]={0};cfg_defaults(&cfg);switch_init(mac);switch_apply(&cfg);
 printf("chip0 lookup p0 %08x p1 %08x p5 %08x | vlan0 p0 %08x vlan1 p1 %08x | rate cpu %08x %08x\n",regs[0][AR_PORT_LOOKUP(0)/4],regs[0][AR_PORT_LOOKUP(1)/4],regs[0][AR_PORT_LOOKUP(5)/4],regs[0][AR_PORT_VLAN0(0)/4],regs[0][AR_PORT_VLAN1(1)/4],regs[0][AR_ING_RATE0(0)/4],regs[0][AR_ING_RATE2(0)/4]);
 cfg.vlan[1].vid=10;cfg.vlan[1].untagged=0x0C;cfg.vlan[1].tagged=0x100;cfg.vlan[0].untagged=0x1F3;cfg.port[4].enabled=0;cfg.mgmt_vid=10;cfg.storm_kbps=1024;
 switch_apply(&cfg);
 printf("chip1 vlan0 p3 %08x lookup LAN5(chip0 p1) %08x rate %08x %08x\n",regs[1][AR_PORT_VLAN0(3)/4],regs[0][AR_PORT_LOOKUP(1)/4],regs[0][AR_ING_RATE0(1)/4],regs[0][AR_ING_RATE2(1)/4]);}
