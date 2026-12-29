/*
 * Minimal IPv4 host: Ethernet, ARP (replies, plus probes for the fallback
 * address), ICMP echo, UDP for the DHCP client, and dispatch to TCP. Replies go to the MAC address the
 * request came from, so no ARP cache is needed: the switch only answers
 * (the TFTP client, the one exception, looks up its server itself).
 */
#include "board.h"
#include "sys.h"
#include "fmt.h"
#include "uart.h"
#include "config.h"
#include "fec.h"
#include "net.h"
#include "tcp.h"
#include "tftp.h"

uint8_t net_mac[6];
uint8_t net_ip[4], net_mask[4], net_gw[4];
uint8_t net_dhcp_state;
struct net_counters net_cnt;

static const uint8_t bcast_mac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static const uint8_t zero_mac[6];
static const uint8_t ip_any[4] = { 0, 0, 0, 0 };
static const uint8_t ip_bcast[4] = { 255, 255, 255, 255 };

/* ------------------------------------------------------------ helpers */

uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

uint32_t csum_add(uint32_t sum, const uint8_t *p, unsigned len)
{
    while (len > 1) {
        sum += (uint32_t)((p[0] << 8) | p[1]);
        p += 2;
        len -= 2;
    }
    if (len)
        sum += (uint32_t)(p[0] << 8);
    return sum;
}

uint16_t csum_fold(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

/* --------------------------------------------------------- TX budget */
/* Token bucket: at most ~2000 frames/s from the MCU, bursts of 32. A bug
 * that loops on transmit can then never flood the network. The switch
 * also caps the CPU port's ingress rate (cfg.cpu_limit_kbps). */
static uint32_t tb_tokens = 32, tb_last;

static int tx_budget_ok(void)
{
    uint32_t now = millis();
    uint32_t add = (now - tb_last) * 2u;
    if (add) {
        tb_last = now;
        tb_tokens = tb_tokens + add > 32u ? 32u : tb_tokens + add;
    }
    if (!tb_tokens) {
        net_cnt.tx_limited++;
        return 0;
    }
    tb_tokens--;
    return 1;
}

static uint8_t *tx_frame;
static uint16_t ip_id;

static uint8_t *eth_tx_begin(const uint8_t *dmac, uint16_t type)
{
    uint8_t *f;

    if (!tx_budget_ok())
        return 0;
    f = fec_tx_buf();
    if (!f) {
        net_cnt.tx_nobuf++;
        return 0;
    }
    memcpy(f, dmac, 6);
    memcpy(f + 6, net_mac, 6);
    put16(f + 12, type);
    tx_frame = f;
    return f + ETH_HLEN;
}

uint8_t *ip_tx_begin(const uint8_t *dmac, const uint8_t *dip, uint8_t proto)
{
    uint8_t *ip;

    /* without an address only the DHCP client may send */
    if (proto != 17 && memcmp(net_ip, ip_any, 4) == 0)
        return 0;
    ip = eth_tx_begin(dmac, 0x0800);
    if (!ip)
        return 0;
    ip[0] = 0x45;
    ip[1] = 0;
    put16(ip + 4, ++ip_id);
    put16(ip + 6, 0);                       /* routers may fragment: we don't listen to "too big" */
    ip[8] = 64;
    ip[9] = proto;
    memcpy(ip + 12, net_ip, 4);
    memcpy(ip + 16, dip, 4);
    return ip + IP_HLEN;
}

void ip_tx_end(uint16_t payload_len)
{
    uint8_t *ip = tx_frame + ETH_HLEN;

    put16(ip + 2, (uint16_t)(IP_HLEN + payload_len));
    put16(ip + 10, 0);
    put16(ip + 10, csum_fold(csum_add(0, ip, IP_HLEN)));
    fec_tx_send((uint16_t)(ETH_HLEN + IP_HLEN + payload_len));
}

static int have_ip(void)
{
    return memcmp(net_ip, ip_any, 4) != 0;
}

/* ---------------------------------------------------------------- ARP */

static void fallback_arp_check(uint16_t op, const uint8_t *smac, const uint8_t *sip, const uint8_t *tip);

static void send_arp(uint16_t op, const uint8_t *sip, const uint8_t *tmac, const uint8_t *tip, const uint8_t *dmac)
{
    uint8_t *a = eth_tx_begin(dmac, 0x0806);

    if (!a)
        return;
    put16(a, 1);
    put16(a + 2, 0x0800);
    a[4] = 6;
    a[5] = 4;
    put16(a + 6, op);
    memcpy(a + 8, net_mac, 6);
    memcpy(a + 14, sip, 4);
    memcpy(a + 18, tmac, 6);
    memcpy(a + 24, tip, 4);
    fec_tx_send(ETH_HLEN + 28);
}

static void arp_input(const uint8_t *eth, const uint8_t *a, uint16_t len)
{
    (void)eth;
    if (len < 28 || be16(a) != 1 || be16(a + 2) != 0x0800 || a[4] != 6 || a[5] != 4)
        return;
    net_cnt.arp_rx++;
    fallback_arp_check(be16(a + 6), a + 8, a + 14, a + 24);
    if (be16(a + 6) == 2)
        tftp_arp(a + 14, a + 8);
    if (be16(a + 6) == 1 && have_ip() && memcmp(a + 24, net_ip, 4) == 0)
        send_arp(2, net_ip, a + 8, a + 14, a + 8);
}

static void gratuitous_arp(void)
{
    if (have_ip())
        send_arp(1, net_ip, zero_mac, net_ip, bcast_mac);
}

void net_arp_request(const uint8_t *ip)
{
    if (have_ip())
        send_arp(1, net_ip, zero_mac, ip, bcast_mac);
}

/* "does anybody use this address?" without claiming it (RFC 5227) */
static void arp_probe(const uint8_t *ip)
{
    send_arp(1, ip_any, zero_mac, ip, bcast_mac);
}

/* --------------------------------------------------------------- ICMP */

static void icmp_input(const uint8_t *eth, const uint8_t *ip, const uint8_t *p, uint16_t len)
{
    uint8_t *o;

    net_cnt.icmp_rx++;
    if (len < 8 || p[0] != 8 || len > 1400)
        return;                                 /* echo request only */
    if (csum_fold(csum_add(0, p, len)) != 0)
        return;
    o = ip_tx_begin(eth + 6, ip + 12, 1);
    if (!o)
        return;
    memcpy(o, p, len);
    o[0] = 0;                                   /* echo reply */
    put16(o + 2, 0);
    put16(o + 2, csum_fold(csum_add(0, o, len)));
    ip_tx_end(len);
}

/* --------------------------------------------------------------- DHCP */

/* With no server the switch falls back to the static address (cfg.ip), but
 * keeps asking and moves to a lease as soon as it gets one. It must not
 * disturb a network where it is used as a plain unmanaged switch, so the
 * fallback address is probed first, not taken if somebody has it, and
 * given up again if another user of it shows up (several of these
 * switches in one network, or a cable plugged in later). */
#define DH_FAST_MS      4000u       /* DISCOVER interval at first... */
#define DH_FAST_FOR_MS  60000u      /* ...for this long after start or link up */
#define DH_SLOW_MS      30000u      /* then this */
#define DH_LEASE_MAX_S  2000000u    /* 23 days; keeps the ms timers in 32 bits */
#define FB_WAIT_MS      30000u      /* no lease for this long: try the fallback */
#define FB_RETRY_MS     60000u      /* address was taken: try again after this */
#define FB_PROBES       3u          /* one per second */

enum { DH_OFF = 0, DH_DISCOVER, DH_REQUEST, DH_BOUND, DH_RENEW };
static uint8_t dh_state;
static uint32_t dh_xid, dh_timer, dh_lease_s, dh_bound_at;
static uint32_t dh_fast_at;                 /* start of the fast DISCOVER phase */
static uint8_t  dh_slow;
static uint8_t  fb_held, fb_probes;         /* net_ip is the fallback address; probes sent */
static uint32_t fb_from, fb_wait;           /* next step fb_wait ms after fb_from */
static uint8_t dh_offer_ip[4], dh_server[4];

static uint32_t dh_random(void)
{
    dh_xid = dh_xid * 1103515245u + 12345u;
    return dh_xid >> 16;
}

static void dhcp_send(uint8_t type)
{
    uint8_t *u = ip_tx_begin(bcast_mac, ip_bcast, 17), *d, *o;
    unsigned n;

    if (!u)
        return;
    /* send from 0.0.0.0 unless renewing a lease we hold */
    if (dh_state != DH_RENEW)
        memcpy(u - IP_HLEN + 12, ip_any, 4);
    d = u + 8;
    memset(d, 0, 240);
    d[0] = 1; d[1] = 1; d[2] = 6;
    put32(d + 4, dh_xid);
    put16(d + 10, 0x8000);                      /* please broadcast the reply */
    if (dh_state == DH_RENEW)
        memcpy(d + 12, net_ip, 4);              /* ciaddr */
    memcpy(d + 28, net_mac, 6);
    put32(d + 236, 0x63825363);
    o = d + 240;
    *o++ = 53; *o++ = 1; *o++ = type;
    *o++ = 61; *o++ = 7; *o++ = 1; memcpy(o, net_mac, 6); o += 6;
    if (type == 3 && dh_state != DH_RENEW) {    /* not allowed when renewing */
        *o++ = 50; *o++ = 4; memcpy(o, dh_offer_ip, 4); o += 4;
        *o++ = 54; *o++ = 4; memcpy(o, dh_server, 4); o += 4;
    }
    n = strlen(cfg.hostname);
    if (n) {
        *o++ = 12; *o++ = (uint8_t)n; memcpy(o, cfg.hostname, n); o += n;
    }
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 51;
    *o++ = 255;
    n = (unsigned)(o - d);
    if (n < 300) {
        memset(o, 0, 300 - n);
        n = 300;
    }
    put16(u, 68);
    put16(u + 2, 67);
    put16(u + 4, (uint16_t)(8 + n));
    put16(u + 6, 0);                            /* no UDP checksum */
    ip_tx_end((uint16_t)(8 + n));
    dh_timer = millis();
}

static void set_ip(const uint8_t *ip)
{
    memcpy(net_ip, ip, 4);
    memcpy(STATUS->ip, net_ip, 4);
}

static void fallback_schedule(uint32_t wait, uint32_t jitter_mask)
{
    fb_probes = 0;
    fb_from = millis();
    /* the random part keeps switches powered on together from probing in step */
    fb_wait = wait + (dh_random() & jitter_mask);
}

/* start over without an address */
static void dhcp_restart(void)
{
    set_ip(ip_any);
    fb_held = 0;
    net_dhcp_state = 1;
    dh_state = DH_DISCOVER;
    dh_fast_at = dh_timer = millis();
    dh_slow = 0;
    fallback_schedule(FB_WAIT_MS, 0x0FFF);
}

/* Is somebody else using, or about to use, our fallback address? */
static void fallback_arp_check(uint16_t op, const uint8_t *smac, const uint8_t *sip, const uint8_t *tip)
{
    if ((!fb_held && !fb_probes) || memcmp(smac, net_mac, 6) == 0)
        return;
    if (memcmp(sip, cfg.ip, 4) != 0
        && !(!fb_held && op == 1 && memcmp(sip, ip_any, 4) == 0 && memcmp(tip, cfg.ip, 4) == 0))
        return;
    printf("dhcp: fallback address %u.%u.%u.%u is used by %02x:%02x:%02x:%02x:%02x:%02x, not taking it\n",
           cfg.ip[0], cfg.ip[1], cfg.ip[2], cfg.ip[3],
           smac[0], smac[1], smac[2], smac[3], smac[4], smac[5]);
    if (fb_held) {
        fb_held = 0;
        set_ip(ip_any);
    }
    fallback_schedule(FB_RETRY_MS, 0x3FFF);
}

static void fallback_poll(uint32_t now)
{
    if (fb_held || now - fb_from < fb_wait || cfg.ip[0] == 0 || cfg.ip[0] >= 224)
        return;
    fb_from = now;
    fb_wait = 1000;
    if (fb_probes < FB_PROBES) {
        fb_probes++;
        arp_probe(cfg.ip);
        return;
    }
    fb_probes = 0;
    fb_held = 1;
    memcpy(net_mask, cfg.mask, 4);
    memcpy(net_gw, cfg.gw, 4);
    set_ip(cfg.ip);
    printf("dhcp: no answer, web UI meanwhile at http://%u.%u.%u.%u/\n",
           net_ip[0], net_ip[1], net_ip[2], net_ip[3]);
    gratuitous_arp();
}

static const uint8_t *dhcp_opt(const uint8_t *o, const uint8_t *end, uint8_t code, uint8_t minlen)
{
    while (o < end && *o != 255) {
        if (*o == 0) { o++; continue; }
        if (o + 2 > end || o + 2 + o[1] > end)
            return 0;
        if (o[0] == code)
            return o[1] >= minlen ? o + 2 : 0;
        o += 2 + o[1];
    }
    return 0;
}

static void dhcp_input(const uint8_t *d, uint16_t len)
{
    const uint8_t *end = d + len, *t, *sid, *m, *r, *l;

    if (dh_state == DH_OFF || len < 244 || d[0] != 2 || be32(d + 4) != dh_xid
        || memcmp(d + 28, net_mac, 6) || be32(d + 236) != 0x63825363)
        return;
    t = dhcp_opt(d + 240, end, 53, 1);
    sid = dhcp_opt(d + 240, end, 54, 4);
    if (!t)
        return;
    if (t[0] == 2 && dh_state == DH_DISCOVER && sid
        && memcmp(d + 16, ip_any, 4)) {                         /* OFFER */
        memcpy(dh_offer_ip, d + 16, 4);
        memcpy(dh_server, sid, 4);
        dh_state = DH_REQUEST;
        dhcp_send(3);
    } else if (t[0] == 5 && (dh_state == DH_REQUEST || dh_state == DH_RENEW)) {  /* ACK */
        m = dhcp_opt(d + 240, end, 1, 4);
        r = dhcp_opt(d + 240, end, 3, 4);
        l = dhcp_opt(d + 240, end, 51, 4);
        if (memcmp(d + 16, ip_any, 4) == 0)
            return;
        fb_held = fb_probes = 0;
        set_ip(d + 16);
        if (m) memcpy(net_mask, m, 4);
        memcpy(net_gw, r ? r : ip_any, 4);
        if (sid) memcpy(dh_server, sid, 4);
        dh_lease_s = l ? be32(l) : 3600;
        if (dh_lease_s < 60) dh_lease_s = 60;
        if (dh_lease_s > DH_LEASE_MAX_S) dh_lease_s = DH_LEASE_MAX_S;
        dh_bound_at = millis();
        if (dh_state != DH_RENEW)
            printf("dhcp: web UI at http://%u.%u.%u.%u/ (lease %u s)\n",
                   net_ip[0], net_ip[1], net_ip[2], net_ip[3], dh_lease_s);
        dh_state = DH_BOUND;
        net_dhcp_state = 2;
        gratuitous_arp();
    } else if (t[0] == 6 && dh_state == DH_RENEW) {             /* NAK: lease is gone */
        dhcp_restart();
    } else if (t[0] == 6 && dh_state == DH_REQUEST) {
        dh_state = DH_DISCOVER;     /* the timer sends the next one: never loop at wire speed */
    }
}

static void dhcp_poll(void)
{
    uint32_t now = millis();

    switch (dh_state) {
    case DH_DISCOVER:
    case DH_REQUEST:
        if (now - dh_fast_at > DH_FAST_FOR_MS)
            dh_slow = 1;
        if (now - dh_timer > (dh_slow && dh_state == DH_DISCOVER ? DH_SLOW_MS : DH_FAST_MS)) {
            dh_state = DH_DISCOVER;
            dh_random();
            dhcp_send(1);
            dh_timer = now;
            if (fb_held)
                arp_probe(cfg.ip);          /* still the only one with it? */
        }
        fallback_poll(now);
        break;
    case DH_BOUND:
        if (now - dh_bound_at > dh_lease_s * 500u) {        /* T1 = lease / 2 */
            dh_state = DH_RENEW;
            dhcp_send(3);
        }
        break;
    case DH_RENEW:
        if (now - dh_bound_at > dh_lease_s * 1000u) {       /* lease ran out */
            dhcp_restart();
            dhcp_send(1);
        } else {
            uint32_t retry = dh_lease_s * 60u;              /* 10..60 s */
            retry = retry < 10000u ? 10000u : retry > 60000u ? 60000u : retry;
            if (now - dh_timer > retry) {
                dhcp_send(3);
                dh_timer = now;
            }
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------ IP / UDP */

static void udp_input(const uint8_t *eth, const uint8_t *ip, const uint8_t *p, uint16_t len, int for_me)
{
    uint16_t ulen;

    net_cnt.udp_rx++;
    if (len < 8)
        return;
    ulen = be16(p + 4);
    if (ulen < 8 || ulen > len)
        return;
    if (be16(p + 2) == 68 && be16(p) == 67)
        dhcp_input(p + 8, (uint16_t)(ulen - 8));
    else if (for_me)
        tftp_input(eth, ip, p, ulen);
}

static void ip_input(const uint8_t *eth, const uint8_t *ip, uint16_t len)
{
    unsigned hl;
    uint16_t tot;
    int for_me;

    if (len < IP_HLEN || (ip[0] >> 4) != 4)
        return;
    hl = (ip[0] & 0x0Fu) * 4u;
    tot = be16(ip + 2);
    if (hl < IP_HLEN || tot < hl || tot > len)
        return;
    if (be16(ip + 6) & 0x3FFF)                  /* fragments: not supported */
        return;
    if (csum_fold(csum_add(0, ip, hl)) != 0)
        return;
    for_me = have_ip() && memcmp(ip + 16, net_ip, 4) == 0;
    switch (ip[9]) {
    case 1:
        if (for_me)
            icmp_input(eth, ip, ip + hl, (uint16_t)(tot - hl));
        break;
    case 6:
        if (for_me) {
            net_cnt.tcp_rx++;
            tcp_input(eth, ip, ip + hl, (uint16_t)(tot - hl));
        }
        break;
    case 17:
        udp_input(eth, ip, ip + hl, (uint16_t)(tot - hl), for_me);   /* DHCP may arrive unicast or broadcast */
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------- public */

void net_init(const uint8_t *mac)
{
    memcpy(net_mac, mac, 6);
    dh_xid = be32(mac + 2) ^ micros();
    tb_last = millis();
}

void net_configure(void)
{
    if (cfg.dhcp) {
        dhcp_restart();
        dhcp_send(1);
    } else {
        dh_state = DH_OFF;
        net_dhcp_state = 0;
        fb_held = fb_probes = 0;
        set_ip(cfg.ip);
        memcpy(net_mask, cfg.mask, 4);
        memcpy(net_gw, cfg.gw, 4);
        gratuitous_arp();
    }
}

/* A cable was plugged in: there may be a DHCP server now. */
void net_link_up(void)
{
    if (dh_state != DH_DISCOVER && dh_state != DH_REQUEST)
        return;
    dh_fast_at = millis();
    dh_slow = 0;
}

void net_poll(void)
{
    uint8_t *f;
    uint16_t len;
    int n;

    for (n = 0; n < 8 && (f = fec_rx_get(&len)) != 0; n++) {
        uint16_t type = be16(f + 12);
        if (len >= ETH_HLEN) {
            if (type == 0x0806)
                arp_input(f, f + ETH_HLEN, (uint16_t)(len - ETH_HLEN));
            else if (type == 0x0800)
                ip_input(f, f + ETH_HLEN, (uint16_t)(len - ETH_HLEN));
            else
                net_cnt.dropped++;
        }
        fec_rx_done();
    }
    dhcp_poll();
    tcp_poll();
    tftp_poll();
}
