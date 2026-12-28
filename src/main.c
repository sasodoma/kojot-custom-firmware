/*
 * Kojot switch firmware: boot, main loop and serial console.
 *
 * Everything is polled from one loop; no interrupts are used. The backup
 * watchdog resets the chip if the loop ever stops running.
 */
#include "chip.h"
#include "board.h"
#include "sys.h"
#include "fmt.h"
#include "uart.h"
#include "gpio.h"
#include "mdio.h"
#include "ar8328.h"
#include "config.h"
#include "switch.h"
#include "fec.h"
#include "net.h"
#include "tcp.h"
#include "app.h"
#include "fwupdate.h"
#include "tftp.h"
#include "sfp.h"

uint8_t cfg_dirty;
static uint8_t unit_mac[6];
static uint32_t apply_at, reboot_at;
static uint8_t apply_net;

/* ------------------------------------------------------ apply / reboot */

void app_stage(const struct config *c)
{
    apply_net |= c->dhcp != cfg.dhcp || memcmp(c->ip, cfg.ip, 4)
              || memcmp(c->mask, cfg.mask, 4) || memcmp(c->gw, cfg.gw, 4)
              || (c->dhcp && c->mgmt_vid != cfg.mgmt_vid);    /* other network, other lease */
    memcpy(&cfg, c, sizeof(cfg));
    cfg_dirty = 1;
    apply_at = millis() + 300u;            /* let the HTTP answer go out first */
    if (!apply_at)
        apply_at = 1;
}

void app_schedule(int what)
{
    if (what == APP_REBOOT) {
        reboot_at = millis() + 800u;
        if (!reboot_at)
            reboot_at = 1;
    }
}

static void apply_now(void)
{
    switch_apply(&cfg);
    if (apply_net) {
        apply_net = 0;
        net_configure();
    }
}

/* ------------------------------------------------------------ helpers */

static void read_unit_mac(void)
{
    static const uint8_t fallback[6] = { 0x02, 0x00, 0x00, 0x52, 0x25, 0x8F };
    const volatile uint8_t *m;
    int i, ff = 1, zero = 1;

    /* hide the constant address from GCC's array-bounds check */
    __asm__("" : "=a"(m) : "0"(UNIT_DATA_ADDR));

    for (i = 0; i < 6; i++) {
        if (m[i] != 0xFF) ff = 0;
        if (m[i] != 0x00) zero = 0;
    }
    if (ff || zero || (m[0] & 1)) {
        memcpy(unit_mac, fallback, 6);
        printf("WARNING: no unit MAC at flash 0x%x, using %02x:%02x:%02x:%02x:%02x:%02x\n",
               UNIT_DATA_ADDR, unit_mac[0], unit_mac[1], unit_mac[2], unit_mac[3], unit_mac[4], unit_mac[5]);
    } else {
        for (i = 0; i < 6; i++)
            unit_mac[i] = m[i];
    }
}

/* Static pin states the stock firmware sets and we keep (board header) */
static void board_pins(void)
{
    static const char *const low[] = BOARD_PINS_LOW;
    struct gpio_pin p;
    unsigned i;

    for (i = 0; i < sizeof(low) / sizeof(low[0]); i++)
        if (!gpio_parse(low[i], &p))
            gpio_output(&p, 0);
#ifdef BOARD_PINS_HIGH
    {
        static const char *const high[] = BOARD_PINS_HIGH;
        for (i = 0; i < sizeof(high) / sizeof(high[0]); i++)
            if (!gpio_parse(high[i], &p))
                gpio_output(&p, 1);
    }
#endif
}

/* The LEDs on MCU pins, low = on (the switch chips drive the port LEDs
 * themselves, see leds_apply() in switch.c). Status LED: steady while the
 * fiber has link or is switched off in the settings, blinking while it is
 * down. */
static void led_poll(uint32_t now)
{
    static uint8_t last_status = 2, last_ports = 2;
    uint8_t off = cfg.leds_off;
    struct gpio_pin p;

    if (off != last_ports && !gpio_parse(PIN_PORT_LEDS, &p)) {
        last_ports = off;
        gpio_write(&p, off);
    }
    if (!off && cfg.port[PORT_FIBER].enabled && !port_state[PORT_FIBER].link)
        off = !(now & 512u);
    if (off != last_status && !gpio_parse(PIN_STATUS_LED, &p)) {
        last_status = off;
        gpio_write(&p, off);
    }
}

static void print_ip(const char *label, const uint8_t *ip)
{
    printf("%s%u.%u.%u.%u", label, ip[0], ip[1], ip[2], ip[3]);
}

static void show_info(void)
{
    printf("Kojot switch firmware %s for %s (%s)\n", FW_VERSION_STR, BOARD_NAME, CHIP_NAME);
    printf("clock %u MHz (%s), uptime %llu s, watchdog %s\n", sys_hz / 1000000u,
           STATUS->pll_xtal ? "PLL on 25 MHz crystal" : "internal oscillator", uptime_s(),
           wdog_running() ? "on" :
#ifdef RAM_BUILD
           "off (RAM build)"
#else
           "OFF (needs a power cycle to arm)"
#endif
           );
    printf("MAC %02x:%02x:%02x:%02x:%02x:%02x  ", unit_mac[0], unit_mac[1], unit_mac[2],
           unit_mac[3], unit_mac[4], unit_mac[5]);
    print_ip("IP ", net_ip);
    print_ip("/", net_mask);
    print_ip(" gw ", net_gw);
    printf("  %s\n", net_dhcp_state == 0 ? "static" : net_dhcp_state == 1 ? (net_ip[0] ? "fallback, no DHCP answer yet" : "DHCP (searching)") : "DHCP");
    printf("switch chips: %s %s, mgmt VLAN %u, config %s\n",
           switch_ok[0] ? "ok" : "MISSING", switch_ok[1] ? "ok" : "MISSING",
           cfg.mgmt_vid, cfg_dirty ? "changed (not saved)"
                         : cfg_from_flash ? "saved" : "defaults (nothing saved yet)");
    printf("FEC rx %u tx %u rxerr %u resets %u | tcp %d open | mdio errors %u | tx limited %u\n",
           fec_cnt.rx, fec_cnt.tx, fec_cnt.rx_err, fec_cnt.resets, tcp_active(),
           mdio_errors, net_cnt.tx_limited);
    fw_print();
}

static void show_ports(void)
{
    int i;
    for (i = 0; i < NPORTS; i++) {
        const struct port_state *s = &port_state[i];
        const struct port_stats *m = &port_stats[i];
        printf("%-6s %-3s %-4s ", port_names[i], cfg.port[i].enabled ? "on" : "off",
               s->link ? "UP" : "down");
        if (s->link)
            printf("%4u %s ", s->speed, s->duplex ? "FD" : "HD");
        else
            printf("        ");
        printf("pvid %-4u rx %u pk  tx %u pk  err %u/%u\n", cfg_port_pvid(&cfg, i),
               m->rx_pkts, m->tx_pkts, m->rx_err, m->tx_err);
    }
}

static void show_vlans(void)
{
    int v, p;
    printf("VID   ");
    for (p = 0; p < NPORTS; p++)
        printf("%-6s", port_names[p]);
    printf("\n");
    for (v = 0; v < NVLANS; v++) {
        const struct vlan_cfg *vl = &cfg.vlan[v];
        if (!vl->vid)
            continue;
        printf("%-5u ", vl->vid);
        for (p = 0; p < NPORTS; p++)
            printf("%-6s", (vl->untagged >> p) & 1 ? "U" : (vl->tagged >> p) & 1 ? "T" : "-");
        printf("%s%s\n", vl->name, vl->vid == cfg.mgmt_vid ? "  (management)" : "");
    }
}

/* ----------------------------------------------------------- console */

#define MAXARGS 6
static char line[96];
static int llen;

static const char help_text[] =
#ifdef RAM_BUILD    /* every byte counts there */
    "commands: see show_* and run_cmd() in src/main.c\n";
#else
    "info                        firmware, clock, IP, counters\n"
    "ports | vlans | vtu         port status, VLAN config, switch VLAN table\n"
    "mcast                       multicast groups in the switch address table\n"
    "sfp                         SFP module: I2C lines, raw contents\n"
    "ip dhcp | ip <a.b.c.d> <mask> [gw]   set management IP (applied, not saved)\n"
    "mgmt <vid>                  management VLAN\n"
    "passwd [pw]                 web password (empty = no login)\n"
    "save [force] | defaults | reboot  write config to flash / load defaults / restart\n"
    "sw r <chip> <reg> | sw w <chip> <reg> <val>     AR8328 registers\n"
    "mii r <bus> <phy> <reg> | mii w <bus> <phy> <reg> <val>\n"
    "md <addr> [len] | mw <addr> <val>  memory (32-bit)\n"
    "gpio | gpio <pin> <0|1>     GPIO dump / drive a pin, e.g. gpio PE4 1\n"
    "tftp <server> <file>        firmware update from a TFTP server\n"
    "fecloop                     FEC internal loopback test\n"
#ifdef CHIP_MCF51CN
    "miiprobe                    sample the MII pins (are the clocks there?)\n"
#endif
    "wdtest                      hang on purpose to test the watchdog reset\n";
#endif

#ifndef RAM_BUILD
/* Raw bytes, for finding out why the web page shows no module */
static void show_sfp(void)
{
    int i, l = sfp_lines();

    printf("SDA %d SCL %d, %s\n", l & 1, l >> 1,
           !sfp.present ? "no module answers" : sfp.has_dd ? "module with live values" : "module without live values");
    for (i = 0; sfp.present && i < SFP_ID_LEN + (sfp.has_dd ? SFP_DD_LEN : 0); i++)
        printf("%02x%s", i < SFP_ID_LEN ? sfp.id[i] : sfp.dd[i - SFP_ID_LEN], (i & 15) == 15 ? "\n" : " ");
}
#endif

static void cmd_ip(int argc, char **argv)
{
    struct config c;
    const char *why;

    memcpy(&c, &cfg, sizeof(c));
    if (argc == 2 && streq(argv[1], "dhcp")) {
        c.dhcp = 1;
    } else if (argc >= 3 && !parse_ip(argv[1], c.ip) && !parse_ip(argv[2], c.mask)) {
        c.dhcp = 0;
        if (argc >= 4 && parse_ip(argv[3], c.gw)) {
            printf("bad gateway\n");
            return;
        }
    } else {
        printf("usage: ip dhcp | ip <addr> <mask> [gw]\n");
        return;
    }
    if (cfg_validate(&c, &why)) {
        printf("rejected: %s\n", why);
        return;
    }
    app_stage(&c);
    printf("ok (type 'save' to keep it)\n");
}

static void run_cmd(int argc, char **argv)
{
    uint32_t a = 0, b = 0, c = 0, d = 0;
    const char *cmd = argv[0];

    if (argc > 1) parse_u32(argv[1], &a);
    if (argc > 2) parse_u32(argv[2], &b);
    if (argc > 3) parse_u32(argv[3], &c);
    if (argc > 4) parse_u32(argv[4], &d);

    if (streq(cmd, "help") || streq(cmd, "?")) {
        uart_puts(help_text);
    } else if (streq(cmd, "info")) {
        show_info();
    } else if (streq(cmd, "ports")) {
        show_ports();
    } else if (streq(cmd, "vlans")) {
        show_vlans();
    } else if (streq(cmd, "vtu")) {
        switch_vtu_dump();
#ifndef RAM_BUILD
    } else if (streq(cmd, "sfp")) {
        show_sfp();
#endif
    } else if (streq(cmd, "mcast")) {
        switch_mcast_dump();
    } else if (streq(cmd, "tftp") && argc == 3) {
        uint8_t sip[4];
        const char *err = parse_ip(argv[1], sip) ? "bad server address" : tftp_start(sip, argv[2]);
        if (err)
            printf("%s\n", err);
    } else if (streq(cmd, "ip")) {
        cmd_ip(argc, argv);
    } else if (streq(cmd, "mgmt") && argc == 2) {
        struct config t;
        const char *why;
        memcpy(&t, &cfg, sizeof(t));
        t.mgmt_vid = (uint16_t)a;
        if (cfg_validate(&t, &why))
            printf("rejected: %s\n", why);
        else
            app_stage(&t);
    } else if (streq(cmd, "passwd")) {
        strlcpy_(cfg.password, argc > 1 ? argv[1] : "", sizeof(cfg.password));
        cfg_dirty = 1;
        printf("password %s (type 'save' to keep it)\n", cfg.password[0] ? "set" : "cleared");
    } else if (streq(cmd, "save")) {
        int r;
#ifdef RAM_BUILD
        /* stock firmware is still in flash; 0x7C000-0x7FFFF is unused zero
         * padding there, but only touch it when asked to */
        if (argc < 2 || !streq(argv[1], "force")) {
            printf("RAM build: not writing flash. 'save force' erases and writes 0x7C000-0x7FFFF.\n");
            return;
        }
#endif
        r = cfg_save();
        if (!r)
            cfg_dirty = 0;
        printf(r ? "save FAILED (%d)\n" : "saved\n", r);
    } else if (streq(cmd, "defaults")) {
        struct config t;
        cfg_defaults(&t);
        app_stage(&t);
        apply_net = 1;
        printf("defaults loaded (type 'save' to keep them)\n");
    } else if (streq(cmd, "wdtest")) {
        if (!wdog_running()) {
            printf("watchdog is not armed (RAM build, or not power-cycled since BDM)\n");
            return;
        }
        printf("stopping without feeding the watchdog: expect a reset within about 3 s\n");
        for (;;)
            ;
    } else if (streq(cmd, "reboot") || streq(cmd, "reset")) {
        printf("rebooting\n");
        mdelay(50);
        sys_reset();
    } else if (streq(cmd, "sw") && argc >= 3) {
        /* sw r <chip> <reg> | sw w <chip> <reg> <val> */
        int w = argv[1][0] == 'w';
        if (w && argc >= 5) {
            ar_write((int)b, c, d);
            printf("ok\n");
        } else {
            uint32_t v;
            int r = ar_read((int)b, c, &v);
            printf("chip %u reg %04x = %08x%s\n", b, c, v, r ? " (MDIO error)" : "");
        }
    } else if (streq(cmd, "mii") && argc >= 5) {
        if (argv[1][0] == 'w' && argc >= 6) {
            uint32_t v = 0;
            parse_u32(argv[5], &v);
            mdio_write((int)b, (int)c, (int)d, (uint16_t)v);
            printf("ok\n");
        } else {
            uint16_t v = 0;
            int r = mdio_read((int)b, (int)c, (int)d, &v);
            printf("bus %u phy %u reg %u = %04x%s\n", b, c, d, v, r ? " (timeout)" : "");
        }
    } else if (streq(cmd, "md") && argc >= 2) {
        uint32_t i, n = argc > 2 ? b : 64;
        a &= ~3u;
        for (i = 0; i < n; i += 4) {
            if (!(i & 15))
                printf("%s%08x:", i ? "\n" : "", a + i);
            printf(" %08x", REG32(a + i));
        }
        printf("\n");
    } else if (streq(cmd, "mw") && argc >= 3) {
        REG32(a & ~3u) = b;
    } else if (streq(cmd, "gpio") && argc == 3) {
        struct gpio_pin gp;
        if (gpio_parse(argv[1], &gp))
            printf("no such pin\n");
        else
            gpio_output(&gp, (int)b);
    } else if (streq(cmd, "gpio")) {
        gpio_dump();
    } else if (streq(cmd, "fecloop")) {
        uint16_t len = 0;
        int st = fec_loop_test(&len);
        if (st < 0)
            printf("loopback: nothing received (TX BD status %04x)\n", len);
        else
            printf("loopback: received, BD status %04x len %u%s\n", st, len,
                   (st & 0x37) ? " (error bits)" : " OK");
#ifdef CHIP_MCF51CN
    } else if (streq(cmd, "miiprobe")) {
        static const char *const pins[][2] = {
            { "PB3", "TX_CLK" }, { "PB0", "RX_CLK" }, { "PA7", "RX_DV" },
            { "PA6", "RXD0" }, { "PA5", "RXD1" }, { "PB4", "TX_EN" }, { "PB5", "TXD0" },
        };
        unsigned i;
        for (i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
            struct gpio_pin gp;
            if (gpio_parse(pins[i][0], &gp))
                continue;
            printf("%s %-7s high %u of 4000\n", pins[i][0], pins[i][1], gpio_probe(&gp, 4000));
        }
#endif
    } else {
        printf("unknown command, try 'help'\n");
    }
}

static void console_poll(void)
{
    int ch, n;

    for (n = 0; n < 16 && (ch = uart_getc_nb()) >= 0; n++) {
        if (ch == '\r' || ch == '\n') {
            char *argv[MAXARGS], *p = line;
            int argc = 0;
            uart_puts("\n");
            line[llen] = 0;
            llen = 0;
            while (*p && argc < MAXARGS) {
                while (*p == ' ')
                    *p++ = 0;
                if (!*p)
                    break;
                argv[argc++] = p;
                while (*p && *p != ' ')
                    p++;
            }
            if (argc)
                run_cmd(argc, argv);
            uart_puts("> ");
        } else if (ch == 8 || ch == 127) {
            if (llen) {
                llen--;
                uart_puts("\b \b");
            }
        } else if (ch >= 32 && llen < (int)sizeof(line) - 1) {
            line[llen++] = (char)ch;
            uart_putc((char)ch);
        }
    }
}

/* -------------------------------------------------------- exceptions */

void exception_handler(uint32_t *regs, uint16_t *frame)
{
    uint32_t vec = (frame[0] >> 2) & 0xFF;
    uint32_t pc = ((uint32_t)frame[2] << 16) | frame[3];

    (void)regs;
    STATUS->exc_vector = vec;
    STATUS->exc_pc = pc;
    printf("\nEXCEPTION vector %u at pc %08x, restarting\n", vec, pc);
    mdelay(100);
    sys_reset();
}

/* -------------------------------------------------------------- main */

int main(void)
{
    uint32_t t_fec = 0, t_sec = 0, links = 0;

    uint8_t rsr = chip_reset_status();

    memset(STATUS, 0, sizeof(*STATUS));
    STATUS->rsr = rsr;
    sys_init();
#ifndef RAM_BUILD
    wdog_start();
#endif
    STATUS->magic = STATUS_MAGIC;
    STATUS->version = FW_VERSION;
    STATUS->sysclk_hz = sys_hz;
    STATUS->cir = chip_id();
    STATUS->board_id = BOARD_ID;

    uart_init(CONSOLE_BAUD);
    printf("\n\nKojot switch firmware %s for %s (%s), reset cause: %s (0x%02x)\n", FW_VERSION_STR,
           BOARD_NAME, CHIP_NAME, chip_reset_cause(STATUS->rsr), STATUS->rsr);
    printf("clock %u MHz, watchdog %s\n", sys_hz / 1000000u,
           wdog_running() ? "armed" :
#ifdef RAM_BUILD
           "off (RAM build)"
#else
           "NOT armed (power-cycle to arm it)"
#endif
           );

    board_pins();
#ifndef RAM_BUILD
    sfp_init();
#endif
    read_unit_mac();
    fw_init();
    if (cfg_load() == 0) {
        printf("config loaded from flash\n");
    }
    else
        printf("no saved config, using defaults\n");

    led_poll(0);
    mdio_init();
    if (switch_init(unit_mac))
        printf("WARNING: a switch chip did not answer; check 'info'\n");
    switch_apply(&cfg);
    /* after the switch: chip 0 port 0 supplies the MII clocks */
    fec_init(unit_mac);

    net_init(unit_mac);
    net_configure();
    show_info();
    if (cfg.dhcp)
        printf("looking for a DHCP server; the address is shown here once known\n> ");
    else
        printf("web UI: http://%u.%u.%u.%u/  (user admin)\n> ", net_ip[0], net_ip[1], net_ip[2], net_ip[3]);

    for (;;) {
        uint32_t now = millis();

        wdog_kick();
        STATUS->heartbeat++;
        net_poll();
        switch_poll();
#ifndef RAM_BUILD
        sfp_poll(now);
#endif
        console_poll();
        fw_poll();
        led_poll(now);

        if (now - t_fec >= 100u) {
            t_fec = now;
            fec_check();
        }
        if (now - t_sec >= 1000u) {
            t_sec = now;
            STATUS->uptime_s = (uint32_t)uptime_s();
            STATUS->rx_frames = fec_cnt.rx;
            STATUS->tx_frames = fec_cnt.tx;
            {
                uint32_t up = 0;
                int i;
                for (i = 0; i < NPORTS; i++)
                    if (port_state[i].link)
                        up |= 1u << i;
                if (up & ~links)
                    net_link_up();
                links = up;
            }
        }
        if (apply_at && (int32_t)(now - apply_at) >= 0) {
            apply_at = 0;
            apply_now();
        }
        if (reboot_at && (int32_t)(now - reboot_at) >= 0)
            sys_reset();
    }
}
