/* Host test: settings in flash (conversion of the format before 0.13, two
 * slots) and the settings text file. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
char *strcpy(char *d, const char *s);
char *strchr(const char *s, int c);
#include "board.h"
#include "config.h"
#include "cfgtext.h"
#include "tcp.h"

static uint32_t flash[FW_FLASH_SIZE / 4];       /* words in the PC's byte order */
int flash_init(void) { return 0; }
int flash_erase_page(uint32_t a) { memset((char *)flash + (a & ~(FLASH_PAGE - 1u)), 0xFF, FLASH_PAGE); return 0; }
int flash_program(uint32_t a, uint32_t w) { flash[a / 4] &= w; return 0; }
const uint8_t *flash_mem(void) { return (uint8_t *)flash; }
void printf_(const char *f, ...) { }

/* as saved by 0.12.1 */
struct v1 {
    uint32_t magic; uint16_t version, size; uint32_t seq;
    char hostname[24], password[24];
    uint8_t dhcp, ip[4], mask[4], gw[4], pad0;
    uint16_t mgmt_vid; uint8_t fiber_mode, pad1; uint16_t storm_kbps, cpu_limit_kbps, pad2;
    struct { uint8_t enabled, speed, flowctl, pad; char name[16]; } port[9];
    struct { uint16_t vid, untagged, tagged; char name[16]; } vlan[16];
    uint32_t crc;
};

static int bad;
static void check(int ok, const char *what) { if (!ok) { printf("FAIL %s\n", what); bad = 1; } }

static void put_v1(uint32_t addr, uint32_t seq, const char *host)
{
    struct v1 o;
    int i;
    memset(&o, 0, sizeof o);
    o.magic = 0x4B43464E; o.version = 1; o.size = 620; o.seq = seq;
    strcpy(o.hostname, host); strcpy(o.password, "secret");
    memcpy(o.ip, "\x0A\x01\x02\x03", 4); memcpy(o.mask, "\xFF\xFF\0\0", 4); memcpy(o.gw, "\x0A\x01\0\x01", 4);
    o.mgmt_vid = 20; o.fiber_mode = 2; o.storm_kbps = 1024; o.cpu_limit_kbps = 20000;
    for (i = 0; i < 9; i++) { o.port[i].enabled = i != 3; o.port[i].speed = i == 1 ? 4 : 0; o.port[i].flowctl = i != 2; }
    strcpy(o.port[8].name, "uplink");
    o.vlan[0].vid = 1; o.vlan[0].untagged = 0x1FE; o.vlan[15].vid = 20; o.vlan[15].untagged = 1; o.vlan[15].tagged = 0x100;
    strcpy(o.vlan[15].name, "office");
    o.crc = crc32(&o, sizeof o - 4);
    memcpy((char *)flash + addr, &o, sizeof o);
}

static void check_v1(const char *host)
{
    check(streq(cfg.hostname, host) && streq(cfg.password, "secret"), "old names");
    check(!cfg.dhcp && cfg.ip[3] == 3 && cfg.mask[1] == 255 && cfg.gw[3] == 1, "old address");
    check(cfg.mgmt_vid == 20 && cfg.fiber_mode == 2 && cfg.storm_kbps == 1024 && cfg.cpu_limit_kbps == 20000, "old globals");
    check(cfg.port[1].speed == 4 && !cfg.port[3].enabled && !cfg.port[2].flowctl && streq(cfg.port[8].name, "uplink"), "old ports");
    check(cfg.vlan[15].vid == 20 && cfg.vlan[15].tagged == 0x100 && streq(cfg.vlan[15].name, "office"), "old VLANs");
    check(!cfg.qos && !cfg.igmp && !cfg.qinq_tpid && !cfg.port[0].in_limit && cfg.igmp_router == 8, "new settings off");
}

static const char *import(struct config *c, char *text)
{
    unsigned n = 0;
    const char *err = 0;
    while (text && *text && !err) {
        char *nl = strchr(text, '\n');
        if (nl) *nl++ = 0;
        err = cfgtext_line(c, text, &n);
        text = nl;
    }
    return err;
}

static const char *line(struct config *c, const char *l)
{
    char t[120];
    strcpy(t, l);
    return import(c, t);
}

int main(void)
{
    static char txt[8192];
    struct config a, b;
    struct buf o;
    const char *why;
    int i;

    check(sizeof(struct v1) == 620, "v1 size");
    check(sizeof(struct config) <= CFG_SLOT_MAX, "config fits a slot");
    memset(flash, 0xFF, sizeof flash);
    check(cfg_load() == -1 && !cfg_from_flash && cfg.dhcp, "empty flash gives defaults");

    put_v1(CFG_SLOT0_ADDR, 7, "older");
    put_v1(CFG_SLOT1_ADDR, 8, "newer");
    check(cfg_load() == 0, "old config loads");
    check_v1("newer");
    check(cfg_validate(&cfg, &why) == 0, "old config is valid");

    /* first save goes over the older copy; the other one stays for 0.12 */
    check(cfg_save() == 0, "save");
    check(*(uint16_t *)((char *)flash + CFG_SLOT1_ADDR + 4) == 1, "0.12 copy kept");
    strcpy(cfg.hostname, "x");
    check(cfg_load() == 0 && cfg.seq == 9, "new config loads");
    check_v1("newer");
    ((char *)flash)[CFG_SLOT0_ADDR + 100] ^= 1;
    check(cfg_load() == 0 && cfg.seq == 0, "damaged new copy: back to the old one");
    check_v1("newer");

    /* every VLAN in use, longest values: export fits and comes back the same */
    cfg_defaults(&cfg);
    strcpy(cfg.hostname, "a-hostname-of-23-chars-");
    memcpy(cfg.ip, "\xC0\xA8\x64\xC8", 4); memcpy(cfg.mask, "\xFF\xFF\xFF\x80", 4); memcpy(cfg.gw, "\xC0\xA8\x64\xFE", 4);
    cfg.dhcp = 0; cfg.storm_kbps = 51200; cfg.qos = QOS_DSCP; cfg.qos_weighted = 1; cfg.igmp = 1; cfg.igmp_router = 7;
    for (i = 0; i < NPORTS; i++) {
        cfg.port[i].speed = i == 8 ? 0 : 5; cfg.port[i].prio = i & 7;
        cfg.port[i].in_limit = cfg.port[i].out_limit = 31250;
        strcpy(cfg.port[i].name, "port, with comma");
        cfg.port[i].name[15] = 0;
    }
    for (i = 0; i < NVLANS; i++) {
        cfg.vlan[i].vid = 4094 - i; cfg.vlan[i].untagged = i ? 0 : 0x0FF; cfg.vlan[i].tagged = i ? 0x1FF : 0x100;
        strcpy(cfg.vlan[i].name, "vlan name of 15"); 
    }
    cfg.mgmt_vid = 4094; cfg.qinq_tpid = 0x9100; cfg.leds_off = 1;
    check(cfg_validate(&cfg, &why) == 0, "full config is valid");
    check(cfg_save() == 0, "save full config");
    memcpy(&a, &cfg, sizeof a);
    check(cfg_load() == 0 && !memcmp(&a, &cfg, sizeof a - 4), "full config loads");
    {   /* the same as 0.13.0 saved it: without the four bytes after igmp_router */
        uint8_t *s = (uint8_t *)flash + CFG_SLOT0_ADDR;
        uint32_t crc;
        if (((struct config *)s)->seq != cfg.seq) s = (uint8_t *)flash + CFG_SLOT1_ADDR;
        memcpy(txt, s, 88);
        memcpy(txt + 88, s + 92, sizeof cfg - 92);
        ((struct config *)txt)->version = 2;
        ((struct config *)txt)->size = sizeof cfg - 4;
        crc = crc32(txt, sizeof cfg - 8);
        memcpy(txt + sizeof cfg - 8, &crc, 4);
        memset(s, 0xFF, FLASH_PAGE); memcpy(s, txt, sizeof cfg - 4);
        cfg_defaults(&cfg);
        check(cfg_load() == 0 && !cfg.leds_off, "0.13.0 settings load");
        cfg.leds_off = 1; cfg.version = a.version; cfg.size = a.size;
        check(!memcmp(&a, &cfg, sizeof a - 4), "0.13.0 settings are the same");
    }
    buf_init(&o, txt, TCP_BUF - TCP_HDR_RES);
    cfgtext_export(&o, &cfg);
    check(!o.overflow, "export fits a response");
    printf("full export %u of %u bytes, config %u of %u\n", o.len, o.cap, (unsigned)sizeof cfg, CFG_SLOT_MAX);
    strcpy(txt + o.len, cfgtext_notes);
    cfg_defaults(&b);
    strcpy(b.password, a.password); b.cpu_limit_kbps = a.cpu_limit_kbps;
    why = import(&b, txt);
    check(!why, why ? why : "");
    check(!memcmp(&a.hostname, &b.hostname, sizeof a - 16), "import gives the same config");

    /* partial and wrong files */
    cfg_defaults(&b);
    check(!line(&b, "\r\n  # note\r\nLAN2=off,100full,on,3,500,0,desk \r\n") && !b.port[1].enabled && b.port[1].speed == 4
          && b.port[1].in_limit == 16 && streq(b.port[1].name, "desk") && b.vlan[0].vid == 1, "one port line");
    check(!line(&b, "vlan=1,UUUUUUUUU,\nvlan=5,--------T,cams") && b.vlan[1].tagged == 0x100 && b.vlan[0].untagged == 0x1FF, "VLAN lines");
    check(!line(&b, "customers=C--------") && !line(&b, "qinq=88a8") && b.qinq_customer == 1 && cfg_validate(&b, &why) == 0, "customer port");
    b.vlan[1].tagged |= 1;
    check(cfg_validate(&b, &why) != 0, "tagged customer port is refused");
    check(line(&b, "vlan=1,UUU,x") && line(&b, "vlan=0,UUUUUUUUU,x") && line(&b, "vlan=2,UUUUUUUUUU,x"), "bad VLAN lines");
    check(line(&b, "LAN9=on,auto,on,0,0,0,") && line(&b, "LAN1=on,auto,on,8,0,0,") && line(&b, "LAN1=on,auto,on,0,2000000,0,")
          && line(&b, "LAN1=on") && line(&b, "Fiber=on,100full,on,0,0,0,"), "bad port lines");
    check(line(&b, "nonsense") && line(&b, "colour=red") && line(&b, "qos=maybe") && line(&b, "ip=1.2.3")
          && line(&b, "mgmt=70000") && line(&b, "customers=C"), "bad settings");
    printf(bad ? "cfgtest FAILED\n" : "cfgtest ok\n");
    return bad;
}
