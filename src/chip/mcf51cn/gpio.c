/* GPIO by pin name ("PA0".."PE5") on the 48-pin MCF51CN128. */
#include "chip.h"
#include "gpio.h"
#include "uart.h"

struct gpio_port {
    char    letter;
    uint8_t n;           /* 0 = A ... 4 = E */
    uint8_t usable;      /* pins on the 48-pin QFN that may be GPIO */
};

/* PTC3 = RESET and PTD6 = BKGD are left alone (the debug probe needs
 * them), PTD4/PTD5 carry the 25 MHz crystal, PTE6/7 are not bonded out. */
static const struct gpio_port gpio_ports[] = {
    { 'A', 0, 0xFF },
    { 'B', 1, 0xFF },
    { 'C', 2, 0xF7 },
    { 'D', 3, 0x8F },
    { 'E', 4, 0x3F },
};
#define NPORTS (int)(sizeof(gpio_ports) / sizeof(gpio_ports[0]))

static char up(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

int gpio_parse(const char *s, struct gpio_pin *p)
{
    int i;

    if (!s || up(s[0]) != 'P' || !s[1] || !s[2] || s[3])
        return -1;
    for (i = 0; i < NPORTS; i++) {
        const struct gpio_port *pt = &gpio_ports[i];
        if (up(s[1]) == pt->letter && s[2] >= '0' && s[2] <= '7') {
            int bit = s[2] - '0';
            if (!(pt->usable & (1u << bit)))
                return -1;
            p->port = pt;
            p->bit = bit;
            return 0;
        }
    }
    return -1;
}

/* Put the pin into GPIO mode (mux field = 00). */
void gpio_make_gpio(const struct gpio_pin *p)
{
    int n = p->port->n, b = p->bit;
    uint8_t mask = (uint8_t)(3u << ((b & 3) * 2));

    if (b >= 4)
        MC_PF1(n) = (uint8_t)(MC_PF1(n) & ~mask);
    else
        MC_PF2(n) = (uint8_t)(MC_PF2(n) & ~mask);
}

void gpio_output(const struct gpio_pin *p, int level)
{
    gpio_write(p, level);
    PTDD_(p->port->n) |= (uint8_t)(1u << p->bit);
    gpio_make_gpio(p);
}

void gpio_input(const struct gpio_pin *p)
{
    PTDD_(p->port->n) &= (uint8_t)~(1u << p->bit);
    gpio_make_gpio(p);
}

void gpio_write(const struct gpio_pin *p, int level)
{
    if (level)
        PTD_(p->port->n) |= (uint8_t)(1u << p->bit);
    else
        PTD_(p->port->n) &= (uint8_t)~(1u << p->bit);
}

void gpio_pullup(const struct gpio_pin *p)
{
    PTPE_(p->port->n) |= (uint8_t)(1u << p->bit);
}

int gpio_read(const struct gpio_pin *p)
{
    return (PTD_(p->port->n) >> p->bit) & 1;
}

void gpio_dump(void)
{
    int i;

    printf("port  PF1  PF2  DDR  DATA  (PF: 00 per pin = GPIO)\n");
    for (i = 0; i < NPORTS; i++) {
        int n = gpio_ports[i].n;
        printf("P%c    %02x   %02x   %02x   %02x\n", gpio_ports[i].letter,
               (uint32_t)MC_PF1(n), (uint32_t)MC_PF2(n),
               (uint32_t)PTDD_(n), (uint32_t)PTD_(n));
    }
}

unsigned gpio_probe(const struct gpio_pin *p, unsigned n)
{
    int pn = p->port->n, b = p->bit;
    volatile uint8_t *pf = b >= 4 ? &MC_PF1(pn) : &MC_PF2(pn);
    uint8_t pf_old = *pf, dd_old = PTDD_(pn);
    unsigned ones = 0;

    PTDD_(pn) = (uint8_t)(dd_old & ~(1u << b));
    *pf = (uint8_t)(pf_old & ~(3u << ((b & 3) * 2)));
    while (n--)
        ones += (PTD_(pn) >> b) & 1u;
    *pf = pf_old;
    PTDD_(pn) = dd_old;
    return ones;
}
