/*
 * Firmware update from a TFTP server, for installations that already have
 * one: the switch fetches the same .kfw file the web page takes and feeds
 * it to fwupdate.c.
 *
 * Plain RFC 1350: 512-byte blocks, no options. The file size comes from
 * the .kfw header in the first block. This is the only place where the
 * switch talks to a host first, so it asks for that one MAC address here
 * and there is no general ARP cache.
 */
#include "sys.h"
#include "fmt.h"
#include "uart.h"
#include "net.h"
#include "fwimg.h"
#include "fwupdate.h"
#include "app.h"
#include "tftp.h"

#ifndef RAM_BUILD

#define BLOCK       512u
#define RETRY_MS    1000u
#define RETRIES     8u

enum { OP_RRQ = 1, OP_DATA = 3, OP_ACK = 4, OP_ERROR = 5 };
enum { ST_IDLE = 0, ST_RUN, ST_DONE, ST_FAILED };
enum { PH_ARP, PH_REQUEST, PH_DATA };

static struct {
    uint8_t  state, phase, tries;
    uint8_t  server[4], hop[4], mac[6];     /* hop: the server or the gateway */
    uint16_t port, sport;                   /* ours, the server's */
    uint16_t block;                         /* last one received */
    uint32_t timer, total, got;
    const char *err;
    char     file[64];
} tf;

static void send_packet(void)
{
    uint8_t *u, *d;
    unsigned n;

    tf.timer = millis();
    if (tf.phase == PH_ARP) {
        net_arp_request(tf.hop);
        return;
    }
    u = ip_tx_begin(tf.mac, tf.server, 17);
    if (!u)
        return;                             /* the retry timer tries again */
    d = u + 8;
    if (tf.phase == PH_REQUEST) {
        n = strlen(tf.file) + 1;
        put16(d, OP_RRQ);
        memcpy(d + 2, tf.file, n);
        memcpy(d + 2 + n, "octet", 6);
        n += 8;
    } else if (tf.state == ST_RUN) {
        put16(d, OP_ACK);
        put16(d + 2, tf.block);
        n = 4;
    } else {
        put32(d, (uint32_t)OP_ERROR << 16);     /* code 0, empty text */
        d[4] = 0;
        n = 5;
    }
    put16(u, tf.port);
    put16(u + 2, tf.phase == PH_REQUEST ? 69 : tf.sport);
    put16(u + 4, (uint16_t)(8 + n));
    put16(u + 6, 0);                        /* no checksum; the image has its own CRC */
    ip_tx_end((uint16_t)(8 + n));
}

static void fail(const char *why)
{
    tf.state = ST_FAILED;
    tf.err = why;
    printf("tftp: %s\n", why);
    if (tf.phase == PH_DATA)
        send_packet();                      /* tell the server to stop */
}

const char *tftp_start(const uint8_t *server, const char *file)
{
    int i, local = 1;

    if (tf.state == ST_RUN)
        return "a TFTP update is already running";
    if (server[0] == 0 || server[0] >= 224)
        return "bad server address";
    if (!*file || strlen(file) >= sizeof(tf.file))
        return "bad file name";
    memset(&tf, 0, sizeof(tf));
    memcpy(tf.server, server, 4);
    strlcpy_(tf.file, file, sizeof(tf.file));
    for (i = 0; i < 4; i++)
        if ((server[i] ^ net_ip[i]) & net_mask[i])
            local = 0;
    memcpy(tf.hop, local ? server : net_gw, 4);
    tf.port = (uint16_t)(49152u + (micros() & 0x3FFFu));
    tf.state = ST_RUN;
    tf.phase = PH_ARP;
    printf("tftp: getting %s from %u.%u.%u.%u\n", file, server[0], server[1], server[2], server[3]);
    send_packet();
    return 0;
}

void tftp_abort(const char *why)
{
    if (tf.state == ST_RUN)
        fail(why);
}

void tftp_arp(const uint8_t *ip, const uint8_t *mac)
{
    if (tf.state != ST_RUN || tf.phase != PH_ARP || memcmp(ip, tf.hop, 4) || (mac[0] & 1))
        return;
    memcpy(tf.mac, mac, 6);
    tf.phase = PH_REQUEST;
    tf.tries = 0;
    send_packet();
}

void tftp_input(const uint8_t *eth, const uint8_t *ip, const uint8_t *u, uint16_t len)
{
    const uint8_t *d = u + 8;
    const char *err;
    uint16_t op;

    (void)eth;
    if (tf.state != ST_RUN || tf.phase == PH_ARP || be16(u + 2) != tf.port
        || memcmp(ip + 12, tf.server, 4) || len < 12
        || (tf.phase == PH_DATA && be16(u) != tf.sport))
        return;
    len = (uint16_t)(len - 12);
    op = be16(d);
    if (op == OP_ERROR) {
        fail(be16(d + 2) == 1 ? "the server does not have that file" : "the server refused the request");
        return;
    }
    /* a repeated block needs no answer: our own timer repeats a lost ACK */
    if (op != OP_DATA || be16(d + 2) != (uint16_t)(tf.block + 1u) || len > BLOCK)
        return;
    d += 4;
    if (tf.phase == PH_REQUEST) {
        tf.sport = be16(u);
        tf.phase = PH_DATA;
        if (len < KF_HDR_SIZE || rd32be(d + KF_MAGIC) != KFW_MAGIC) {
            fail("not a Kojot firmware file");
            return;
        }
        tf.total = rd32be(d + KF_OFF_B) + rd32be(d + KF_LEN_B);
        err = fw_begin(tf.total);
        if (err) {
            fail(err);
            return;
        }
    }
    tf.block++;
    tf.tries = 0;
    tf.got += len;
    err = fw_data(d, len);
    if (err) {
        fail(err);
        return;
    }
    send_packet();                          /* the ACK */
    if (len == BLOCK)
        return;
    err = fw_end();
    if (err) {
        fail(err);
        return;
    }
    tf.state = ST_DONE;
    app_schedule(APP_REBOOT);
}

void tftp_poll(void)
{
    if (tf.state != ST_RUN || millis() - tf.timer < RETRY_MS)
        return;
    if (++tf.tries > RETRIES)
        fail(tf.phase == PH_ARP ? "the server (or the gateway to it) does not answer"
           : tf.phase == PH_REQUEST ? "no answer from a TFTP server at that address"
           : "the transfer stopped");
    else
        send_packet();
}

void tftp_json(struct buf *b)
{
    if (tf.state == ST_IDLE)
        return;
    bprintf(b, ",\"tftp\":{\"st\":%u,\"pct\":%u,\"err\":\"%s\"}", tf.state,
            tf.total ? (tf.got >> 4) * 100u / (tf.total >> 4) : 0u, tf.err ? tf.err : "");
}

#else   /* no slots to write to */

const char *tftp_start(const uint8_t *server, const char *file) { return fw_begin(0); }
void tftp_abort(const char *why) { }
void tftp_poll(void) { }
void tftp_json(struct buf *b) { }
void tftp_arp(const uint8_t *ip, const uint8_t *mac) { }
void tftp_input(const uint8_t *eth, const uint8_t *ip, const uint8_t *udp, uint16_t len) { }

#endif
