/* gpio.h for the two I2C pins of the SFP footprint, with a module (24C02-like
 * memories at 0xA0 and 0xA2) on the other end. The bus is followed edge by
 * edge, so a wrong START, STOP or acknowledge in src/sfp.c fails here. */
#include <string.h>
#include "fakesfp.h"
#include "board.h"
#include "gpio.h"

struct gpio_port { int dummy; };
static const struct gpio_port fake_port;
enum { SDA, SCL };

uint8_t fake_a0[256], fake_a2[256];
int fake_present = 1, fake_sda_low, fake_scl_low, fake_hang;
unsigned fake_driven_high, fake_reads;

static int mcu[2] = { 1, 1 };             /* 1 = released */
static int slave = 1;                     /* what the module does with SDA */
static int state, nbit, off, sel;         /* state: 0 idle, 1 address, 2 offset, 3 read, 4 ignored write */
static unsigned shift;

static int lv_sda(void) { return mcu[SDA] && slave && !fake_sda_low && !fake_hang; }
static int lv_scl(void) { return mcu[SCL] && !fake_scl_low; }

static uint8_t mem(void) { return sel == 0xA2 ? fake_a2[off & 255] : fake_a0[off & 255]; }

static void clock_up(void)
{
    if (state && nbit < 8)
        shift = shift << 1 | lv_sda();
    else if (state == 3 && nbit == 8 && lv_sda())
        state = 0;                        /* the master has read enough */
}

static void clock_down(void)
{
    if (fake_hang)
        fake_hang--;
    slave = 1;
    if (!state)
        return;
    if (++nbit == 9) {                    /* byte and acknowledge done */
        nbit = 0;
        shift = 0;
        if (state == 1)
            state = sel & 1 ? 3 : 2;
        else if (state == 2)
            state = 4;
        else if (state == 3)
            off++;
        sel &= ~1;
    }
    if (nbit == 8 && state != 3) {
        if (state == 1) {
            sel = shift & 0xFF;
            if (!fake_present || ((sel & 0xFE) != 0xA0 && ((sel & 0xFE) != 0xA2 || !(fake_a0[92] & 0x40)))) {
                state = 0;
                return;
            }
        } else if (state == 2) {
            off = shift & 0xFF;
        }
        slave = 0;                        /* acknowledge */
    }
    if (state == 3 && nbit < 8) {
        slave = mem() >> (7 - nbit) & 1;
        fake_reads += !nbit;
    }
}

static void drive(int pin, int v)
{
    int sda0 = lv_sda(), scl0 = lv_scl();

    mcu[pin] = v;
    if (scl0 && lv_scl() && sda0 != lv_sda()) {       /* START / STOP */
        state = !lv_sda();
        nbit = state ? -1 : 0;                        /* the clock falls once before bit 7 */
        shift = 0;
    } else if (!scl0 && lv_scl()) {
        clock_up();
    } else if (scl0 && !lv_scl()) {
        clock_down();
    }
}

int gpio_parse(const char *s, struct gpio_pin *p)
{
    p->port = &fake_port;
    p->bit = !strcmp(s, PIN_SFP_SDA) ? SDA : SCL;
    return 0;
}
void gpio_pullup(const struct gpio_pin *p) { }
void gpio_input(const struct gpio_pin *p) { drive(p->bit, 1); }
void gpio_output(const struct gpio_pin *p, int v) { fake_driven_high += v; drive(p->bit, 0); }
int gpio_read(const struct gpio_pin *p) { return p->bit == SDA ? lv_sda() : lv_scl(); }

static void put16(int a, int v) { fake_a2[a] = v >> 8; fake_a2[a + 1] = v; }

void fake_module(int copper)
{
    static const int lim[20] = {
        90 * 256, -45 * 256, 85 * 256, -40 * 256,     /* temperature */
        36000, 30000, 35000, 31000,                   /* supply */
        35000, 1000, 30000, 1500,                     /* laser current */
        7943, 1000, 6310, 1259,                       /* TX power */
        6310, 40, 5012, 63 };                         /* RX power */
    int i;

    memset(fake_a0, 0, sizeof(fake_a0));
    memset(fake_a2, 0xFF, sizeof(fake_a2));
    fake_a0[0] = 3;
    fake_a0[2] = copper ? 0x22 : 0x07;
    fake_a0[12] = 13;
    fake_a0[14] = copper ? 0 : 20;
    memcpy(fake_a0 + 20, copper ? "COPPER INC      " : "TEST OPTICS     ", 16);
    memcpy(fake_a0 + 40, copper ? "SFP-T           " : "SFP-BX-1310     ", 16);
    fake_a0[60] = copper ? 0 : 1310 >> 8;
    fake_a0[61] = copper ? 0 : 1310 & 255;
    memcpy(fake_a0 + 68, "SN12345678      240517  ", 24);
    if (copper)
        return;
    fake_a0[92] = 0x68;
    for (i = 0; i < 20; i++)
        put16(2 * i, lim[i]);
    put16(96, 41 * 256 + 128);
    put16(98, 32870);
    put16(100, 9100);
    put16(102, 2570);
    put16(104, 912);
}
