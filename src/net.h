#ifndef NET_H
#define NET_H

#include <stdint.h>

extern uint8_t net_mac[6];
extern uint8_t net_ip[4], net_mask[4], net_gw[4];
extern uint8_t net_dhcp_state;           /* 0 off, 1 searching, 2 bound */

struct net_counters {
    uint32_t arp_rx, icmp_rx, tcp_rx, udp_rx, dropped, tx_nobuf, tx_limited;
};
extern struct net_counters net_cnt;

void net_init(const uint8_t *mac);
void net_configure(void);               /* (re)apply IP settings from cfg */
void net_link_up(void);                 /* a port got link: look for DHCP again soon */
void net_arp_request(const uint8_t *ip); /* the answer goes to tftp_arp() */
void net_poll(void);                    /* handle received frames + timers */

/* helpers shared with tcp.c */
uint16_t be16(const uint8_t *p);
uint32_t be32(const uint8_t *p);
void put16(uint8_t *p, uint16_t v);
void put32(uint8_t *p, uint32_t v);
uint32_t csum_add(uint32_t sum, const uint8_t *p, unsigned len);
uint16_t csum_fold(uint32_t sum);

/* Get a TX frame with Ethernet + IPv4 header prepared; returns pointer to
 * the IP payload, or 0 if no buffer / over the software TX budget. */
uint8_t *ip_tx_begin(const uint8_t *dmac, const uint8_t *dip, uint8_t proto);
void     ip_tx_end(uint16_t payload_len);

#define ETH_HLEN 14
#define IP_HLEN  20

#endif
