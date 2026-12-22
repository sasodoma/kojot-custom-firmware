/*
 * AR8328 register access over MDIO (data sheet 2.8): write addr[18:9] to
 * PHY 0x18 reg 0, then PHY 0x10|addr[8:6], reg addr[5:1] for the low half
 * and reg+1 for the high half (the write is committed on the high half).
 * The page is cached per chip; nothing else drives these buses.
 */
#include "sys.h"
#include "mdio.h"
#include "ar8328.h"

static int32_t page_cache[2] = { -1, -1 };

static int set_page(int chip, uint32_t addr, int *phy, int *reg)
{
    uint16_t page = (uint16_t)((addr >> 9) & 0x3FF);

    *reg = (int)((addr >> 1) & 0x1E);
    *phy = 0x10 | (int)((addr >> 6) & 0x7);
    if (page_cache[chip] != page) {
        if (mdio_write(chip, 0x18, 0, page)) {
            page_cache[chip] = -1;
            return -1;
        }
        page_cache[chip] = page;
    }
    return 0;
}

int ar_read(int chip, uint32_t addr, uint32_t *val)
{
    int phy, reg, r;
    uint16_t lo = 0xFFFF, hi = 0xFFFF;

    if (set_page(chip, addr, &phy, &reg)) {
        *val = 0xFFFFFFFFu;
        return -1;
    }
    r = mdio_read(chip, phy, reg, &lo);
    r |= mdio_read(chip, phy, reg + 1, &hi);
    *val = ((uint32_t)hi << 16) | lo;
    if (r)
        page_cache[chip] = -1;
    return r;
}

int ar_write(int chip, uint32_t addr, uint32_t val)
{
    int phy, reg, r;

    if (set_page(chip, addr, &phy, &reg))
        return -1;
    r = mdio_write(chip, phy, reg, (uint16_t)val);
    r |= mdio_write(chip, phy, reg + 1, (uint16_t)(val >> 16));
    if (r)
        page_cache[chip] = -1;
    return r;
}

uint32_t ar_rd(int chip, uint32_t addr)
{
    uint32_t v;
    ar_read(chip, addr, &v);
    return v;
}

void ar_rmw(int chip, uint32_t addr, uint32_t clear, uint32_t set)
{
    uint32_t v;
    if (ar_read(chip, addr, &v) == 0)
        ar_write(chip, addr, (v & ~clear) | set);
}

int ar_wait(int chip, uint32_t addr, uint32_t mask, uint32_t want)
{
    uint32_t start = micros(), v;

    do {
        if (ar_read(chip, addr, &v) == 0 && (v & mask) == want)
            return 0;
    } while ((uint32_t)(micros() - start) < 20000u);
    return -1;
}
