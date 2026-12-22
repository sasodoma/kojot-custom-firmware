#ifndef MDIO_H
#define MDIO_H

#include <stdint.h>

/* bus 0 = mux select low (switch chip 0 and fiber PHY), bus 1 = high (chip 1) */
void mdio_init(void);
void mdio_reinit_speed(void);             /* after an FEC reset */
int  mdio_read(int bus, int phy, int reg, uint16_t *val);   /* 0 = ok */
int  mdio_write(int bus, int phy, int reg, uint16_t val);
uint16_t mdio_rd(int bus, int phy, int reg);                /* 0xFFFF on error */

/* Atheros PHY extras: debug registers (29/30) and MMD (13/14). */
int  phy_dbg_write(int bus, int phy, uint16_t reg, uint16_t val);
int  phy_mmd_write(int bus, int phy, uint16_t dev, uint16_t reg, uint16_t val);

extern uint32_t mdio_errors;

#endif
