/*
 * Configuration: defaults, validation and storage in internal flash.
 *
 * Two slots (board.h). A save erases the older slot and programs it with
 * a higher sequence number, so a power cut during a save leaves the
 * previous config intact. It also means that after an update from the old
 * format the first save leaves the old copy in place for the old firmware.
 */
#include "board.h"
#include "sys.h"
#include "fmt.h"
#include "config.h"
#include "flash.h"

struct config cfg;

const char *const port_names[NPORTS] = {
    "LAN1", "LAN2", "LAN3", "LAN4", "LAN5", "LAN6", "LAN7", "LAN8", "Fiber"
};

uint32_t crc32(const void *data, unsigned len)
{
    const uint8_t *p = data;
    uint32_t c = 0xFFFFFFFFu;
    int k;

    while (len--) {
        c ^= *p++;
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

void cfg_defaults(struct config *c)
{
    static const uint8_t ip[4] = DEFAULT_IP, mask[4] = DEFAULT_MASK, gw[4] = DEFAULT_GW;
    int i;

    memset(c, 0, sizeof(*c));
    c->magic = CFG_MAGIC;
    c->version = CFG_VERSION;
    c->size = sizeof(*c);
    strlcpy_(c->hostname, "kojot-switch", sizeof(c->hostname));
    strlcpy_(c->password, "admin", sizeof(c->password));
    c->dhcp = 1;                /* the address below is the fallback */
    memcpy(c->ip, ip, 4);
    memcpy(c->mask, mask, 4);
    memcpy(c->gw, gw, 4);
    c->mgmt_vid = 1;
    c->fiber_mode = FIBER_AUTO;
    c->storm_kbps = 0;
    c->cpu_limit_kbps = 20000;
    for (i = 0; i < NPORTS; i++) {
        c->port[i].enabled = 1;
        c->port[i].speed = SPEED_AUTO;
        c->port[i].flowctl = 1;
    }
    c->igmp_router = PORT_FIBER;
    c->vlan[0].vid = 1;
    c->vlan[0].untagged = PORTMASK_ALL;
    strlcpy_(c->vlan[0].name, "default", sizeof(c->vlan[0].name));
}

int cfg_set_limit(uint16_t *limit, uint32_t kbps)
{
    if (kbps > RATE_MAX_KBPS)
        return -1;
    if (kbps && kbps < RATE_UNIT_KBPS)
        kbps = RATE_UNIT_KBPS;
    *limit = (uint16_t)((kbps + RATE_UNIT_KBPS / 2u) / RATE_UNIT_KBPS);
    return 0;
}

uint16_t cfg_port_pvid(const struct config *c, int port)
{
    int v;
    for (v = 0; v < NVLANS; v++)
        if (c->vlan[v].vid && (c->vlan[v].untagged & (1u << port)))
            return c->vlan[v].vid;
    return 0;
}

int cfg_validate(const struct config *c, const char **why)
{
    int v, w, p, mgmt_ok = 0;

    *why = "";
    for (v = 0; v < NVLANS; v++) {
        const struct vlan_cfg *a = &c->vlan[v];
        if (!a->vid)
            continue;
        if (a->vid > 4094) { *why = "VLAN ID must be 1-4094"; return -1; }
        if ((a->untagged | a->tagged) & ~PORTMASK_ALL) { *why = "bad port mask"; return -1; }
        if (a->untagged & a->tagged) { *why = "a port can't be tagged and untagged in one VLAN"; return -1; }
        for (w = v + 1; w < NVLANS; w++)
            if (c->vlan[w].vid == a->vid) { *why = "duplicate VLAN ID"; return -1; }
        if (a->vid == c->mgmt_vid)
            mgmt_ok = 1;
    }
    for (p = 0; p < NPORTS; p++) {
        int n = 0;
        for (v = 0; v < NVLANS; v++)
            if (c->vlan[v].vid && (c->vlan[v].untagged & (1u << p)))
                n++;
        if (n > 1) { *why = "a port can be untagged in only one VLAN"; return -1; }
        if (c->port[p].speed > SPEED_1000F) { *why = "bad speed"; return -1; }
        if (c->port[p].prio > 7) { *why = "priority must be 0-7"; return -1; }
        if (c->port[p].in_limit > RATE_MAX_KBPS / RATE_UNIT_KBPS
            || c->port[p].out_limit > RATE_MAX_KBPS / RATE_UNIT_KBPS) {
            *why = "bandwidth limit above 1 Gb/s"; return -1;
        }
        if (c->qinq_tpid && (c->qinq_customer & (1u << p))) {
            int tagged = 0;
            for (v = 0; v < NVLANS; v++)
                if (c->vlan[v].vid && (c->vlan[v].tagged & (1u << p)))
                    tagged = 1;
            if (n != 1 || tagged) {
                *why = "a QinQ customer port must be untagged in one VLAN and tagged in none";
                return -1;
            }
        }
    }
    if (!mgmt_ok) { *why = "management VLAN must exist in the VLAN table"; return -1; }
    if (c->fiber_mode > FIBER_100) { *why = "bad fiber mode"; return -1; }
    if (c->qos > QOS_DSCP) { *why = "bad QoS mode"; return -1; }
    if (c->igmp_router >= NPORTS) { *why = "bad router port"; return -1; }
    if (c->qinq_customer & ~PORTMASK_ALL) { *why = "bad port mask"; return -1; }
    if (c->qinq_tpid && c->qinq_tpid != 0x88A8 && c->qinq_tpid != 0x8100 && c->qinq_tpid != 0x9100) {
        *why = "QinQ tag type must be 88a8, 8100 or 9100"; return -1;
    }
    if (!c->dhcp && (c->ip[0] == 0 || c->ip[0] >= 224)) { *why = "bad IP address"; return -1; }
    return 0;
}

/* --------------------------------------------------------------- flash */

/* What firmware 0.12 and older saved. Shorter port entries, no settings
 * for priority, bandwidth, snooping or QinQ, always 16 VLANs. */
struct config_v1 {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint32_t seq;
    char     hostname[24];
    char     password[24];
    uint8_t  dhcp;
    uint8_t  ip[4], mask[4], gw[4];
    uint8_t  pad0;
    uint16_t mgmt_vid;
    uint8_t  fiber_mode;
    uint8_t  pad1;
    uint16_t storm_kbps;
    uint16_t cpu_limit_kbps;
    uint16_t pad2;
    struct {
        uint8_t enabled, speed, flowctl, pad;
        char    name[16];
    } port[NPORTS];
    struct vlan_cfg vlan[16];
    uint32_t crc;
};

#define VLAN_OFF    ((unsigned)__builtin_offsetof(struct config, vlan))
#define HEAD_V2     88u       /* version 2 had port[] here; the same up to this point */
#define SAVED_MAX   64u       /* no board stores more VLANs than this */

/* how much longer the current format is in front of vlan[] */
static unsigned missing(const struct config *c)
{
    return c->version == 2 ? __builtin_offsetof(struct config, port) - HEAD_V2 : 0;
}

static const struct config *slot_ptr(int i)
{
    return (const struct config *)(flash_mem() + (i ? CFG_SLOT1_ADDR : CFG_SLOT0_ADDR));
}

/* magic, version, size and seq are at the same place in both formats, the
 * CRC is always the last word */
static int slot_valid(const struct config *c)
{
    if (c->magic != CFG_MAGIC)
        return 0;
    if (c->version == 1) {
        if (c->size != sizeof(struct config_v1))
            return 0;
    } else if (c->version == CFG_VERSION || c->version == 2) {
        unsigned off = VLAN_OFF - missing(c) + 4u, n = c->size - off;
        if (c->size < off || n % sizeof(struct vlan_cfg)
            || n / sizeof(struct vlan_cfg) > SAVED_MAX || c->size > CFG_SLOT_MAX)
            return 0;
    } else {
        return 0;
    }
    return *(const uint32_t *)((const uint8_t *)c + c->size - 4) == crc32(c, c->size - 4u);
}

/* copy a valid slot to cfg, converting the old format */
static int slot_load(const struct config *s)
{
    const struct vlan_cfg *sv = (const struct vlan_cfg *)((const uint8_t *)s + VLAN_OFF - missing(s));
    unsigned i, n;

    cfg_defaults(&cfg);
    if (s->version == 1) {
        const struct config_v1 *o = (const struct config_v1 *)s;
        /* hostname up to and including gw: the same in both */
        memcpy(cfg.hostname, o->hostname, __builtin_offsetof(struct config_v1, pad0)
                                          - __builtin_offsetof(struct config_v1, hostname));
        cfg.mgmt_vid = o->mgmt_vid;
        cfg.fiber_mode = o->fiber_mode;
        cfg.storm_kbps = o->storm_kbps;
        cfg.cpu_limit_kbps = o->cpu_limit_kbps;
        for (i = 0; i < NPORTS; i++) {
            cfg.port[i].enabled = o->port[i].enabled;
            cfg.port[i].speed = o->port[i].speed;
            cfg.port[i].flowctl = o->port[i].flowctl;
            memcpy(cfg.port[i].name, o->port[i].name, sizeof(cfg.port[i].name));
        }
        memcpy(cfg.vlan, o->vlan, sizeof(o->vlan));
        return 0;
    }
    n = (s->size - (VLAN_OFF - missing(s)) - 4u) / sizeof(struct vlan_cfg);
    for (i = NVLANS; i < n; i++)
        if (sv[i].vid)
            return -1;                      /* more VLANs than this build can hold */
    memcpy(&cfg, s, HEAD_V2);
    if (s->version != 2) {
        cfg.leds_off = s->leds_off;
        memcpy(cfg.port, s->port, sizeof(cfg.port));
    } else {
        memcpy(cfg.port, (const uint8_t *)s + HEAD_V2, sizeof(cfg.port));
    }
    memset(cfg.vlan, 0, sizeof(cfg.vlan));
    memcpy(cfg.vlan, sv, (n < NVLANS ? n : NVLANS) * sizeof(struct vlan_cfg));
    return 0;
}

int cfg_from_flash;

int cfg_load(void)
{
    const struct config *a = slot_ptr(0), *b = slot_ptr(1), *best = 0;
    const char *why;

    if (slot_valid(a))
        best = a;
    if (slot_valid(b) && (!best || (int32_t)(b->seq - best->seq) > 0))
        best = b;
    if (best && slot_load(best) == 0 && cfg_validate(&cfg, &why) == 0) {
        cfg_from_flash = 1;
        return 0;
    }
    cfg_defaults(&cfg);
    return -1;
}

int cfg_save(void)
{
    const struct config *a = slot_ptr(0), *b = slot_ptr(1);
    uint32_t addr, seq = 0;
    const uint32_t *src;
    unsigned i, words;
    int target;

    if (sizeof(struct config) > CFG_SLOT_MAX)
        return -1;
    if (slot_valid(a)) seq = a->seq;
    if (slot_valid(b) && (int32_t)(b->seq - seq) > 0) seq = b->seq;
    /* write the slot that does not hold the newest config */
    if (slot_valid(a) && a->seq == seq)
        target = 1;
    else
        target = 0;
    addr = target ? CFG_SLOT1_ADDR : CFG_SLOT0_ADDR;

    cfg.magic = CFG_MAGIC;
    cfg.version = CFG_VERSION;
    cfg.size = sizeof(cfg);
    cfg.seq = seq + 1u;
    cfg.crc = crc32(&cfg, sizeof(cfg) - 4);

    if (flash_init())
        return -2;
    if (flash_erase_page(addr))
        return -3;
    src = (const uint32_t *)&cfg;
    words = (sizeof(cfg) + 3u) / 4u;
    for (i = 0; i < words; i++)
        if (flash_program(addr + 4u * i, src[i]))
            return -4;
    if (memcmp(flash_mem() + addr, &cfg, sizeof(cfg)))
        return -5;
    cfg_from_flash = 1;
    return 0;
}
