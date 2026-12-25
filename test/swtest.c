/* Host test: runs switch.c against a fake register file and checks what the
 * features write. With an argument it prints every register write instead,
 * for comparing two versions of switch.c. */
#include <stdint.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "board.h"
#include "config.h"
#include "switch.h"
#include "ar8328.h"
#include "gpio.h"
#include "sys.h"
struct status_block __status_block; uint32_t sys_hz=80000000, bus_hz=40000000;
static uint32_t regs[2][0x2000], now, vtu[2][4096];
static int trace, quiet, bad, writes;
static struct { uint32_t d0, d1, d2; } atu[2][64]; static int natu[2];
int ar_read(int c,uint32_t a,uint32_t*v){*v=regs[c][a/4]; if(a==0)*v=0x1202; return 0;}
int ar_write(int c,uint32_t a,uint32_t v){
 writes++;
 if(trace)printf("%d %04x %08x\n",c,a,v);
 if(a==AR_VTU_FUNC1 && (v&7)==1) memset(vtu[c],0,sizeof vtu[c]);
 if(a==AR_VTU_FUNC1 && (v&7)==2) vtu[c][(v>>16)&0xfff]=regs[c][AR_VTU_FUNC0/4];
 if(a==AR_ATU_FUNC && (v&15)==1) natu[c]=0;
 if(a==AR_ATU_FUNC && (v&15)==2 && natu[c]<64){atu[c][natu[c]].d0=regs[c][0x600/4];atu[c][natu[c]].d1=regs[c][0x604/4];atu[c][natu[c]++].d2=regs[c][0x608/4];}
 regs[c][a/4]=v&((a==AR_VTU_FUNC1||a==AR_ATU_FUNC)?~(1u<<31):~0u); return 0;}
uint32_t ar_rd(int c,uint32_t a){uint32_t v;ar_read(c,a,&v);return v;}
void ar_rmw(int c,uint32_t a,uint32_t cl,uint32_t s){ar_write(c,a,(regs[c][a/4]&~cl)|s);}
int ar_wait(int c,uint32_t a,uint32_t m,uint32_t w){return 0;}
/* what the fiber PHY calls a link: bit 0 at 1000, bit 1 at 100 */
static int fiber_raw,phy_mode;
int mdio_read(int b,int p,int r,uint16_t*v){*v=p==7&&r==17&&fiber_raw&(fiber_mode_now==FIBER_100?2:1)?1<<10:0;return 0;} int mdio_write(int b,int p,int r,uint16_t v){if(p==7&&r==0)phy_mode=v==0x2100?2:1;return 0;}
int phy_dbg_write(int b,int p,uint16_t r,uint16_t v){return 0;} int phy_mmd_write(int b,int p,uint16_t d,uint16_t r,uint16_t v){return 0;}
static const struct gpio_pin*fiber_rst;int gpio_parse(const char*s,struct gpio_pin*p){if(!strcmp(s,PIN_RST_FIBER))fiber_rst=p;return 0;} void gpio_output(const struct gpio_pin*p,int l){} void gpio_write(const struct gpio_pin*p,int l){if(p==fiber_rst&&!l)phy_mode=0;}
void mdelay(uint32_t m){} uint32_t millis(void){return now;} uint32_t micros(void){return 0;} void wdog_kick(void){}
void printf_(const char*f,...){va_list a;if(trace||quiet)return;va_start(a,f);vprintf(f,a);va_end(a);}

static void eq(const char*what,uint32_t got,uint32_t want){
 if(got!=want){printf("FAIL %s: %08x, expected %08x\n",what,got,want);bad=1;}}
#define R(c,a) regs[c][(a)/4]
/* everything the optional features may touch */
static void untouched(const char*when){static const uint16_t a[]={0x48,0x50,0x5c,0x210,0x214,0x618,0x810,0x814,0x630,0x64c,0x664,0x670,0x688,0x6a0,0x830,0x844,0x890,0x89c,0x8b0,0x8ac,0xb04,0xb14,0xb54};
 int c,i;char n[60];for(c=0;c<2;c++)for(i=0;i<sizeof a/sizeof*a;i++){sprintf(n,"%s: chip %d reg %04x",when,c,a[i]);eq(n,R(c,a[i]),0);}}

/* fiber link: runs the poll loop for ms, with damaged and good frames per second */
#define FLINK port_state[PORT_FIBER].link
static int fiber_run(uint32_t ms,int err,int good){int ups=0;uint32_t e=now+ms,s=now;
 while(now!=e){now+=10;switch_poll();ups+=FLINK;
  if(now-s>=1000){s=now;R(1,AR_MIB(0,0x0C))+=err;R(1,AR_MIB(0,0x1C))+=err+good;R(1,AR_MIB(0,0x3C))+=good*64;}}
 return ups;}
static void fiber_to(int mode){int i;for(i=0;i<3000&&(fiber_mode_now!=mode||FLINK);i++)fiber_run(10,0,0);}
static void fiber_test(void){int i,ups=0,up1000=0;
 cfg.fiber_mode=FIBER_AUTO;cfg.port[PORT_FIBER].enabled=1;fiber_raw=2;switch_apply(&cfg);
 /* noise: the PHY claims a link at 100 only, with damaged frames */
 for(i=0;i<6000;i++){ups+=fiber_run(10,0,0);if(fiber_mode_now==FIBER_100&&i%50==0){R(1,AR_MIB(0,0x0C))+=7;R(1,AR_MIB(0,0x1C))+=7;}up1000+=fiber_mode_now==FIBER_1000;}
 eq("noise is no link",ups,0);eq("still tries 1000",up1000>1500,1);eq("noise not counted",port_stats[PORT_FIBER].rx_err+port_stats[PORT_FIBER].rx_pkts,0);
 /* flapping link without frames */
 for(i=0,ups=0;i<60;i++){fiber_raw=i&1?2:0;ups+=fiber_run(1000,0,0);}
 eq("flapping is no link",ups,0);
 /* gigabit: at once, errors do not matter */
 fiber_raw=0;fiber_to(FIBER_1000);fiber_run(700,0,0);fiber_raw=1;fiber_run(600,0,0);eq("1000 link",FLINK,1);
 fiber_run(20000,50,0);eq("1000 stays",FLINK,1);eq("1000 speed",port_state[PORT_FIBER].speed,1000);eq("errors counted",port_stats[PORT_FIBER].rx_err>800,1);
 /* a real 100 link, idle and then in use */
 fiber_raw=0;fiber_run(1000,0,0);
 fiber_raw=2;for(i=0;i<3000&&!FLINK;i++)fiber_run(10,0,0);
 eq("100 link",FLINK,1);eq("100 speed",port_state[PORT_FIBER].speed,100);
 eq("idle 100 stays",fiber_run(60000,0,0),6000);eq("100 with some errors stays",fiber_run(60000,20,5),6000);
 fiber_run(10000,30,0);eq("only errors: dropped",FLINK,0);
 /* fixed 100: checked too, but never leaves 100 */
 cfg.fiber_mode=FIBER_100;switch_apply(&cfg);fiber_run(1000,5,0);eq("fixed 100 noise",fiber_run(30000,5,0),0);eq("fixed 100",fiber_mode_now,FIBER_100);
 fiber_run(9000,0,0);eq("fixed 100 link",FLINK,1);
 switch_clear_counters();eq("cleared",port_stats[PORT_FIBER].rx_err,0);
}

/* Two switches joined by a fiber: this process and a fork of it, in steps of
 * 10 ms. The second one starts "delay" ms later, and the fiber
 * is plugged in after "plug" ms. A PHY has link when
 * both send at the same speed for 300 ms. Returns the speed both ended up with
 * (0: none or different), *up = ms from the later of the two until then. */
struct wire{volatile int turn,tx[2],speed[2],up[2];};
static int pair(struct wire*w,int mode0,int mode1,int delay,int plug,int*up){int t,me,same=0,st;pid_t pid;
 memset(w,0,sizeof*w);fflush(stdout);pid=fork();me=pid==0;
 quiet=1;
 cfg.fiber_mode=me?mode1:mode0;cfg.port[PORT_FIBER].enabled=0;fiber_raw=0;switch_apply(&cfg);
 cfg.port[PORT_FIBER].enabled=1;
 for(t=0;t<80000;t+=10){while(w->turn!=me)sched_yield();
  if(t==(me?delay:0))switch_apply(&cfg);
  same=t>=plug&&phy_mode&&w->tx[!me]==phy_mode?same+10:0;fiber_raw=same>=300?phy_mode:0;
  now+=10;switch_poll();w->tx[me]=phy_mode;
  st=FLINK?port_state[PORT_FIBER].speed:0;if(st!=w->speed[me]){w->speed[me]=st;w->up[me]=t-(plug>delay?plug:delay);}
  w->turn=!me;}
 if(me)_exit(0);
 waitpid(pid,&st,0);quiet=0;*up=w->up[0]>w->up[1]?w->up[0]:w->up[1];
 return w->speed[0]==w->speed[1]?w->speed[0]:0;}
static void pair_test(void){int d,p,up,max[3]={0},i;static const int m[3]={FIBER_AUTO,FIBER_1000,FIBER_100};char n[90];
 struct wire*w=mmap(0,4096,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
 for(i=0;i<3;i++){for(d=0;d<=15000;d+=i?1400:700)for(p=0;p<=(i?0:30000);p+=p?1100:15000){sprintf(n,"auto and %s, started after %d ms, fiber after %d ms",i==0?"auto":i==1?"1000":"100",d,p);
   eq(n,pair(w,FIBER_AUTO,m[i],d,p,&up),i==2?100:1000);if(up>max[i])max[i]=up;}
  printf("auto and %s: link after at most %d ms\n",i==0?"auto":i==1?"1000":"100",max[i]);}}

int main(int argc,char**argv){uint8_t mac[6]={0};int i,c;
 trace=argc>1;
 cfg_defaults(&cfg);switch_init(mac);switch_apply(&cfg);
 if(!trace)untouched("defaults");
 eq("CPU port lookup",R(0,AR_PORT_LOOKUP(0)),0x0014033E);
 eq("CPU port cap",R(0,AR_ING_RATE0(0)),(0x18u<<24)|(1u<<22)|(4u<<15)|625);
 eq("VLAN 1 chip 0",vtu[0][1],VTU0_VALID|VTU0_IVL|VTU0_EG(0,1)|VTU0_EG(1,1)|VTU0_EG(2,1)|VTU0_EG(3,1)|VTU0_EG(4,1)|VTU0_EG(5,2)|VTU0_EG(6,3));
 cfg.vlan[1].vid=10;cfg.vlan[1].untagged=0x0C;cfg.vlan[1].tagged=0x100;cfg.vlan[0].untagged=0x1F3;cfg.port[4].enabled=0;cfg.mgmt_vid=10;cfg.storm_kbps=1024;
 switch_apply(&cfg);
 if(trace)return 0;
 untouched("VLANs and storm control");
 eq("LAN3 PVID",R(1,AR_PORT_VLAN0(3)),0x000A000A);
 eq("LAN5 off",R(0,AR_PORT_LOOKUP(1)),0x0010033D);
 eq("storm rate",R(0,AR_ING_RATE0(1)),(0x18u<<24)|(3u<<22)|(4u<<15)|32);
 eq("storm types",R(0,AR_ING_RATE2(1)),0x3800);

 /* bandwidth limits next to storm control: LAN5 in 10 Mbit/s, LAN1 out 100 */
 cfg_set_limit(&cfg.port[4].in_limit,10000);cfg_set_limit(&cfg.port[0].out_limit,100000);switch_apply(&cfg);
 eq("storm rate kept",R(0,AR_ING_RATE0(1)),(0x18u<<24)|(3u<<22)|(4u<<15)|32);
 eq("in limit",R(0,AR_ING_RATE1(1)),(1u<<18)|(5u<<15)|313);
 eq("in types",R(0,AR_ING_RATE2(1)),0x38FF);
 eq("CPU port types",R(0,AR_ING_RATE2(0)),0xFF00);
 eq("out CIR",R(1,0x8B0),3125);eq("out EIR",R(1,0x8BC),3125);eq("out on",R(1,0x8CC),0xA);
 eq("other port out",R(1,0x8D0),0x7FFF);eq("other port out off",R(1,0x8EC),2);
 cfg.port[4].in_limit=cfg.port[0].out_limit=0;cfg.storm_kbps=0;switch_apply(&cfg);
 eq("in off",R(0,AR_ING_RATE2(1)),0);eq("out off",R(1,0x8CC),2);eq("out CIR off",R(1,0x8B0),0x7FFF);

 /* priority */
 cfg.qos=QOS_TAG;cfg.port[2].prio=5;switch_apply(&cfg);
 for(c=0;c<2;c++){eq("queue map",R(c,0x810),0x33221001);eq("queue map LAN",R(c,0x814),0x33221001);
  for(i=0;i<6;i++){eq("tag priority",R(c,AR_PORT_PRI(i)),0x20018);eq("strict",R(c,AR_PORT_WRR(i))>>30,0);}}
 eq("port priority",R(1,AR_PORT_VLAN0(3)),0xA00AA00A);
 cfg.qos=QOS_DSCP;cfg.qos_weighted=1;switch_apply(&cfg);
 eq("DSCP first",R(1,AR_PORT_PRI(5)),0x30010);eq("DSCP 46",R(0,AR_TOS_MAP(5)),0x55555555);eq("weighted",R(1,AR_PORT_WRR(5)),0xC0000000|(8u<<25)|(8u<<20)|(8u<<15)|(4u<<10)|(2u<<5)|1);
 cfg.qos=0;cfg.qos_weighted=0;switch_apply(&cfg);
 eq("priority off",R(1,AR_PORT_PRI(5)),0x18);eq("queue map off",R(0,0x810),0);

 /* snooping, router on the fiber (chip 1 port 0) */
 cfg.igmp=1;R(0,0x618)=R(1,0x618)=0x00F8002B;switch_apply(&cfg);
 eq("join port chip 0",R(0,0x624),0x203F3F3F);eq("join port chip 1",R(1,0x624),0x013F3F3F);
 eq("ack0 chip 0",R(0,0x210),0x06060600);eq("ack0 chip 1",R(1,0x210),0x06060606);
 eq("ack1",R(0,0x214),0x01000606);eq("learning",R(0,0x618),0x1078002B);
 for(i=0;i<9*2;i++){now+=50;switch_poll();}
 eq("fixed groups chip 0",natu[0],18);eq("fixed groups chip 1",natu[1],18);
 eq("224.0.0.2",atu[0][0].d0,0x5E000002);eq("224.0.0.2",atu[0][0].d1,0x003F0100);eq("vid 1",atu[0][0].d2,0x10F);
 eq("ff02::1:3",atu[1][8].d0,0x00010003);eq("ff02::1:3",atu[1][8].d1,0x003F3333);eq("vid 10",atu[1][9].d2,0xA0F);
 cfg.igmp_router=5;switch_apply(&cfg);   /* LAN6 = chip 0 port 2 */
 eq("join port chip 0",R(0,0x624)>>24,4);eq("join port chip 1",R(1,0x624)>>24,0x20);
 cfg.igmp=0;switch_apply(&cfg);
 eq("snooping off",R(0,0x624),0x003F3F3F);eq("ack off",R(1,0x210),0);eq("ack off",R(1,0x214),0);eq("learning off",R(1,0x618),0x00F8002B);
 eq("table flushed",natu[0],0);i=writes;now+=50;switch_poll();eq("no more groups",natu[0],0);

 /* QinQ: LAN3 is a customer in VLAN 10, fiber carries it with an outer tag */
 cfg.qinq_tpid=0x88A8;cfg.qinq_customer=0x004;switch_apply(&cfg);
 eq("service tag",R(0,0x48),0x288A8);eq("service tag",R(1,0x48),0x288A8);
 eq("customer port",R(1,AR_PORT_VLAN1(3)),0x40);eq("fiber",R(1,AR_PORT_VLAN1(0)),0x240);
 eq("trunk",R(0,AR_PORT_VLAN1(5)),0x240);eq("MCU",R(0,AR_PORT_VLAN1(0)),0x240);
 cfg.qinq_tpid=0;switch_apply(&cfg);
 eq("QinQ off",R(0,0x48),0);eq("QinQ off",R(1,AR_PORT_VLAN1(0)),0x40);
 /* LEDs, from the values the chips start with */
 for(c=0;c<2;c++){R(c,0x50)=0xCC35CC35;R(c,0x5C)=0x03FFFF03;}
 cfg.leds_off=1;switch_apply(&cfg);
 for(c=0;c<2;c++){eq("LEDs off",R(c,0x50),0x0C350C35);eq("LEDs off",R(c,0x54),0x38333833);eq("LEDs off",R(c,0x58),0x0C000C00);eq("LEDs off",R(c,0x5C),3);}
 cfg.leds_off=0;switch_apply(&cfg);
 for(c=0;c<2;c++){eq("LEDs on",R(c,0x50),0xCC35CC35);eq("LEDs on",R(c,0x54),0xF833F833);eq("LEDs on",R(c,0x58),0xCC00CC00);eq("LEDs on",R(c,0x5C),0x03FFFF03);}
 fiber_test();
 pair_test();
 printf(bad?"swtest FAILED\n":"swtest ok\n");return bad;}
