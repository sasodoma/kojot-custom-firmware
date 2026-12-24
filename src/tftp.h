/* Firmware update fetched from a TFTP server (tftp.c). */
#ifndef TFTP_H
#define TFTP_H

#include <stdint.h>
#include "fmt.h"

const char *tftp_start(const uint8_t *server, const char *file);   /* 0 or an error */
void tftp_abort(const char *why);      /* a web upload takes over */
void tftp_poll(void);
void tftp_json(struct buf *b);         /* ,"tftp":{"st":1 running|2 done|3 failed,"pct":..,"err":".."} once used */

/* from net.c */
void tftp_arp(const uint8_t *ip, const uint8_t *mac);
void tftp_input(const uint8_t *eth, const uint8_t *ip, const uint8_t *udp, uint16_t len);

#endif
