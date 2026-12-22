#pragma once
#include <stdint.h>
#include <stdbool.h>

void     ezport_init(void);
uint32_t ezport_enter(uint32_t hz);   // resets target into EzPort mode, returns SPI Hz
void     ezport_exit(bool reset_target);
int      ezport_xfer(const uint8_t *tx, uint32_t ntx, uint8_t *rx, uint32_t nrx);
