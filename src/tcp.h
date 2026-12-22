#ifndef TCP_H
#define TCP_H

#include <stdint.h>

#include "board.h"

#ifdef RAM_BUILD
#define TCP_NCONN   3        /* RAM test image: code and data share the 64 KB SRAM */
#else
#define TCP_NCONN   BOARD_TCP_NCONN
#endif
#define TCP_BUF     1600     /* request body, then response header + body */
#define TCP_HDR_RES 192      /* room reserved in front of a dynamic body */

struct tcb {
    uint8_t  state;
    uint8_t  fin_rcvd, unused0, retries;
    uint8_t  cwnd, dupacks;      /* segments allowed in flight, duplicate ACK count */
    uint8_t  pad[2];
    uint8_t  rmac[6];
    uint8_t  rip[4];
    uint16_t rport;
    uint16_t mss, rwnd;
    uint32_t iss, rcv_nxt, snd_una, snd_nxt, snd_max;
    uint32_t timer, rto, last_rx;

    /* what to send: p1[0..l1) followed by p2[0..l2), then FIN */
    const uint8_t *p1, *p2;
    uint32_t l1, l2;
    uint8_t  have_resp;

    /* HTTP request parser */
    uint8_t  hstate, method, authed, llen;
    uint16_t blen;
    uint32_t clen;
    char     line[100];
    char     path[40];
    uint8_t  buf[TCP_BUF];
};

void tcp_input(const uint8_t *eth, const uint8_t *ip, const uint8_t *seg, uint16_t len);
void tcp_poll(void);
void tcp_output(struct tcb *t);
int  tcp_active(void);

/* implemented by http.c */
void http_reset(struct tcb *t);
void http_input(struct tcb *t, const uint8_t *data, uint16_t len);

#endif
