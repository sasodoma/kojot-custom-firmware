#ifndef SWITCH_H
#define SWITCH_H

#include <stdint.h>
#include "config.h"

struct port_state {
    uint8_t link;             /* 1 = up */
    uint8_t duplex;           /* 1 = full */
    uint8_t flow;             /* 1 = pause negotiated */
    uint8_t pad;
    uint16_t speed;           /* 10 / 100 / 1000 */
};

struct port_stats {
    uint32_t rx_bytes_lo, rx_bytes_hi, tx_bytes_lo, tx_bytes_hi;
    uint32_t rx_pkts, tx_pkts;
    uint32_t rx_bcast, rx_mcast, tx_bcast, tx_mcast;
    uint32_t rx_err, tx_err, rx_drop;
};

extern struct port_state port_state[NPORTS];
extern struct port_stats port_stats[NPORTS];
extern uint8_t switch_ok[2];          /* chip answered with device id 0x12 */
extern uint8_t switch_rev[2];
extern uint8_t fiber_mode_now;        /* FIBER_1000 or FIBER_100 */

int  switch_init(const uint8_t *mac);  /* reset + base setup, 0 = both chips ok */
void switch_apply(const struct config *c);
void switch_poll(void);                /* call often: link/MIB/fiber timers */
void switch_clear_counters(void);
void switch_vtu_dump(void);
void switch_mcast_dump(void);
void switch_set_mac(const uint8_t *mac);

/* front port -> chip/port */
int fp_chip(int fp);
int fp_hwport(int fp);

#endif
