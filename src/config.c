/*
 * Configuration: defaults, validation and storage in internal flash.
 *
 * Two slots (board.h). A save erases the older slot and programs it with
 * a higher sequence number, so a power cut during a save leaves the
 * previous config intact.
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
    c->vlan[0].vid = 1;
    c->vlan[0].untagged = PORTMASK_ALL;
    strlcpy_(c->vlan[0].name, "default", sizeof(c->vlan[0].name));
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
    }
    if (!mgmt_ok) { *why = "management VLAN must exist in the VLAN table"; return -1; }
    if (c->fiber_mode > FIBER_100) { *why = "bad fiber mode"; return -1; }
    if (!c->dhcp && (c->ip[0] == 0 || c->ip[0] >= 224)) { *why = "bad IP address"; return -1; }
    return 0;
}

/* --------------------------------------------------------------- flash */

static const struct config *slot_ptr(int i)
{
    return (const struct config *)(flash_mem() + (i ? CFG_SLOT1_ADDR : CFG_SLOT0_ADDR));
}

static int slot_valid(const struct config *c)
{
    return c->magic == CFG_MAGIC && c->version == CFG_VERSION
        && c->size == sizeof(struct config)
        && c->crc == crc32(c, sizeof(struct config) - 4);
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
    if (best) {
        memcpy(&cfg, best, sizeof(cfg));
        if (cfg_validate(&cfg, &why) == 0) {
            cfg_from_flash = 1;
            return 0;
        }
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
