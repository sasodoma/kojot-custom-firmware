/* GPIO port table, pin name parsing and a register dump. */
#include "chip.h"
#include "gpio.h"
#include "uart.h"

struct gpio_port {
    const char *name;
    uint8_t  off;        /* offset of PORTx from 0x40100000 */
    uint32_t par;        /* PAR register address */
    uint8_t  par_bytes;  /* 1 or 2 */
    uint8_t  par_bits;   /* bits per pin in PAR: 1 or 2 */
    uint8_t  exists;     /* pins present on the 144-pin package */
};

/*
 * name, offset of PORTx/DDRx/SETx/CLRx from 0x40100000, PAR address,
 * PAR width in bytes, PAR bits per pin, mask of pins that exist on
 * the 144-pin package.
 */
static const struct gpio_port gpio_ports[] = {
    { "TE", 0x00, 0x40100060, 1, 1, 0xFF },   /* FlexBus A0-A7          */
    { "TF", 0x01, 0x40100061, 1, 1, 0xFF },   /* FlexBus A8-A15         */
    { "TG", 0x02, 0x40100062, 1, 1, 0xFF },   /* FlexBus A16-19, CS, .. */
    { "TH", 0x03, 0x40100090, 2, 2, 0xFF },   /* FlexBus D0-D7          */
    { "TI", 0x04, 0x40100064, 1, 1, 0xFF },   /* FEC RX side            */
    { "TJ", 0x06, 0x40100066, 1, 1, 0xFF },   /* FEC TX side            */
    { "NQ", 0x08, 0x40100068, 2, 2, 0xAA },   /* IRQ1/3/5/7 (MDC/MDIO)  */
    { "AN", 0x0A, 0x4010006A, 1, 1, 0xFF },   /* ADC inputs             */
    { "AS", 0x0B, 0x4010006B, 1, 2, 0x03 },   /* I2C0                   */
    { "QS", 0x0C, 0x4010006C, 2, 2, 0x6F },   /* QSPI                   */
    { "TA", 0x0E, 0x4010006E, 1, 2, 0x0F },   /* GPT                    */
    { "TC", 0x0F, 0x4010006F, 1, 2, 0x0F },   /* DMA timers             */
    { "UA", 0x11, 0x40100071, 1, 2, 0x0F },   /* UART0                  */
    { "UB", 0x12, 0x40100072, 1, 2, 0x0F },   /* UART1                  */
    { "UC", 0x13, 0x40100073, 1, 2, 0x0F },   /* UART2                  */
    { "DD", 0x14, 0x40100074, 1, 1, 0xFF },   /* PST/DDATA debug        */
};
static const int gpio_nports = sizeof(gpio_ports) / sizeof(gpio_ports[0]);

static char up(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

int gpio_parse(const char *s, struct gpio_pin *p)
{
    int i;

    if (!s || !s[0] || !s[1] || !s[2] || s[3])
        return -1;
    for (i = 0; i < gpio_nports; i++) {
        const struct gpio_port *pt = &gpio_ports[i];
        if (up(s[0]) == pt->name[0] && up(s[1]) == pt->name[1]
            && s[2] >= '0' && s[2] <= '7') {
            int bit = s[2] - '0';
            if (!(pt->exists & (1u << bit)))
                return -1;
            p->port = pt;
            p->bit = bit;
            return 0;
        }
    }
    return -1;
}

static uint16_t par_read(const struct gpio_port *pt)
{
    return pt->par_bytes == 2 ? REG16(pt->par) : REG8(pt->par);
}

static void par_write(const struct gpio_port *pt, uint16_t v)
{
    if (pt->par_bytes == 2)
        REG16(pt->par) = v;
    else
        REG8(pt->par) = (uint8_t)v;
}

/* Put the pin into GPIO mode (PAR field = 0). */
void gpio_make_gpio(const struct gpio_pin *p)
{
    const struct gpio_port *pt = p->port;
    uint16_t mask = (uint16_t)(((1u << pt->par_bits) - 1u) << (p->bit * pt->par_bits));
    par_write(pt, par_read(pt) & ~mask);
}

void gpio_output(const struct gpio_pin *p, int level)
{
    gpio_write(p, level);
    GPIO_DDR(p->port->off) |= (uint8_t)(1u << p->bit);
    gpio_make_gpio(p);
}

void gpio_input(const struct gpio_pin *p)
{
    GPIO_DDR(p->port->off) &= (uint8_t)~(1u << p->bit);
    gpio_make_gpio(p);
}

void gpio_write(const struct gpio_pin *p, int level)
{
    if (level)
        GPIO_SET(p->port->off) = (uint8_t)(1u << p->bit);
    else
        GPIO_CLR(p->port->off) = (uint8_t)~(1u << p->bit);
}

/* The I2C pins have theirs on all the time (MCF52259 data sheet, pin table) */
void gpio_pullup(const struct gpio_pin *p)
{
    (void)p;
}

int gpio_read(const struct gpio_pin *p)
{
    return (GPIO_SET(p->port->off) >> p->bit) & 1;   /* SET reads pin state */
}

void gpio_dump(void)
{
    int i;

    printf("port  PAR    DDR  OUT  PIN   (PAR: 0 = GPIO)\n");
    for (i = 0; i < gpio_nports; i++) {
        const struct gpio_port *pt = &gpio_ports[i];
        printf("%s    %04x   %02x   %02x   %02x\n", pt->name,
               (uint32_t)par_read(pt),
               (uint32_t)GPIO_DDR(pt->off),
               (uint32_t)GPIO_PORT(pt->off),
               (uint32_t)(GPIO_SET(pt->off) & pt->exists));
    }
}
