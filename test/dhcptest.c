/* Host test of the DHCP client and the fallback address (src/net.c) with a
 * simulated clock and network. No root or network needed. */
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include "config.h"
#include "fec.h"
#include "net.h"
#include "sys.h"

struct status_block __status_block;
struct fec_counters fec_cnt;
static uint32_t t_ms;
uint32_t millis(void) { return t_ms; }
uint32_t micros(void) { return t_ms * 1000u; }
void printf_(const char *fmt, ...) { va_list ap; va_start(ap, fmt); printf("  [%u.%03u] ", t_ms / 1000, t_ms % 1000); vprintf(fmt, ap); va_end(ap); }
void tcp_poll(void) {}
void tcp_input(const uint8_t *e, const uint8_t *ip, const uint8_t *p, uint16_t n) {}

static const uint8_t me[6] = { 0x02, 0, 0, 0, 0, 1 }, peer[6] = { 0x02, 0, 0, 0, 0, 2 };
static const uint8_t fb[4] = { 192, 168, 1, 215 }, lease[4] = { 10, 0, 0, 50 }, srv[4] = { 10, 0, 0, 1 };

static uint8_t rxq[8][600], txb[1600];
static uint16_t rxl[8];
static int rh, rt;
static uint8_t *rxnew(uint16_t len) { uint8_t *f = rxq[rt % 8]; rxl[rt++ % 8] = len; memset(f, 0, 600); return f; }
uint8_t *fec_rx_get(uint16_t *len) { if (rh == rt) return 0; *len = rxl[rh % 8]; return rxq[rh % 8]; }
void fec_rx_done(void) { rh++; }
uint8_t *fec_tx_buf(void) { return txb; }

static int server, nak, peer_has_fb;                /* what the network looks like */
static uint32_t lease_s = 3600;
static int n_disc, n_req, n_renew, n_probe, n_claim, n_tx, n_bad;

static void arp(uint16_t op, const uint8_t *sip, const uint8_t *tip)
{
    uint8_t *f = rxnew(60), *a = f + 14;
    memset(f, 0xFF, 6); memcpy(f + 6, peer, 6); put16(f + 12, 0x0806);
    put16(a, 1); put16(a + 2, 0x800); a[4] = 6; a[5] = 4; put16(a + 6, op);
    memcpy(a + 8, peer, 6); memcpy(a + 14, sip, 4); memcpy(a + 24, tip, 4);
}

static void reply(const uint8_t *q, uint8_t type)
{
    uint8_t *f = rxnew(14 + 20 + 8 + 300), *ip = f + 14, *u = ip + 20, *d = u + 8, *o = d + 240;
    memset(f, 0xFF, 6); memcpy(f + 6, peer, 6); put16(f + 12, 0x0800);
    ip[0] = 0x45; put16(ip + 2, 328); ip[9] = 17; memcpy(ip + 12, srv, 4); memset(ip + 16, 255, 4);
    put16(ip + 10, csum_fold(csum_add(0, ip, 20)));
    put16(u, 67); put16(u + 2, 68); put16(u + 4, 308);
    d[0] = 2; memcpy(d + 4, q + 4, 4); memcpy(d + 28, q + 28, 6); put32(d + 236, 0x63825363);
    if (type != 6) memcpy(d + 16, lease, 4);
    *o++ = 53; *o++ = 1; *o++ = type;
    *o++ = 54; *o++ = 4; memcpy(o, srv, 4); o += 4;
    *o++ = 51; *o++ = 4; put32(o, lease_s); o += 4;
    *o++ = 255;
}

void fec_tx_send(uint16_t len)
{
    const uint8_t *p = txb + 14;
    n_tx++;
    if (be16(txb + 12) == 0x0806) {
        if (be16(p + 6) != 1) return;
        if (be32(p + 14) == 0) n_probe++; else n_claim++;
        if (peer_has_fb && !memcmp(p + 24, fb, 4)) arp(2, fb, p + 14);
    } else {
        const uint8_t *d = p + 28;
        int type = d[242], sel = d[243 + 9] == 50, ci = be32(d + 12) != 0;
        if (type == 1) { n_disc++; if (be32(p + 12)) n_bad++; if (server) reply(d, 2); }
        if (type == 3) {
            if (ci) n_renew++; else n_req++;
            if (sel == ci) n_bad++;                 /* options 50/54 and ciaddr exclude each other */
            if (server) reply(d, nak ? 6 : 5);
        }
    }
}

static void run(uint32_t ms) { while (ms) { uint32_t s = ms < 10 ? ms : 10; t_ms += s; ms -= s; net_poll(); } }
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s (ip %u.%u.%u.%u)\n", __LINE__, #c, net_ip[0], net_ip[1], net_ip[2], net_ip[3]); fails++; } } while (0)
#define IP_IS(x) (memcmp(net_ip, x, 4) == 0)
static const uint8_t none[4];

static void boot(const char *name)
{
    printf("%s\n", name);
    server = nak = peer_has_fb = 0; lease_s = 3600; rh = rt = 0;
    n_disc = n_req = n_renew = n_probe = n_claim = n_tx = n_bad = 0;
    cfg_defaults(&cfg);
    net_init(me);
    net_configure();
}

void tftp_poll(void){} void tftp_arp(const uint8_t*i,const uint8_t*m){} void tftp_input(const uint8_t*e,const uint8_t*i,const uint8_t*u,uint16_t l){}
int main(void)
{
    int n;

    t_ms = 0xFFFFFFFFu - 200000u;                   /* the ms counter wraps during the test */

    boot("defaults, DHCP server present: never touches .215");
    CHECK(cfg.dhcp == 1);
    server = 1; run(5000);
    CHECK(IP_IS(lease)); CHECK(net_dhcp_state == 2); CHECK(n_probe == 0); CHECK(n_claim == 1);
    n = n_tx; run(1700000); CHECK(n_tx == n);       /* silent until half the lease */
    run(200000); CHECK(n_renew == 1); CHECK(IP_IS(lease)); CHECK(n_bad == 0);

    boot("server goes away, lease runs out, fallback, server returns");
    server = 1; run(5000); server = 0;
    run(3590000); CHECK(IP_IS(lease)); CHECK(n_renew < 40);
    run(10000); CHECK(IP_IS(none)); run(40000); CHECK(IP_IS(fb)); CHECK(net_dhcp_state == 1);
    server = 1; run(31000); CHECK(IP_IS(lease)); CHECK(n_bad == 0);

    boot("no server: probe, then .215, and little traffic");
    run(29000); CHECK(IP_IS(none)); CHECK(n_probe == 0);
    run(10000); CHECK(IP_IS(fb)); CHECK(n_probe >= 3); CHECK(n_claim == 1);
    run(60000); n = n_tx; run(600000); CHECK(n_tx - n <= 42); CHECK(IP_IS(fb));
    server = 1; net_link_up(); run(4100); CHECK(IP_IS(lease));

    boot(".215 already in use: leave it alone, take it when free");
    peer_has_fb = 1; run(600000); CHECK(IP_IS(none)); CHECK(n_claim == 0);
    peer_has_fb = 0; run(90000); CHECK(IP_IS(fb));

    boot("another switch probes .215 at the same moment");
    run(29900); while (!n_probe) run(10);
    arp(1, none, fb); run(5000); CHECK(IP_IS(none)); CHECK(n_claim == 0);

    boot("owner of .215 appears later: give it up");
    run(40000); CHECK(IP_IS(fb));
    arp(1, fb, srv); run(10); CHECK(IP_IS(none));
    run(90000); CHECK(IP_IS(fb));
    peer_has_fb = 1; run(31000); CHECK(IP_IS(none));

    boot("another switch probes while we hold .215: keep it");
    run(40000); arp(1, none, fb); run(10); CHECK(IP_IS(fb));

    boot("server refuses every request: no storm");
    server = nak = 1; run(60000); CHECK(n_tx < 60); CHECK(IP_IS(fb));

    boot("endless lease");
    server = 1; lease_s = 0xFFFFFFFFu; run(5000); n = n_tx; run(3600000); CHECK(IP_IS(lease)); CHECK(n_tx == n);

    boot("static address: used at once and kept");
    cfg.dhcp = 0; net_configure(); CHECK(IP_IS(fb)); n = n_tx;
    arp(1, fb, srv); run(100000); CHECK(IP_IS(fb)); CHECK(n_tx == n);

    printf(fails ? "%d FAILED\n" : "all DHCP tests passed\n", fails);
    return fails != 0;
}
