/*
 * SFP module information over I2C (SFF-8472). Only boards that got an SFP
 * cage have this: the original 2x5 SFF module has no I2C, and then nothing
 * answers and sfp.present stays 0.
 */
#ifndef SFP_H
#define SFP_H

#include <stdint.h>

#define SFP_ID_LEN  96       /* address 0xA0, bytes 0-95: type, vendor, serial number */
#define SFP_DD_LEN  112      /* address 0xA2, bytes 0-111: limits, calibration, live values */

struct sfp_info {
    uint8_t present;         /* a module answers and id[] is complete */
    uint8_t has_dd;          /* dd[] is complete */
    uint8_t id[SFP_ID_LEN];
    uint8_t dd[SFP_DD_LEN];
};
extern struct sfp_info sfp;

void sfp_init(void);
void sfp_poll(uint32_t now);     /* from the main loop, reads 8 bytes at a time */
int  sfp_lines(void);            /* bit 0 = SDA, bit 1 = SCL: levels with nobody driving */

#endif
