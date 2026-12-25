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

/* The PHY can take receiver noise for a 100BASE-FX link when no fiber is
 * plugged in: its signal detect input never goes low on these boards (1.4 V
 * without light, the PHY wants < 0.4 V). So a 100 link only counts after some
 * clean counter readings in a row, and is dropped again when nothing but
 * damaged frames comes in. */
#define FB_CLEAN_READS  3           /* counters are read every 1.8 s */
#define FB_MAX_ERRORS   10          /* on a link in use, without a good frame */
static uint8_t fb_clean;
static uint32_t fb_errors;

/* Auto mode has no negotiation, it tries both speeds in turn. The other end
 * may do the same, and then both should meet at 1000, not at 100:
 *   - a turn at 1000 is longer than a turn at 100 plus the two PHY resets, so
 *     the 1000 turns of two such ports always overlap;
 *   - the first clean signal at 100 only sets fb_seen100 and gives 1000 another
 *     turn. If there still is no link, the other end is fixed at 100, and the
 *     next turn at 100 may link. */
#define FB_TURN_1000_MS 8000u
#define FB_TURN_100_MS  5000u
#define FB_CHECK_100_MS 10000u      /* the turn that may link needs more time */
#define FB_SEEN_READS   2
static uint8_t fb_seen100;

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
    if (!((v >> 10) & 1)) {                     /* real-time link */
        fb_clean = 0;
        return 0;
    }
    return fiber_mode_now == FIBER_1000
           || (fb_clean >= FB_CLEAN_READS && (fb_wanted != FIBER_AUTO || fb_seen100));
}

/* Called with what the fiber port received since the last reading. */
static void fiber_check(uint32_t errors, int good)
{
    uint16_t v;

    if (fb_state != FB_RUN || fiber_mode_now != FIBER_100)
        return;
    fb_errors = good ? 0 : fb_errors + errors;
    if (fb_errors >= (fb_clean >= FB_CLEAN_READS ? FB_MAX_ERRORS : 1u)) {
        fb_clean = 0;
        fb_errors = 0;
    } else if (fb_clean < FB_CLEAN_READS
               && !mdio_read(FIBER_PHY_BUS, FIBER_PHY_ADDR, 17, &v)
               && v != 0xFFFF && ((v >> 10) & 1)) {
        fb_clean++;
        if (fb_wanted == FIBER_AUTO && !fb_seen100 && fb_clean >= FB_SEEN_READS) {
            fb_seen100 = 1;
            fiber_start(FIBER_1000);
        }
    }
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
            fb_clean = 0;
            fb_errors = 0;
            fb_state = FB_RUN;
        }
        break;
    case FB_RUN:
        if (port_state[PORT_FIBER].link) {
            fb_down_since = now;
            if (fiber_mode_now == FIBER_1000)
                fb_seen100 = 0;
        } else if (fb_wanted == FIBER_AUTO) {
            if (fiber_mode_now == FIBER_1000) {
                if (now - fb_down_since >= FB_TURN_1000_MS)
                    fiber_start(FIBER_100);
            } else if (now - fb_down_since >= (fb_seen100 && fb_clean ? FB_CHECK_100_MS
                                                                      : FB_TURN_100_MS)) {
                fb_seen100 = 0;
                fiber_start(FIBER_1000);
            }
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
        fb_seen100 = 0;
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
    ar_write(chip, AR_FWD_CTRL1, (0x3Fu << 16) | (0x3Fu << 8) | 0x3Fu);   /* see flood_ctrl() */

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

/* -------------------------------------------------- per-port settings */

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

/* Registers of an optional feature are left at their reset values until
 * it is switched on for the first time; from then on they are always
 * written, so switching it off works too. */
enum { USED_QOS = 1, USED_IN = 2, USED_OUT = 4, USED_IGMP = 8, USED_QINQ = 16, USED_LEDS = 32 };
static uint8_t used;

static int feature(uint8_t which, int on)
{
    if (on)
        used |= which;
    return used & which;
}

/* The ingress meter has two buckets that work side by side: C counts the
 * frame types in "types" (storm control, or the cap on the MCU's port),
 * E counts everything (the port's bandwidth limit). */
static void set_rate(int chip, int port, uint32_t kbps, uint32_t types, uint32_t slot, uint32_t in_limit)
{
    uint32_t cir = kbps / RATE_UNIT_KBPS, ctrl2 = 0;

    if (!kbps || !types) {
        ar_write(chip, AR_ING_RATE0(port), (0x18u << 24) | (1u << 22) | 0x7FFF);
    } else {
        if (cir < 1) cir = 1;
        if (cir > 0x7FFE) cir = 0x7FFE;
        ar_write(chip, AR_ING_RATE0(port), (0x18u << 24) | (slot << 22) | (4u << 15) | cir);
        ctrl2 = types;
    }
    if (feature(USED_IN, in_limit != 0)) {
        /* 1 ms slot; burst 16 KB, 32 KB from 10 Mbit/s, 128 KB from 100 Mbit/s */
        uint32_t burst = in_limit * RATE_UNIT_KBPS >= 100000u ? 6u
                       : in_limit * RATE_UNIT_KBPS >= 10000u ? 5u : 4u;
        ar_write(chip, AR_ING_RATE1(port),
                 (1u << 18) | (in_limit ? (burst << 15) | in_limit : 0x7FFFu));
        if (in_limit)
            ctrl2 |= 0xFFu;
    }
    ar_write(chip, AR_ING_RATE2(port), ctrl2);
}

/* egress limit for the whole port, programmed like the stock firmware does */
static void set_egress_rate(int chip, int port, uint32_t limit)
{
    if (!feature(USED_OUT, limit != 0))
        return;
    ar_write(chip, AR_EG_RATE(port, 0), limit ? limit : 0x7FFFu);
    ar_write(chip, AR_EG_RATE(port, 3), limit ? limit : 0x7FFFu);
    ar_write(chip, AR_EG_RATE(port, 6), 0);
    ar_write(chip, AR_EG_RATE(port, 7), (limit ? 1u << 3 : 0) | 2u);
}

/* Priority: 802.1p tag, or DSCP first and the tag for what isn't IP.
 * Four queues everywhere: 1,2 lowest, then 0,3, then 4,5, then 6,7. The
 * tag carries the priority over the trunk, and the second chip looks at
 * the DSCP again. */
static void qos_apply(const struct config *c)
{
    const uint32_t map = c->qos ? 0x33221001u : 0;
    int chip, p, i;

    if (!feature(USED_QOS, c->qos != QOS_OFF))
        return;
    for (chip = 0; chip < 2; chip++) {
        if (!switch_ok[chip])
            continue;
        ar_write(chip, AR_WAN_QUEUE_MAP, map);
        ar_write(chip, AR_LAN_QUEUE_MAP, map);
        for (i = 0; i < 8; i++)                     /* DSCP / 8 = priority */
            ar_write(chip, AR_TOS_MAP(i), (uint32_t)i * 0x11111111u);
        for (p = 0; p <= TRUNK_PORT; p++) {
            uint32_t v = (1u << 4) | (2u << 2);     /* the tag decides */
            if (c->qos)
                v |= 1u << 17;
            if (c->qos == QOS_DSCP)
                v = (v & ~(3u << 2)) | (1u << 16);  /* IP first, then the tag */
            ar_write(chip, AR_PORT_PRI(p), v);
            /* weights 1, 2, 4, 8 are the reset values */
            ar_write(chip, AR_PORT_WRR(p), (c->qos_weighted ? 3u << 30 : 0)
                     | (8u << 25) | (8u << 20) | (8u << 15) | (4u << 10) | (2u << 5) | 1u);
        }
    }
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

/* Port LEDs: each has a two-bit pattern, 0 = always off, 3 = by link and
 * activity. The one for port 1 (PHY 0) is in its rule, those for ports
 * 2-4 are together in LED_CTRL3. */
static void leds_apply(const struct config *c)
{
    int chip, i;

    if (!feature(USED_LEDS, c->leds_off))
        return;
    for (chip = 0; chip < 2; chip++) {
        if (!switch_ok[chip])
            continue;
        for (i = 0; i < 3; i++)
            ar_rmw(chip, AR_LED_CTRL0 + 4u * i, 0xC000C000u, c->leds_off ? 0 : 0xC000C000u);
        ar_rmw(chip, AR_LED_CTRL3, 0x03FFFF00u, c->leds_off ? 0 : 0x03FFFF00u);
    }
}

/* ------------------------------------------------- IGMP/MLD snooping */

/* The switch chips do this in hardware: a join or leave seen on a port
 * updates the address table and goes on to one port only, toward the
 * multicast router. On the chip without the router that is the trunk.
 *
 * Joined groups age out like normal addresses (reset value: they never
 * do), so without a router that keeps asking, a group falls back to being
 * flooded instead of staying bound to old ports. */
#define JOIN_NEW_EN     (1u << 28)
#define JOIN_STATUS(x)  ((uint32_t)(x) << 20)

static uint32_t flood_ctrl(const struct config *c, int chip)
{
    uint32_t v = (0x3Fu << 16) | (0x3Fu << 8) | 0x3Fu, dp;

    if (c->igmp) {
        dp = fp_chip(c->igmp_router) == chip ? 1u << fp_hwport(c->igmp_router) : 1u << TRUNK_PORT;
        v |= dp << 24;
    }
    return v;
}

static void igmp_apply(const struct config *c)
{
    int chip;

    if (!feature(USED_IGMP, c->igmp))
        return;
    for (chip = 0; chip < 2; chip++) {
        uint32_t ports = c->igmp ? (chip ? 0x3Fu : 0x3Eu) : 0;     /* not the MCU's port */
        uint32_t ack0 = 0, ack1 = 0;
        int p;
        if (!switch_ok[chip])
            continue;
        for (p = 0; p < 4; p++)
            if (ports & (1u << p))
                ack0 |= 6u << (8 * p);              /* join and leave */
        for (p = 4; p < 6; p++)
            if (ports & (1u << p))
                ack1 |= 6u << (8 * (p - 4));
        if (c->igmp)
            ack1 |= 1u << 24;                       /* IGMPv3 / MLDv2 reports too */
        ar_rmw(chip, AR_ARL_CTRL, JOIN_NEW_EN | JOIN_STATUS(0xF),
               c->igmp ? JOIN_NEW_EN | JOIN_STATUS(7) : JOIN_STATUS(0xF));
        ar_write(chip, AR_FWD_CTRL1, flood_ctrl(c, chip));
        ar_write(chip, AR_FRAME_ACK0, ack0);
        ar_write(chip, AR_FRAME_ACK1, ack1);
    }
}

static void atu_load(int chip, uint16_t vid, const uint8_t *mac, uint32_t ports)
{
    if (ar_wait(chip, AR_ATU_FUNC, ATU_BUSY, 0))
        return;
    ar_write(chip, AR_ATU_DATA0, ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16)
                                 | ((uint32_t)mac[4] << 8) | mac[5]);
    ar_write(chip, AR_ATU_DATA1, (ports << 16) | ((uint32_t)mac[0] << 8) | mac[1]);
    ar_write(chip, AR_ATU_DATA2, ((uint32_t)vid << 8) | ATU_STATIC);
    ar_write(chip, AR_ATU_FUNC, ATU_BUSY | ATU_LOAD);
}

/* Link-local control groups must reach every port whoever joined them
 * (RFC 4541), but the chips treat them like any other group. So these are
 * kept in the table with all ports, one written every 50 ms round and
 * round, because a leave takes its port out of the entry. */
static void igmp_poll(void)
{
    static const uint8_t groups[][6] = {
        { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x02 },     /* all routers */
        { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x05 },     /* OSPF */
        { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x06 },
        { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x12 },     /* VRRP */
        { 0x01, 0x00, 0x5E, 0x00, 0x00, 0xFB },     /* mDNS */
        { 0x01, 0x00, 0x5E, 0x00, 0x00, 0xFC },     /* LLMNR */
        { 0x33, 0x33, 0x00, 0x00, 0x00, 0x02 },     /* all routers */
        { 0x33, 0x33, 0x00, 0x00, 0x00, 0xFB },     /* mDNS */
        { 0x33, 0x33, 0x00, 0x01, 0x00, 0x03 },     /* LLMNR */
    };
    static uint8_t g, v;
    int chip;

    if (!cfg.igmp || !(used & USED_IGMP))
        return;
    if (g >= sizeof(groups) / sizeof(groups[0])) {
        g = 0;
        v++;
    }
    while (v < NVLANS && !cfg.vlan[v].vid)
        v++;
    if (v >= NVLANS) {
        v = 0;
        return;
    }
    for (chip = 0; chip < 2; chip++)
        if (switch_ok[chip])
            atu_load(chip, cfg.vlan[v].vid, groups[g], 0x3Fu);
    g++;
}

/* console: groups in the address table */
void switch_mcast_dump(void)
{
#ifndef RAM_BUILD   /* every byte counts there */
    int chip, n;

    for (chip = 0; chip < 2; chip++) {
        uint32_t d0 = 0, d1 = 0, d2 = 0;
        printf("chip %d multicast groups (ports 0-6):\n", chip);
        for (n = 0; n < 2048; n++) {
            int p;
            if (ar_wait(chip, AR_ATU_FUNC, ATU_BUSY, 0))
                break;
            ar_write(chip, AR_ATU_DATA0, d0);
            ar_write(chip, AR_ATU_DATA1, d1);
            ar_write(chip, AR_ATU_DATA2, d2);
            ar_write(chip, AR_ATU_FUNC, ATU_BUSY | ATU_NEXT);
            if (ar_wait(chip, AR_ATU_FUNC, ATU_BUSY, 0))
                break;
            d0 = ar_rd(chip, AR_ATU_DATA0);
            d1 = ar_rd(chip, AR_ATU_DATA1);
            d2 = ar_rd(chip, AR_ATU_DATA2);
            if (!(d2 & 0xFu))
                break;
            wdog_kick();
            if (!(d1 & 0x100u))
                continue;
            printf("  vid %4u  %02x:%02x:%02x:%02x:%02x:%02x  ", (d2 >> 8) & 0xFFF, (d1 >> 8) & 0xFF,
                   d1 & 0xFF, d0 >> 24, (d0 >> 16) & 0xFF, (d0 >> 8) & 0xFF, d0 & 0xFF);
            for (p = 0; p < 7; p++)
                printf("%c", (d1 >> (16 + p)) & 1 ? (char)('0' + p) : '-');
            printf("%s\n", (d2 & 0xFu) == ATU_STATIC ? "  fixed" : "");
        }
    }
#endif
}

/* -------------------------------------------------------------- apply */

void switch_apply(const struct config *c)
{
    int fp, chip;
    uint32_t base, core = 0;

    /* QinQ: the chips' VLANs are the outer (service) tags. All ports but
     * the customer ports read and write service tags; a customer port
     * puts everything it receives, tagged or not, into its one VLAN and
     * the customer's own tag travels inside. */
    if (feature(USED_QINQ, c->qinq_tpid != 0)) {
        if (c->qinq_tpid)
            core = PV1_CORE_PORT;
        for (chip = 0; chip < 2; chip++)
            if (switch_ok[chip])
                ar_write(chip, AR_SERVICE_TAG, c->qinq_tpid ? (1u << 17) | c->qinq_tpid : 0);
    }

    for (chip = 0; chip < 2; chip++) {
        if (!switch_ok[chip])
            continue;
        /* trunk: member of everything, every VLAN tagged */
        ar_write(chip, AR_PORT_VLAN0(TRUNK_PORT), (1u << 16) | 1u);
        ar_write(chip, AR_PORT_VLAN1(TRUNK_PORT), PV1_PROPAGATE | core);
        ar_write(chip, AR_PORT_LOOKUP(TRUNK_PORT),
                 0x1Fu | LK_VLAN_SECURE | LK_STATE(LK_STATE_FORWARD) | LK_LEARN);
        set_rate(chip, TRUNK_PORT, 0, 0, 0, 0);
    }
    if (switch_ok[0]) {
        /* CPU port: untagged in the management VLAN, rate limited */
        ar_write(0, AR_PORT_VLAN0(CPU_PORT), ((uint32_t)c->mgmt_vid << 16) | c->mgmt_vid);
        ar_write(0, AR_PORT_VLAN1(CPU_PORT), PV1_PROPAGATE | core);
        ar_write(0, AR_PORT_LOOKUP(CPU_PORT),
                 0x3Eu | LK_VLAN_SECURE | LK_STATE(LK_STATE_FORWARD) | LK_LEARN);
        set_rate(0, CPU_PORT, c->cpu_limit_kbps, 0xFF00u, 1, 0);   /* all frame types, 1 ms slot */
    }

    for (fp = 0; fp < NPORTS; fp++) {
        const struct port_cfg *pc = &c->port[fp];
        int p = fp_hwport(fp);
        uint16_t pvid = cfg_port_pvid(c, fp);

        chip = fp_chip(fp);
        if (!switch_ok[chip])
            continue;
        base = 0x3Fu & ~(1u << p);
        ar_write(chip, AR_PORT_VLAN0(p), ((uint32_t)pc->prio * ((1u << 29) | (1u << 13)))
                 | ((uint32_t)(pvid ? pvid : 1) << 16) | (pvid ? pvid : 1));
        /* VLAN propagation on; no untagged VLAN -> accept tagged frames only */
        ar_write(chip, AR_PORT_VLAN1(p), PV1_PROPAGATE | (pvid ? 0 : PV1_TAGGED_ONLY)
                 | ((c->qinq_customer & (1u << fp)) ? 0 : core));
        ar_write(chip, AR_PORT_LOOKUP(p), base | LK_VLAN_SECURE | LK_LEARN
                 | LK_STATE(pc->enabled ? LK_STATE_FORWARD : LK_STATE_DISABLED));
        /* broadcast + unknown uni/multicast storm limit, 100 ms slot */
        set_rate(chip, p, c->storm_kbps, (1u << 11) | (1u << 12) | (1u << 13), 3, pc->in_limit);
        set_egress_rate(chip, p, pc->out_limit);
        if (fp == PORT_FIBER)
            fiber_set(c->fiber_mode, pc->enabled);
        else
            phy_apply(fp, pc);
    }

    leds_apply(c);
    qos_apply(c);
    igmp_apply(c);
    vtu_program(c);
    for (chip = 0; chip < 2; chip++)
        if (switch_ok[chip]) {
            ar_wait(chip, AR_ATU_FUNC, ATU_BUSY, 0);
            /* learned addresses and joined groups; both come back by themselves */
            ar_write(chip, AR_ATU_FUNC, ATU_BUSY | ((used & USED_IGMP) ? ATU_FLUSH_ALL : ATU_FLUSH_DYN));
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

/* Checks the fiber link with the new counters, and leaves damaged frames that
 * came in without a link (noise) out of the statistics. */
static struct { uint32_t err, pkts, bytes, skip_err, skip_pkts; } fb_mib;

static void fiber_mib(struct port_stats *m)
{
    uint32_t err = m->rx_err, pkts = m->rx_pkts;
    int good = m->rx_bytes_lo != fb_mib.bytes;

    fiber_check(err - fb_mib.err, good);
    if (!port_state[PORT_FIBER].link && !good) {
        fb_mib.skip_err += err - fb_mib.err;
        fb_mib.skip_pkts += pkts - fb_mib.pkts;
    }
    fb_mib.err = err;
    fb_mib.pkts = pkts;
    fb_mib.bytes = m->rx_bytes_lo;
    m->rx_err = err - fb_mib.skip_err;
    m->rx_pkts = pkts - fb_mib.skip_pkts;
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
    if (fp == PORT_FIBER)
        fiber_mib(m);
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
    memset(&fb_mib, 0, sizeof(fb_mib));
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
        igmp_poll();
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
#ifndef RAM_BUILD   /* every byte counts there */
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
#endif
}
