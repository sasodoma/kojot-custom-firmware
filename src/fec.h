#ifndef FEC_H
#define FEC_H

#include <stdint.h>

#define FEC_BUF_SIZE 1536u       /* multiple of 16, >= 1518 */

void     fec_init(const uint8_t *mac);
uint8_t *fec_rx_get(uint16_t *len);   /* next received frame or 0 */
void     fec_rx_done(void);           /* give the frame back to the DMA */
uint8_t *fec_tx_buf(void);            /* free TX buffer or 0 if all busy */
void     fec_tx_send(uint16_t len);   /* send the buffer from fec_tx_buf() */
void     fec_check(void);
int      fec_loop_test(uint16_t *len);  /* debug: internal loopback, BD status or -1 */             /* recover from errors, call often */

struct fec_counters {
    uint32_t rx, tx, rx_err, tx_busy, resets;
};
extern struct fec_counters fec_cnt;

#endif
