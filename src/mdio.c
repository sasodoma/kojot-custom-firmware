/* Clause-22 MDIO through the FEC, with a mux (PIN_MDIO_SEL) in front of the chips. */
#include "fecregs.h"
#include "board.h"
#include "sys.h"
#include "gpio.h"
#include "mdio.h"

uint32_t mdio_errors;
static struct gpio_pin sel;
static int sel_level = -1;

void mdio_reinit_speed(void)
{
    uint32_t speed = (FEC_CLOCK_HZ + 2u * MDIO_MDC_HZ - 1u) / (2u * MDIO_MDC_HZ);
    FEC_MSCR = MSCR_MII_SPEED(speed);
}

void mdio_init(void)
{
    chip_mdio_pins();
    mdio_reinit_speed();
    gpio_parse(PIN_MDIO_SEL, &sel);
    gpio_output(&sel, 0);
    sel_level = 0;
}

static void select_bus(int bus)
{
    int lvl = bus & 1;
    if (lvl != sel_level) {
        gpio_write(&sel, lvl);
        sel_level = lvl;
        udelay(2);
    }
}

static int xfer(uint32_t frame, uint16_t *out)
{
    uint32_t start = micros();

    FEC_EIR = FEC_EIR_MII;
    FEC_MMFR = frame;
    while (!(FEC_EIR & FEC_EIR_MII)) {
        if ((uint32_t)(micros() - start) > 1000u) {
            mdio_errors++;
            return -1;
        }
    }
    FEC_EIR = FEC_EIR_MII;
    if (out)
        *out = (uint16_t)FEC_MMFR;
    return 0;
}

int mdio_read(int bus, int phy, int reg, uint16_t *val)
{
    select_bus(bus);
    return xfer(MMFR_ST_01 | MMFR_OP_READ | MMFR_PA(phy) | MMFR_RA(reg) | MMFR_TA_10, val);
}

int mdio_write(int bus, int phy, int reg, uint16_t val)
{
    select_bus(bus);
    return xfer(MMFR_ST_01 | MMFR_OP_WRITE | MMFR_PA(phy) | MMFR_RA(reg) | MMFR_TA_10 | val, 0);
}

uint16_t mdio_rd(int bus, int phy, int reg)
{
    uint16_t v;
    return mdio_read(bus, phy, reg, &v) ? 0xFFFF : v;
}

int phy_dbg_write(int bus, int phy, uint16_t reg, uint16_t val)
{
    return mdio_write(bus, phy, 29, reg) | mdio_write(bus, phy, 30, val);
}

int phy_mmd_write(int bus, int phy, uint16_t dev, uint16_t reg, uint16_t val)
{
    return mdio_write(bus, phy, 13, dev)
         | mdio_write(bus, phy, 14, reg)
         | mdio_write(bus, phy, 13, (uint16_t)(0x4000 | dev))
         | mdio_write(bus, phy, 14, val);
}
