/*
 * GPIO by pin name. Each chip layer (src/chip/<chip>/gpio.c) owns its port
 * table and pin names: "TA0", "UC3" on the MCF52258, "PB2", "PC1" on the
 * MCF51CN128.
 */
#ifndef GPIO_H
#define GPIO_H

#include <stdint.h>

struct gpio_port;            /* defined by the chip layer */

struct gpio_pin {
    const struct gpio_port *port;
    int bit;
};

int  gpio_parse(const char *s, struct gpio_pin *p);   /* 0 = ok */
void gpio_make_gpio(const struct gpio_pin *p);
void gpio_output(const struct gpio_pin *p, int level);
void gpio_input(const struct gpio_pin *p);
void gpio_write(const struct gpio_pin *p, int level);
void gpio_pullup(const struct gpio_pin *p);    /* weak pull-up while the pin is an input */
int  gpio_read(const struct gpio_pin *p);
void gpio_dump(void);
/* Sample a pin n times as a plain input (mux restored afterwards); returns
 * how many samples read high. MCF51CN only. */
unsigned gpio_probe(const struct gpio_pin *p, unsigned n);

#endif
