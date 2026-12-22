// EzPort (SPI flash-programming port of the MCF5225x) access.
// The MCU enters EzPort mode when EZPCS (= RCON pin) is low as reset is released.
#include "ezport.h"
#include "bdm.h"
#include "pico/stdlib.h"
#include "hardware/spi.h"

static bool ez_active = false;
static uint32_t ez_hz = 1000000;

static void ez_pins_on(void) {
    spi_init(spi0, ez_hz);
    spi_set_format(spi0, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(PIN_EZ_Q, GPIO_FUNC_SPI);
    gpio_set_function(PIN_EZ_CK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_EZ_D, GPIO_FUNC_SPI);
    gpio_init(PIN_EZ_CS);
    gpio_put(PIN_EZ_CS, 1);
    gpio_set_dir(PIN_EZ_CS, GPIO_OUT);
}

static void ez_pins_off(void) {
    spi_deinit(spi0);
    const uint pins[] = { PIN_EZ_Q, PIN_EZ_CK, PIN_EZ_D, PIN_EZ_CS };
    for (unsigned i = 0; i < 4; i++) {
        gpio_init(pins[i]);
        gpio_set_dir(pins[i], GPIO_IN);   // high-Z, let the board drive these
        gpio_disable_pulls(pins[i]);
    }
}

void ezport_init(void) { ez_pins_off(); }

uint32_t ezport_enter(uint32_t hz) {
    if (hz) ez_hz = hz;
    ez_pins_on();
    ez_hz = spi_set_baudrate(spi0, ez_hz);
    bdm_rsti(true);
    gpio_put(PIN_EZ_CS, 0);       // RCON/EZPCS low during reset -> EzPort mode
    sleep_ms(50);
    bdm_rsti(false);
    sleep_ms(20);
    gpio_put(PIN_EZ_CS, 1);
    sleep_ms(1);
    ez_active = true;
    return ez_hz;
}

void ezport_exit(bool reset_target) {
    ez_pins_off();
    ez_active = false;
    if (reset_target) {
        bdm_rsti(true);
        sleep_ms(50);
        bdm_rsti(false);
    }
}

int ezport_xfer(const uint8_t *tx, uint32_t ntx, uint8_t *rx, uint32_t nrx) {
    if (!ez_active) return ST_BAD_PARAMS;
    gpio_put(PIN_EZ_CS, 0);
    sleep_us(1);
    spi_write_blocking(spi0, tx, ntx);
    if (nrx) spi_read_blocking(spi0, 0x00, rx, nrx);
    sleep_us(1);
    gpio_put(PIN_EZ_CS, 1);
    sleep_us(2);
    return ST_OK;
}
