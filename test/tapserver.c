/* Host test: runs the firmware's net/tcp/http code on a Linux TAP device
 * (ktap0, host side 192.168.1.1/24, switch at 192.168.1.215). Needs root.
 *   ./tapserver [drop_every_nth_tx_frame]   NOPW=1 for no password,
 *   SFP=1 fiber module with live values, SFP=2 copper module, default none,
 *   DHCP=1 for the firmware default (DHCP first) instead of static */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <linux/if_tun.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <stdarg.h>
#include <stdlib.h>
#include "config.h"
#include "switch.h"
#include "fec.h"
#include "net.h"
#include "sys.h"
#include "app.h"
#include "board.h"
#include "sfp.h"
#include "fakesfp.h"

struct status_block __status_block;
uint32_t sys_hz = 80000000, bus_hz = 40000000;
struct port_state port_state[NPORTS];
struct port_stats port_stats[NPORTS];
uint8_t switch_ok[2] = {1, 1};
struct fec_counters fec_cnt;
uint8_t cfg_dirty;
static int tapfd;
static int verbose;
static void dump(const char *dir, const uint8_t *f, int len){
 if(!verbose||len<54||f[12]!=8||f[13]!=0||f[23]!=6)return;
 const uint8_t*ip=f+14,*t=ip+(ip[0]&15)*4; int tot=(ip[2]<<8)|ip[3]; int hl=(t[12]>>4)*4; int dl=tot-(ip[0]&15)*4-hl;
 unsigned seq=(t[4]<<24)|(t[5]<<16)|(t[6]<<8)|t[7], ack=(t[8]<<24)|(t[9]<<16)|(t[10]<<8)|t[11];
 fprintf(stderr,"%lu %s %u>%u %s%s%s%s%s seq %u ack %u len %d win %u\n",(unsigned long)millis()%100000,dir,(t[0]<<8)|t[1],(t[2]<<8)|t[3],t[13]&2?"S":"",t[13]&16?"A":"",t[13]&1?"F":"",t[13]&4?"R":"",t[13]&8?"P":"",seq,ack,dl,(t[14]<<8)|t[15]);}
static uint8_t rxb[2048], txb[2048];
int applied, reboots;

static uint64_t now_us(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000000+t.tv_nsec/1000;}
uint32_t micros(void){return (uint32_t)now_us();}
uint32_t millis(void){return (uint32_t)(now_us()/1000);}
uint64_t uptime_s(void){return now_us()/1000000;}
void udelay(uint32_t us){}
int wdog_running(void){return 1;}
void switch_clear_counters(void){memset(port_stats,0,sizeof port_stats);}
void app_stage(const struct config *c){memcpy(&cfg,c,sizeof cfg);cfg_dirty=1;applied++;fprintf(stderr,"[apply] mgmt=%u nvlan0=%u port0 en=%u name=%s host=%s\n",cfg.mgmt_vid,cfg.vlan[0].vid,cfg.port[0].enabled,cfg.port[0].name,cfg.hostname);}
extern uint8_t host_flash[FW_FLASH_SIZE];
void dump_flash(void);
void app_schedule(int w){reboots++;fprintf(stderr,"[reboot requested]\n");dump_flash();}
void sys_reset(void){dump_flash();exit(0);}
void printf_(const char *fmt, ...){va_list ap;va_start(ap,fmt);vfprintf(stderr,fmt,ap);va_end(ap);}

uint8_t *fec_rx_get(uint16_t *len){int n=read(tapfd,rxb,sizeof rxb);if(n<=0)return 0;*len=n;fec_cnt.rx++;dump("RX",rxb,n);return rxb;}
void fec_rx_done(void){}
static int drop_every; static int txcount;
uint8_t *fec_tx_buf(void){return txb;}
void fec_tx_send(uint16_t len){txcount++; if(drop_every && txcount%drop_every==0){dump("TX-DROPPED",txb,len);return;} dump("TX",txb,len); if(len<60){memset(txb+len,0,60-len);len=60;} write(tapfd,txb,len);fec_cnt.tx++;}

static void ifcfg(const char *name){
 int s=socket(AF_INET,SOCK_DGRAM,0);struct ifreq r;memset(&r,0,sizeof r);strcpy(r.ifr_name,name);
 struct sockaddr_in *a=(struct sockaddr_in*)&r.ifr_addr;a->sin_family=AF_INET;inet_pton(AF_INET,"192.168.1.1",&a->sin_addr);
 if(ioctl(s,SIOCSIFADDR,&r))perror("addr");
 inet_pton(AF_INET,"255.255.255.0",&a->sin_addr);if(ioctl(s,SIOCSIFNETMASK,&r))perror("mask");
 ioctl(s,SIOCGIFFLAGS,&r);r.ifr_flags|=IFF_UP|IFF_RUNNING;if(ioctl(s,SIOCSIFFLAGS,&r))perror("up");close(s);}

void fw_init(void);
int main(int argc,char**argv){
 memset(host_flash,0xFF,sizeof host_flash);
 if(getenv("FLASH")){FILE*f=fopen(getenv("FLASH"),"rb");if(!f){perror("FLASH");return 1;}fread(host_flash,1,sizeof host_flash,f);fclose(f);}
 fw_init();
 struct ifreq r;tapfd=open("/dev/net/tun",O_RDWR|O_NONBLOCK);memset(&r,0,sizeof r);r.ifr_flags=IFF_TAP|IFF_NO_PI;strcpy(r.ifr_name,"ktap0");
 if(ioctl(tapfd,TUNSETIFF,&r)){perror("TUNSETIFF");return 1;}
 ifcfg("ktap0");
 if(argc>1)drop_every=atoi(argv[1]); verbose=getenv("VERBOSE")!=0;
 uint8_t mac[6]={0x00,0xd0,0x50,0x43,0xcd,0x51};
 cfg_defaults(&cfg); cfg.dhcp=getenv("DHCP")!=0; if(getenv("NOPW"))cfg.password[0]=0; cfg.vlan[1].vid=10;cfg.vlan[1].tagged=0x100;cfg.vlan[1].untagged=0x0C;cfg.vlan[0].untagged=0x1F3;strcpy(cfg.vlan[1].name,"cameras");strcpy(cfg.port[2].name,"cam1");
 port_state[0].link=1;port_state[0].speed=1000;port_state[0].duplex=1;port_stats[0].rx_bytes_lo=123456;
 {const char*m=getenv("SFP");fake_present=m!=0;if(m)fake_module(atoi(m)==2);sfp_init();}
 net_init(mac);net_configure();
 fprintf(stderr,"harness up (drop every %d)\n",drop_every);
 for(;;){net_poll();sfp_poll(millis());usleep(200);}
}
