/*
 * Switch fabric: two AR8328s joined by a port-5 <-> port-5 RGMII trunk.
 *
 *   chip 0: port 0 = MCU (MII, 100/full), ports 1-4 = LAN5-8, port 5 = trunk
 *   chip 1: port 0 = fiber (RGMII via PHY at MDIO 7), ports 1-4 = LAN1-4,
 *           port 5 = trunk
 *   port 6 is unused on both chips and kept disabled.
 *
 * Differences from the stock firmware, on purpose:
 *   - no Atheros header on the CPU port: MCU frames go through normal
 *     address lookup and VLAN rules (stock sent every frame with
 *     "bypass lookup" to all ports),
 *   - 802.1Q in secure mode on every port, the trunk carries every VLAN
 *     tagged, the CPU port is an untagged member of the management VLAN
 *     only,
 *   - traffic the MCU can send is rate limited in the switch,
 *   - a wrong chip id is reported, not answered with "stop".
 */
#include "board.h"
#include "sys.h"
#include "fmt.h"
#include "uart.h"
#include "gpio.h"
#include "mdio.h"
#include "ar8328.h"
#include "switch.h"

struct port_state port_state[NPORTS];
struct port_stats port_stats[NPORTS];
uint8_t switch_ok[2];
uint8_t switch_rev[2];
uint8_t fiber_mode_now = FIBER_1000;

/* front port -> (chip, hw port) */
static const uint8_t fp_map[NPORTS][2] = {
    { 1, 1 }, { 1, 2 }, { 1, 3 }, { 1, 4 },      /* LAN1-4 */
    { 0, 1 }, { 0, 2 }, { 0, 3 }, { 0, 4 },      /* LAN5-8 */
    { 1, 0 },                                    /* fiber  */
};
#define CPU_PORT    0
#define TRUNK_PORT  5
#define UNUSED_PORT 6

int fp_chip(int fp)   { return fp_map[fp][0]; }
int fp_hwport(int fp) { return fp_map[fp][1]; }

static struct gpio_pin rst_chip[2], rst_fiber;

/* what was last written to each LAN PHY, to avoid needless link bounces */
static uint16_t phy_last[NPORTS][3];

/* ------------------------------------------------------------- fiber */

enum { FB_OFF, FB_RESET, FB_WAIT, FB_RUN };
static uint8_t fb_state = FB_OFF, fb_wanted = FIBER_AUTO, fb_enabled = 1;
static uint32_t fb_t0, fb_down_since;

static void fiber_start(uint8_t mode_now)
{
    fiber_mode_now = mode_now;
    gpio_write(&rst_fiber, 0);
    fb_t0 = millis();
    fb_state = FB_RESET;
}

static void fiber_configure(void)
{
    const int b = FIBER_PHY_BUS, a = FIBER_PHY_ADDR;

    phy_mmd_write(b, a, 7, 0x8011, 0xF336);
    if (fiber_mode_now == FIBER_100) {
        mdio_write(b, a, 31, 0x0006);           /* 100BASE-FX */
        mdelay(10);
        mdio_write(b, a, 0, 0x2100);            /* 100/full, no AN */
        ar_write(1, AR_PAD0, 0x05300000);       /* RGMII, RX clock delay 3 */
        ar_write(1, AR_PORT_STATUS(0), 0x4D);   /* 100/full, MACs on */
    } else {
        mdio_write(b, a, 0, 0x0140);            /* 1000/full, no AN */
        phy_dbg_write(b, a, 5, 0x0100);         /* RGMII TX clock delay */
        ar_write(1, AR_PAD0, 0x04000000);       /* RGMII */
        ar_write(1, AR_PORT_STATUS(0), 0x4E);   /* 1000/full, MACs on */
    }
}

static int fiber_link(void)
{
    uint16_t v;
    if (mdio_read(FIBER_PHY_BUS, FIBER_PHY_ADDR, 17, &v) || v == 0xFFFF)
        return 0;
    return (v >> 10) & 1;                       /* real-time link */
}

static void fiber_poll(void)
{
    uint32_t now = millis();

    switch (fb_state) {
    case FB_RESET:
        if (now - fb_t0 >= FIBER_RESET_LOW_MS) {
            gpio_write(&rst_fiber, 1);
            fb_t0 = now;
            fb_state = FB_WAIT;
        }
        break;
    case FB_WAIT:
        if (now - fb_t0 >= FIBER_RESET_WAIT_MS) {
            fiber_configure();
            fb_down_since = now;
            fb_state = FB_RUN;
        }
        break;
    case FB_RUN:
        if (port_state[PORT_FIBER].link) {
            fb_down_since = now;
        } else if (fb_wanted == FIBER_AUTO && now - fb_down_since >= 5000u) {
            /* like the stock firmware: try the other speed every 5 s */
            fiber_start(fiber_mode_now == FIBER_1000 ? FIBER_100 : FIBER_1000);
        }
        break;
    default:
        break;
    }
}

static void fiber_set(uint8_t wanted, uint8_t enabled)
{
    if (!enabled) {
        gpio_write(&rst_fiber, 0);              /* hold the PHY/optics in reset */
        fb_state = FB_OFF;
    } else if (fb_state == FB_OFF || wanted != fb_wanted
               || (wanted != FIBER_AUTO && wanted != fiber_mode_now)) {
        fiber_start(wanted == FIBER_100 ? FIBER_100 : FIBER_1000);
    }
    fb_wanted = wanted;
    fb_enabled = enabled;
}

/* -------------------------------------------------------------- init */

static void reset_chips(void)
{
    int i;

    printf("switch: reset (" PIN_RST_CHIP0 "/" PIN_RST_CHIP1 " low %u ms, then wait %u ms)\n",
           SW_RESET_LOW_MS, SW_RESET_WAIT_MS);
    for (i = 0; i < 2; i++)
        gpio_output(&rst_chip[i], 0);
    mdelay(SW_RESET_LOW_MS);
    for (i = 0; i < 2; i++)
        gpio_write(&rst_chip[i], 1);
    mdelay(SW_RESET_WAIT_MS);
}

/* PHY fix-ups the Linux/OpenWrt ar8327 driver applies to rev 2 parts */
static void phy_fixup(int chip, int phy)
{
    phy_mmd_write(chip, phy, 7, 0x3c, 0x0);     /* no EEE advertisement */
    phy_mmd_write(chip, phy, 3, 0x800d, 0x803f);
    phy_dbg_write(chip, phy, 0x3d, 0x6860);
    phy_dbg_write(chip, phy, 0x05, 0x2c46);
    phy_dbg_write(chip, phy, 0x3c, 0x6000);
}

void switch_set_mac(const uint8_t *mac)
{
    int chip;
    for (chip = 0; chip < 2; chip++) {
        ar_write(chip, AR_MAC_ADDR1, ((uint32_t)mac[0] << 24) | ((uint32_t)mac[1] << 16)
                                   | ((uint32_t)mac[2] << 8) | mac[3]);
        ar_write(chip, AR_MAC_ADDR0, ((uint32_t)mac[4] << 8) | mac[5]);
    }
}

static int init_chip(int chip)
{
    uint32_t id = ar_rd(chip, AR_MASK_CTRL);
    int p;

    STATUS->sw_id[chip] = id;
    if (((id >> 8) & 0xFF) != 0x12) {
        printf("switch: chip %d id %08x, expected 0x12xx: not configured\n", chip, id);
        return -1;
    }
    switch_ok[chip] = 1;
    switch_rev[chip] = (uint8_t)id;
    printf("switch: chip %d AR8328 rev %u\n", chip, id & 0xFF);

    ar_write(chip, AR_MODULE_EN, 0x00000001);           /* MIB counters on */
    ar_write(chip, AR_LED_CTRL1, 0xF833F833);           /* stock LED setup */
    ar_write(chip, AR_LED_CTRL2, 0xCC00CC00);
    ar_write(chip, AR_HEADER_CTRL, 0);

    /* trunk: RGMII, TX clock delay, forced 1000/full (stock values) */
    ar_write(chip, AR_PAD5, 0x06C00000);
    ar_rmw(chip, AR_PORT_STATUS(TRUNK_PORT), PS_LINK_EN | 0x7F, 0x4E);

    /* port 6 is not wired to anything we use: MAC off, port disabled */
    ar_write(chip, AR_PORT_STATUS(UNUSED_PORT), 0);
    ar_write(chip, AR_PORT_LOOKUP(UNUSED_PORT), LK_STATE(LK_STATE_DISABLED));

    if (chip == 0) {
        /* CPU port: MII PHY mode toward the MCU's FEC, 100/full, no header */
        ar_write(0, AR_PAD0, BOARD_CPU_PAD0);
        ar_write(0, AR_PORT_STATUS(CPU_PORT), 0x4D);
        ar_write(0, AR_PORT_HEADER(CPU_PORT), 0);
        ar_rmw(0, AR_FWD_CTRL0, 1u << 10, 0);           /* CPU_PORT_EN off */
    }

    /* LAN PHY MACs: off for 100 ms before (re)configuring, as OpenWrt does */
    for (p = 1; p <= 4; p++)
        ar_write(chip, AR_PORT_STATUS(p), 0);
    mdelay(100);
    for (p = 1; p <= 4; p++) {
        if (switch_rev[chip] == 2)
            phy_fixup(chip, p - 1);
        ar_write(chip, AR_PORT_STATUS(p), PS_LINK_EN | PS_FLOW_LINK_EN);
        ar_write(chip, AR_PORT_HEADER(p), 0);
    }
    ar_write(chip, AR_PORT_HEADER(TRUNK_PORT), 0);

    /* flood broadcast / unknown uni- and multicast to ports 0-5;
     * VLAN membership decides where they really go */
    ar_write(chip, AR_FWD_CTRL1, (0x3Fu << 16) | (0x3Fu << 8) | 0x3Fu);

    ar_write(chip, AR_MIB_FUNC, (1u << 24) | (1u << 20)); /* flush, keep on read */
    return 0;
}

int switch_init(const uint8_t *mac)
{
    int r = 0, i;

    gpio_parse(PIN_RST_CHIP0, &rst_chip[0]);
    gpio_parse(PIN_RST_CHIP1, &rst_chip[1]);
    gpio_parse(PIN_RST_FIBER, &rst_fiber);
    gpio_output(&rst_fiber, 0);                 /* fiber PHY held until configured */

    reset_chips();
    for (i = 0; i < 2; i++)
        if (init_chip(i))
            r = -1;
    if (switch_ok[0] && switch_ok[1])
        switch_set_mac(mac);
    for (i = 0; i < NPORTS; i++)
        phy_last[i][0] = phy_last[i][1] = phy_last[i][2] = 0xFFFF;
    return r;
}

/* ------------------------------------------------------------- apply */

static void phy_apply(int fp, const struct port_cfg *pc)
{
    int chip = fp_chip(fp), phy = fp_hwport(fp) - 1;
    uint16_t anar = 0x0001, gctl = 0, bmcr;

    switch (pc->speed) {
    case SPEED_10H:   anar |= 0x0020; break;
    case SPEED_10F:   anar |= 0x0040; break;
    case SPEED_100H:  anar |= 0x0080; break;
    case SPEED_100F:  anar |= 0x0100; break;
    case SPEED_1000F: gctl = 0x0200;  break;
    default:          anar |= 0x01E0; gctl = 0x0200; break;
    }
    if (pc->flowctl)
        anar |= 0x0C00;                          /* pause + asymmetric pause */
    bmcr = pc->enabled ? 0x1000 : 0x1800;        /* AN on / AN on + power down */

    if (phy_last[fp][0] == anar && phy_last[fp][1] == gctl && phy_last[fp][2] == bmcr)
        return;
    mdio_write(chip, phy, 4, anar);
    mdio_write(chip, phy, 9, gctl);
    mdio_write(chip, phy, 0, (uint16_t)(bmcr | (pc->enabled ? 0x0200 : 0)));  /* restart AN */
    phy_last[fp][0] = anar;
    phy_last[fp][1] = gctl;
    phy_last[fp][2] = bmcr;
}

static void set_rate(int chip, int port, uint32_t kbps, uint32_t types, uint32_t slot)
{
    uint32_t cir = kbps / 32u;

    if (!kbps || !types) {
        ar_write(chip, AR_ING_RATE2(port), 0);
        ar_write(chip, AR_ING_RATE0(port), (0x18u << 24) | (1u << 22) | 0x7FFF);
        return;
    }
    if (cir < 1) cir = 1;
    if (cir > 0x7FFE) cir = 0x7FFE;
    ar_write(chip, AR_ING_RATE0(port), (0x18u << 24) | (slot << 22) | (4u << 15) | cir);
    ar_write(chip, AR_ING_RATE2(port), types);
}

static void vtu_load(int chip, uint16_t vid, uint32_t func0)
{
    if (ar_wait(chip, AR_VTU_FUNC1, VTU1_BUSY, 0))
        return;
    ar_write(chip, AR_VTU_FUNC0, func0);
    ar_write(chip, AR_VTU_FUNC1, VTU1_BUSY | VTU1_VID(vid) | VTU1_LOAD);
    ar_wait(chip, AR_VTU_FUNC1, VTU1_BUSY, 0);
}

static void vtu_program(const struct config *c)
{
    int chip, v, fp;

    for (chip = 0; chip < 2; chip++) {
        if (!switch_ok[chip])
            continue;
        ar_wait(chip, AR_VTU_FUNC1, VTU1_BUSY, 0);
        ar_write(chip, AR_VTU_FUNC1, VTU1_BUSY | VTU1_FLUSH);
        ar_wait(chip, AR_VTU_FUNC1, VTU1_BUSY, 0);
    }
    for (v = 0; v < NVLANS; v++) {
        const struct vlan_cfg *vl = &c->vlan[v];
        uint32_t f[2];
        if (!vl->vid)
            continue;
        for (chip = 0; chip < 2; chip++) {
            int p;
            f[chip] = VTU0_VALID | VTU0_IVL;
            for (p = 0; p < 7; p++) {
                int mode = EG_NOT;
                if (p == TRUNK_PORT)
                    mode = EG_TAG;
                else if (chip == 0 && p == CPU_PORT)
                    mode = (vl->vid == c->mgmt_vid) ? EG_UNTAG : EG_NOT;
                f[chip] |= VTU0_EG(p, mode);
            }
        }
        for (fp = 0; fp < NPORTS; fp++) {
            int mode = EG_NOT, chip2 = fp_chip(fp), p = fp_hwport(fp);
            if (vl->untagged & (1u << fp)) mode = EG_UNTAG;
            else if (vl->tagged & (1u << fp)) mode = EG_TAG;
            f[chip2] = (f[chip2] & ~VTU0_EG(p, 3)) | VTU0_EG(p, mode);
        }
        for (chip = 0; chip < 2; chip++)
            if (switch_ok[chip])
                vtu_load(chip, vl->vid, f[chip]);
    }
}

void switch_apply(const struct config *c)
{
    int fp, chip;
    uint32_t base;

    for (chip = 0; chip < 2; chip++) {
        if (!switch_ok[chip])
            continue;
        /* trunk: member of everything, every VLAN tagged */
        ar_write(chip, AR_PORT_VLAN0(TRUNK_PORT), (1u << 16) | 1u);
        ar_write(chip, AR_PORT_VLAN1(TRUNK_PORT), 1u << 6);
        ar_write(chip, AR_PORT_LOOKUP(TRUNK_PORT),
                 0x1Fu | LK_VLAN_SECURE | LK_STATE(LK_STATE_FORWARD) | LK_LEARN);
        set_rate(chip, TRUNK_PORT, 0, 0, 0);
    }
    if (switch_ok[0]) {
        /* CPU port: untagged in the management VLAN, rate limited */
        ar_write(0, AR_PORT_VLAN0(CPU_PORT), ((uint32_t)c->mgmt_vid << 16) | c->mgmt_vid);
        ar_write(0, AR_PORT_VLAN1(CPU_PORT), 1u << 6);
        ar_write(0, AR_PORT_LOOKUP(CPU_PORT),
                 0x3Eu | LK_VLAN_SECURE | LK_STATE(LK_STATE_FORWARD) | LK_LEARN);
        set_rate(0, CPU_PORT, c->cpu_limit_kbps, 0xFF00u, 1);   /* all frame types, 1 ms slot */
    }

    for (fp = 0; fp < NPORTS; fp++) {
        const struct port_cfg *pc = &c->port[fp];
        int p = fp_hwport(fp);
        uint16_t pvid = cfg_port_pvid(c, fp);

        chip = fp_chip(fp);
        if (!switch_ok[chip])
            continue;
        base = 0x3Fu & ~(1u << p);
        ar_write(chip, AR_PORT_VLAN0(p), ((uint32_t)(pvid ? pvid : 1) << 16) | (pvid ? pvid : 1));
        /* VLAN propagation on; no untagged VLAN -> accept tagged frames only */
        ar_write(chip, AR_PORT_VLAN1(p), (1u << 6) | (pvid ? 0 : (1u << 2)));
        ar_write(chip, AR_PORT_LOOKUP(p), base | LK_VLAN_SECURE | LK_LEARN
                 | LK_STATE(pc->enabled ? LK_STATE_FORWARD : LK_STATE_DISABLED));
        /* broadcast + unknown uni/multicast storm limit, 100 ms slot */
        set_rate(chip, p, c->storm_kbps, (1u << 11) | (1u << 12) | (1u << 13), 3);
        if (fp == PORT_FIBER)
            fiber_set(c->fiber_mode, pc->enabled);
        else
            phy_apply(fp, pc);
    }

    vtu_program(c);
    for (chip = 0; chip < 2; chip++)
        if (switch_ok[chip]) {
            ar_wait(chip, AR_ATU_FUNC, 1u << 31, 0);
            ar_write(chip, AR_ATU_FUNC, (1u << 31) | 4u);   /* flush learned entries */
        }
}

/* -------------------------------------------------------------- poll */

static void read_link(int fp)
{
    struct port_state *s = &port_state[fp];
    struct port_state old = *s;
    uint32_t st;

    if (fp == PORT_FIBER) {
        s->link = (fb_state == FB_RUN) ? (uint8_t)fiber_link() : 0;
        s->speed = fiber_mode_now == FIBER_100 ? 100 : 1000;
        s->duplex = 1;
        s->flow = 0;
    } else {
        if (!switch_ok[fp_chip(fp)] || ar_read(fp_chip(fp), AR_PORT_STATUS(fp_hwport(fp)), &st))
            st = 0;
        s->link = (st & PS_LINK) != 0;
        s->speed = (st & 3u) == 2 ? 1000 : (st & 3u) == 1 ? 100 : 10;
        s->duplex = (st & PS_DUPLEX) != 0;
        s->flow = (st & (PS_TXFLOW_AUTO | PS_RXFLOW_AUTO)) != 0;
    }
    if (old.link != s->link) {
        if (s->link)
            printf("%s: link up, %u Mb/s %s duplex\n", port_names[fp], s->speed,
                   s->duplex ? "full" : "half");
        else
            printf("%s: link down\n", port_names[fp]);
    }
}

static uint32_t mib32(int chip, int p, uint32_t off)
{
    uint32_t v;
    return ar_read(chip, AR_MIB(p, off), &v) ? 0 : v;
}

static uint32_t mib_sum(int chip, int p, uint32_t from, uint32_t to)
{
    uint32_t s = 0;
    for (; from <= to; from += 4)
        s += mib32(chip, p, from);
    return s;
}

static void read_mib(int fp)
{
    struct port_stats *m = &port_stats[fp];
    int chip = fp_chip(fp), p = fp_hwport(fp);

    if (!switch_ok[chip])
        return;
    m->rx_bcast    = mib32(chip, p, 0x00);
    m->rx_mcast    = mib32(chip, p, 0x08);
    m->rx_pkts     = mib_sum(chip, p, 0x1C, 0x38);
    m->rx_bytes_lo = mib32(chip, p, 0x3C);
    m->rx_bytes_hi = mib32(chip, p, 0x40);
    m->rx_err      = mib32(chip, p, 0x0C) + mib32(chip, p, 0x10) + mib32(chip, p, 0x18)
                   + mib32(chip, p, 0x38);
    m->rx_drop     = mib32(chip, p, 0x4C) + mib32(chip, p, 0x50);
    m->tx_bcast    = mib32(chip, p, 0x54);
    m->tx_mcast    = mib32(chip, p, 0x5C);
    m->tx_pkts     = mib_sum(chip, p, 0x64, 0x7C);
    m->tx_bytes_lo = mib32(chip, p, 0x84);
    m->tx_bytes_hi = mib32(chip, p, 0x88);
    m->tx_err      = mib32(chip, p, 0x60) + mib32(chip, p, 0x90) + mib32(chip, p, 0xA4);
}

static void mib_capture(int chip)
{
    if (!switch_ok[chip])
        return;
    ar_wait(chip, AR_MIB_FUNC, 1u << 17, 0);
    ar_write(chip, AR_MIB_FUNC, (3u << 24) | (1u << 20));
    ar_wait(chip, AR_MIB_FUNC, 1u << 17, 0);
}

void switch_clear_counters(void)
{
    int chip;
    for (chip = 0; chip < 2; chip++) {
        if (!switch_ok[chip])
            continue;
        ar_wait(chip, AR_MIB_FUNC, 1u << 17, 0);
        ar_write(chip, AR_MIB_FUNC, (1u << 24) | (1u << 20));
    }
    memset(port_stats, 0, sizeof(port_stats));
}

/* Spread the MDIO work: one port's link every 50 ms, one port's
 * counters every 200 ms (after a capture of its chip). */
void switch_poll(void)
{
    static uint32_t t_link, t_mib;
    static uint8_t link_i, mib_i;
    uint32_t now = millis();

    fiber_poll();
    if (now - t_link >= 50u) {
        t_link = now;
        read_link(link_i);
        link_i = (uint8_t)((link_i + 1) % NPORTS);
    }
    if (now - t_mib >= 200u) {
        t_mib = now;
        if (mib_i == 0) {
            mib_capture(0);
            mib_capture(1);
        }
        read_mib(mib_i);
        mib_i = (uint8_t)((mib_i + 1) % NPORTS);
    }
}

void switch_vtu_dump(void)
{
    int chip;

    for (chip = 0; chip < 2; chip++) {
        uint32_t vid = 0;
        int n;
        printf("chip %d VTU:\n", chip);
        for (n = 0; n < 64; n++) {
            uint32_t f0, f1;
            ar_wait(chip, AR_VTU_FUNC1, VTU1_BUSY, 0);
            ar_write(chip, AR_VTU_FUNC1, VTU1_BUSY | VTU1_VID(vid) | 5u);  /* get next */
            if (ar_wait(chip, AR_VTU_FUNC1, VTU1_BUSY, 0))
                break;
            f1 = ar_rd(chip, AR_VTU_FUNC1);
            f0 = ar_rd(chip, AR_VTU_FUNC0);
            vid = (f1 >> 16) & 0xFFF;
            if (!vid || !(f0 & VTU0_VALID))
                break;
            printf("  vid %4u  func0 %08x  ports:", vid, f0);
            {
                int p;
                for (p = 0; p < 7; p++)
                    printf(" %c", "=UT-"[(f0 >> (4 + 2 * p)) & 3]);
            }
            printf("\n");
        }
    }
}
