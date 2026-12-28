/*
 * SFP module information (SFF-8472), read by bit-banged I2C on the pins the
 * board routes to the SFP footprint (pin 4 = SDA, pin 5 = SCL). The values
 * are passed on raw; the web page does the arithmetic.
 *
 * All bytes are read round and round, 8 at a time (about 1.5 ms), so a full
 * round takes 2 s and a swapped module shows up without special handling.
 */
#include "sfp.h"
#include "board.h"
#include "gpio.h"
#include "sys.h"

#ifndef RAM_BUILD   /* every byte counts there */

#define CHUNK       8
#define STEP_MS     75u
#define ABSENT_MS   1000u
#define TRIES       3
#define DDM_BITS    0x44u    /* id[92]: monitoring implemented, address change needed */
#define DDM_OK      0x40u

struct sfp_info sfp;
static struct gpio_pin sda, scl;

/* open drain: a line is either driven low or left to the pull-up */
static void sda_set(int v)
{
    if (v)
        gpio_input(&sda);
    else
        gpio_output(&sda, 0);
    udelay(3);
}

/* returns 0 once the line is high; a module may hold it low for a moment */
static int scl_up(void)
{
    int n;

    gpio_input(&scl);
    for (n = 0; n < 50; n++) {
        udelay(4);
        if (gpio_read(&scl))
            return 0;
    }
    return -1;
}

static void scl_down(void)
{
    gpio_output(&scl, 0);
    udelay(3);
}

/* one clock with SDA at v; returns the level on the bus, 0x100 = clock stuck */
static unsigned bit(int v)
{
    unsigned r;

    sda_set(v);
    r = scl_up() ? 0x100u : (unsigned)gpio_read(&sda);
    scl_down();
    return r;
}

static int start(void)
{
    sda_set(1);
    if (scl_up() || !gpio_read(&sda))
        return -1;
    sda_set(0);
    scl_down();
    return 0;
}

static void stop(void)
{
    sda_set(0);
    scl_up();
    sda_set(1);
}

static int put(unsigned v)                 /* 0 = acknowledged */
{
    int i;

    for (i = 7; i >= 0; i--)
        if (bit((v >> i) & 1u) & 0x100u)
            return -1;
    return bit(1) ? -1 : 0;
}

static int read_chunk(unsigned addr, unsigned off, uint8_t *d)
{
    unsigned v, b;
    int i, k, r = -1;

    /* a read cut short by a reset can leave the module holding SDA low:
     * clock it out */
    sda_set(1);
    if (scl_up())
        return -1;
    for (i = 0; i < 9 && !gpio_read(&sda); i++) {
        scl_down();
        scl_up();
    }
    if (start())
        return -1;
    if (put(addr) || put(off) || (sda_set(1), start()) || put(addr | 1u))
        goto out;
    for (i = 0; i < CHUNK; i++) {
        for (v = 0, k = 0; k < 8; k++) {
            b = bit(1);
            if (b & 0x100u)
                goto out;
            v = v << 1 | b;
        }
        bit(i == CHUNK - 1);
        d[i] = (uint8_t)v;
    }
    r = 0;
out:
    stop();
    return r;
}

void sfp_init(void)
{
    gpio_parse(PIN_SFP_SDA, &sda);
    gpio_parse(PIN_SFP_SCL, &scl);
    gpio_pullup(&sda);
    gpio_pullup(&scl);
    gpio_input(&sda);
    gpio_input(&scl);
}

int sfp_lines(void)
{
    return gpio_read(&sda) | gpio_read(&scl) << 1;
}

void sfp_poll(uint32_t now)
{
    static uint32_t t_last;
    static uint8_t pos, fails;
    int in_dd = pos >= SFP_ID_LEN;

    if (now - t_last < (sfp.present || pos ? STEP_MS : ABSENT_MS))
        return;
    t_last = now;

    if (in_dd ? read_chunk(0xA2, pos - SFP_ID_LEN, sfp.dd + pos - SFP_ID_LEN)
              : read_chunk(0xA0, pos, sfp.id + pos)) {
        if (++fails < TRIES)
            return;
        fails = pos = 0;
        sfp.has_dd = 0;
        if (!in_dd)
            sfp.present = 0;
        return;
    }
    fails = 0;
    pos += CHUNK;
    if (pos == SFP_ID_LEN) {
        sfp.present = sfp.id[0] != 0 && sfp.id[0] != 0xFF;
        if (!sfp.present || (sfp.id[92] & DDM_BITS) != DDM_OK) {
            sfp.has_dd = 0;
            pos = 0;
        }
    } else if (pos == SFP_ID_LEN + SFP_DD_LEN) {
        sfp.has_dd = 1;
        pos = 0;
    }
}

#endif
