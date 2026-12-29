/*
 * Small TCP server for the web UI (port 80 only).
 *
 * One request per connection: the response is a fixed byte range (two
 * pieces, see struct tcb), so retransmission simply re-sends from the
 * last acknowledged offset. Up to 4 segments are kept in flight (1 after
 * a loss, growing back by one per ACK), with fast retransmit. snd_max
 * remembers the highest sequence sent, so ACKs for data sent before a
 * go-back are still accepted. There
 * is no TIME_WAIT; slots are freed as soon as both FINs are through, or
 * after timeouts, so a stuck client can never hold the server.
 */
#include "sys.h"
#include "fmt.h"
#include "net.h"
#include "tcp.h"

enum { T_FREE = 0, T_SYN_RCVD, T_EST };

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

#define RTO_MIN     250u
#define RTO_MAX     4000u
#define MAX_RETRIES 7
#define IDLE_MS     15000u
#define RWND        2048u
/* Largest segment, both ways. Makes packets of at most 1300 bytes, not 1500,
 * so that they fit through VPN and similar links without path MTU discovery. */
#define MSS_MAX     1260u

static struct tcb conns[TCP_NCONN];

int tcp_active(void)
{
    int i, n = 0;
    for (i = 0; i < TCP_NCONN; i++)
        if (conns[i].state != T_FREE)
            n++;
    return n;
}

static int seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static int seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }

static uint16_t tcp_csum(const uint8_t *src, const uint8_t *dst, const uint8_t *seg, uint16_t len)
{
    uint32_t s = 0;
    s = csum_add(s, src, 4);
    s = csum_add(s, dst, 4);
    s += 6u + len;
    s = csum_add(s, seg, len);
    return csum_fold(s);
}

/* Build and send one segment. data may be split over the two pieces. */
static int send_seg(const uint8_t *dmac, const uint8_t *dip, uint16_t sport, uint16_t dport,
                    uint32_t seq, uint32_t ack, uint8_t flags, struct tcb *t,
                    uint32_t off, uint16_t dlen, int syn_opt)
{
    uint8_t *s = ip_tx_begin(dmac, dip, 6);
    uint16_t hl = syn_opt ? 24 : 20, n;

    if (!s)
        return -1;
    put16(s, sport);
    put16(s + 2, dport);
    put32(s + 4, seq);
    put32(s + 8, ack);
    s[12] = (uint8_t)((hl / 4) << 4);
    s[13] = flags;
    put16(s + 14, RWND);
    put16(s + 16, 0);
    put16(s + 18, 0);
    if (syn_opt) {
        s[20] = 2; s[21] = 4;
        put16(s + 22, MSS_MAX);
    }
    if (dlen && t) {
        uint8_t *d = s + hl;
        n = dlen;
        if (off < t->l1) {
            uint32_t k = t->l1 - off;
            if (k > n) k = n;
            memcpy(d, t->p1 + off, k);
            d += k;
            n = (uint16_t)(n - k);
            off = t->l1;
        }
        if (n)
            memcpy(d, t->p2 + (off - t->l1), n);
    }
    put16(s + 16, tcp_csum(net_ip, dip, s, (uint16_t)(hl + dlen)));
    ip_tx_end((uint16_t)(hl + dlen));
    return 0;
}

static void send_rst(const uint8_t *eth, const uint8_t *ip, const uint8_t *seg, uint16_t len)
{
    uint8_t flags = seg[13];
    uint16_t hl = (uint16_t)((seg[12] >> 4) * 4);
    uint32_t seq = be32(seg + 4), ack = be32(seg + 8);
    uint32_t dlen = (uint32_t)(len - hl) + ((flags & F_SYN) ? 1u : 0u) + ((flags & F_FIN) ? 1u : 0u);

    if (flags & F_RST)
        return;
    if (flags & F_ACK)
        send_seg(eth + 6, ip + 12, be16(seg + 2), be16(seg), ack, 0, F_RST, 0, 0, 0, 0);
    else
        send_seg(eth + 6, ip + 12, be16(seg + 2), be16(seg), 0, seq + dlen, F_RST | F_ACK, 0, 0, 0, 0);
}

static void t_free(struct tcb *t)
{
    t->state = T_FREE;
}

static void t_abort(struct tcb *t)
{
    send_seg(t->rmac, t->rip, 80, t->rport, t->snd_nxt, t->rcv_nxt, F_RST | F_ACK, 0, 0, 0, 0);
    t_free(t);
}

static void send_ack(struct tcb *t)
{
    send_seg(t->rmac, t->rip, 80, t->rport, t->snd_nxt, t->rcv_nxt, F_ACK, 0, 0, 0, 0);
}

static uint32_t total_len(struct tcb *t)
{
    return (uint32_t)t->l1 + t->l2;
}

/* sequence number of our FIN (data occupies iss+1 .. iss+total) */
static uint32_t fin_seq(struct tcb *t)
{
    return t->iss + 1u + total_len(t);
}

static int fin_acked(struct tcb *t)
{
    return t->have_resp && t->snd_una == fin_seq(t) + 1u;
}

static void sent_upto(struct tcb *t, uint32_t nxt)
{
    if (t->snd_una == t->snd_max)
        t->timer = millis();              /* first byte in flight starts the timer */
    t->snd_nxt = nxt;
    if (seq_lt(t->snd_max, nxt))
        t->snd_max = nxt;
}

/* Send whatever the window allows, starting at snd_nxt. */
void tcp_output(struct tcb *t)
{
    uint32_t base = t->iss + 1u, end, wnd_end;

    if (t->state == T_SYN_RCVD) {
        if (t->snd_nxt == t->iss
            && send_seg(t->rmac, t->rip, 80, t->rport, t->iss, t->rcv_nxt,
                        F_SYN | F_ACK, 0, 0, 0, 1) == 0)
            sent_upto(t, t->iss + 1u);
        return;
    }
    if (t->state != T_EST || !t->have_resp)
        return;

    end = fin_seq(t);
    wnd_end = t->snd_una + (t->rwnd ? t->rwnd : 1u);
    if (seq_lt(t->snd_una + (uint32_t)t->cwnd * t->mss, wnd_end))
        wnd_end = t->snd_una + (uint32_t)t->cwnd * t->mss;

    while (seq_lt(t->snd_nxt, end) && seq_lt(t->snd_nxt, wnd_end)) {
        uint32_t n = end - t->snd_nxt, room = wnd_end - t->snd_nxt;
        uint8_t flags = F_ACK;
        if (n > t->mss) n = t->mss;
        if (n > room) n = room;
        if (t->snd_nxt + n == end)
            flags |= F_PSH | F_FIN;               /* last piece carries the FIN */
        if (send_seg(t->rmac, t->rip, 80, t->rport, t->snd_nxt, t->rcv_nxt, flags,
                     t, t->snd_nxt - base, (uint16_t)n, 0))
            return;                                /* no TX buffer: try again later */
        sent_upto(t, t->snd_nxt + n + ((flags & F_FIN) ? 1u : 0u));
    }
    if (t->snd_nxt == end) {                       /* empty body, or FIN alone lost */
        if (send_seg(t->rmac, t->rip, 80, t->rport, end, t->rcv_nxt,
                     F_ACK | F_FIN, 0, 0, 0, 0) == 0)
            sent_upto(t, end + 1u);
    }
}

static struct tcb *find(const uint8_t *ip, uint16_t rport)
{
    int i;
    for (i = 0; i < TCP_NCONN; i++)
        if (conns[i].state != T_FREE && conns[i].rport == rport
            && memcmp(conns[i].rip, ip + 12, 4) == 0)
            return &conns[i];
    return 0;
}

static struct tcb *alloc(void)
{
    int i;
    struct tcb *oldest = 0;

    for (i = 0; i < TCP_NCONN; i++)
        if (conns[i].state == T_FREE)
            return &conns[i];
    /* all busy: recycle one that only waits for the client's FIN */
    for (i = 0; i < TCP_NCONN; i++)
        if (fin_acked(&conns[i])
            && (!oldest || seq_lt(conns[i].last_rx, oldest->last_rx)))
            oldest = &conns[i];
    if (oldest)
        t_free(oldest);
    return oldest;
}

void tcp_input(const uint8_t *eth, const uint8_t *ip, const uint8_t *seg, uint16_t len)
{
    struct tcb *t;
    uint16_t hl, dlen;
    uint8_t flags;
    uint32_t seq, ack;

    if (len < 20 || tcp_csum(ip + 12, ip + 16, seg, len) != 0)
        return;
    hl = (uint16_t)((seg[12] >> 4) * 4);
    if (hl < 20 || hl > len)
        return;
    flags = seg[13];
    seq = be32(seg + 4);
    ack = be32(seg + 8);
    dlen = (uint16_t)(len - hl);

    if (be16(seg + 2) != 80) {
        send_rst(eth, ip, seg, len);
        return;
    }
    t = find(ip, be16(seg));

    if (!t) {
        if ((flags & (F_SYN | F_ACK | F_RST)) != F_SYN) {
            send_rst(eth, ip, seg, len);
            return;
        }
        t = alloc();
        if (!t)
            return;                       /* client will retry the SYN */
        memset(t, 0, sizeof(*t) - TCP_BUF);
        t->state = T_SYN_RCVD;
        memcpy(t->rmac, eth + 6, 6);
        memcpy(t->rip, ip + 12, 4);
        t->rport = be16(seg);
        t->rcv_nxt = seq + 1u;
        t->iss = micros() * 2654435761u;
        t->snd_una = t->snd_nxt = t->snd_max = t->iss;
        t->rwnd = be16(seg + 14);
        t->mss = 536;
        t->rto = 500;
        t->cwnd = 2;
        t->last_rx = millis();
        {   /* MSS option */
            const uint8_t *o = seg + 20, *e = seg + hl;
            while (o < e && *o != 0) {
                if (*o == 1) { o++; continue; }
                if (o + 1 >= e || o[1] < 2) break;
                if (o[0] == 2 && o[1] == 4 && o + 4 <= e) {
                    uint16_t m = be16(o + 2);
                    t->mss = m > MSS_MAX ? MSS_MAX : (m < 64 ? 64 : m);
                }
                o += o[1];
            }
        }
        http_reset(t);
        tcp_output(t);
        return;
    }

    t->last_rx = millis();
    if (flags & F_RST) {
        t_free(t);
        return;
    }
    if (flags & F_SYN) {                  /* retransmitted SYN */
        if (t->state == T_SYN_RCVD) {
            t->snd_nxt = t->iss;
            tcp_output(t);
        }
        return;
    }
    if (!(flags & F_ACK))
        return;

    /* ACK processing: anything up to the highest sequence ever sent */
    if (seq_lt(t->snd_una, ack) && seq_le(ack, t->snd_max)) {
        t->snd_una = ack;
        if (seq_lt(t->snd_nxt, ack))
            t->snd_nxt = ack;             /* data resent after a go-back was already there */
        t->retries = 0;
        t->dupacks = 0;
        if (t->cwnd < 4)
            t->cwnd++;
        t->rto = RTO_MIN * 2u;
        t->timer = millis();
        if (t->state == T_SYN_RCVD)
            t->state = T_EST;
    }
    else if (ack == t->snd_una && t->snd_una != t->snd_max && !dlen && !(flags & F_FIN)
             && ++t->dupacks == 3) {
        /* fast retransmit: the first unacknowledged segment was lost */
        t->snd_nxt = t->snd_una;
        t->cwnd = 1;
        t->timer = millis();
    }
    t->rwnd = be16(seg + 14);
    if (t->state != T_EST)
        return;

    /* data, in order only */
    if (dlen || (flags & F_FIN)) {
        if (seq != t->rcv_nxt) {
            send_ack(t);                  /* out of order or duplicate */
            return;
        }
        if (dlen) {
            t->rcv_nxt += dlen;
            if (!t->have_resp)
                http_input(t, seg + hl, dlen);
        }
        if (flags & F_FIN) {
            t->rcv_nxt++;
            t->fin_rcvd = 1;
            if (!t->have_resp) {
                /* client closed before a full request: answer with nothing */
                t->l1 = t->l2 = 0;
                t->have_resp = 1;
            }
        }
        {
            uint32_t before = t->snd_nxt;
            if (t->have_resp)
                tcp_output(t);
            if (t->snd_nxt == before)
                send_ack(t);              /* nothing went out to carry the ACK */
        }
    }

    if (fin_acked(t) && t->fin_rcvd)
        t_free(t);                        /* both sides done */
    else if (t->have_resp)
        tcp_output(t);
}

void tcp_poll(void)
{
    uint32_t now = millis();
    int i;

    for (i = 0; i < TCP_NCONN; i++) {
        struct tcb *t = &conns[i];
        if (t->state == T_FREE)
            continue;
        if (now - t->last_rx > IDLE_MS) {
            t_abort(t);
            continue;
        }
        /* our FIN is acked and the client is slow to close: let it go */
        if (fin_acked(t)) {
            if (now - t->timer > 3000u)
                t_free(t);
            continue;
        }
        if (t->snd_una != t->snd_max && now - t->timer > t->rto) {
            if (++t->retries > MAX_RETRIES) {
                t_abort(t);
                continue;
            }
            t->rto = t->rto * 2u > RTO_MAX ? RTO_MAX : t->rto * 2u;
            t->cwnd = 1;
            t->dupacks = 0;
            /* go back: resend from the first unacknowledged byte */
            t->snd_nxt = t->state == T_SYN_RCVD ? t->iss : t->snd_una;
            t->timer = now;
        }
        tcp_output(t);
    }
}
