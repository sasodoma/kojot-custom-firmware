/* Firmware slots: update over the web, confirm, fallback bookkeeping. */
#ifndef FWUPDATE_H
#define FWUPDATE_H

#include <stdint.h>
#include "fmt.h"

void fw_init(void);         /* at boot: note which slot runs, mark a failed slot bad */
void fw_poll(void);         /* main loop: reboot an unconfirmed firmware after a while */
void fw_confirm(void);      /* the web UI was reached: keep this firmware */
int  fw_running_slot(void); /* 0 = A, 1 = B, -1 = RAM build */
void fw_print(void);        /* console */
void fw_json(struct buf *b);

/* streaming update; each returns 0 or an error message */
const char *fw_begin(uint32_t total);
const char *fw_data(const uint8_t *d, uint32_t n);
const char *fw_end(void);

#endif
