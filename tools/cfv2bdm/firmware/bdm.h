#pragma once
#include <stdint.h>
#include <stdbool.h>

// ---- Pin map (Raspberry Pi Pico GPIO numbers) ----
#define PIN_DSCLK    2   // -> MCU DSCLK (pin 39 on 144-LQFP)
#define PIN_DSI      3   // -> MCU DSI   (pin 40)
#define PIN_DSO      4   // <- MCU DSO   (pin 41)
#define PIN_BKPT     5   // -> MCU BKPT  (pin 38), open-drain emulation
#define PIN_RSTI     6   // -> MCU RSTI  (pin 141), open-drain emulation
#define PIN_ALLPST   7   // <- MCU ALLPST (pin 42), high = halted (optional)
#define PIN_RSTO     8   // <- MCU RSTO  (pin 142) (optional)
#define PIN_PSTCLK   9   // <- MCU PSTCLK/CLKOUT (pin 43) for clock measuring (optional)

#define PIN_EZ_Q     16  // <- EZPQ  (QSPI_DIN, pin 25)   SPI0 RX
#define PIN_EZ_CS    17  // -> EZPCS (RCON, pin 10)       GPIO
#define PIN_EZ_CK    18  // -> EZPCK (QSPI_CLK, pin 26)   SPI0 SCK
#define PIN_EZ_D     19  // -> EZPD  (QSPI_DOUT, pin 24)  SPI0 TX

#define PIN_LED      25

// ---- Status codes (shared with host tool) ----
enum {
    ST_OK            = 0,
    ST_NO_CONNECTION = 1,   // unexpected response / no target
    ST_BUS_ERROR     = 2,   // target reported bus error
    ST_ILLEGAL       = 3,   // target reported illegal command
    ST_NOT_READY     = 4,   // timed out waiting (target running?)
    ST_BAD_PARAMS    = 5,
    ST_UNKNOWN_CMD   = 6,
    ST_FLASH_ERROR   = 7,   // CFM reported ACCERR/PVIOL
    ST_FLASH_TIMEOUT = 8,
};

// ---- ColdFire BDM command words ----
#define CF_NOP      0x0000
#define CF_GO       0x0C00
#define CF_RDMREG   0x2D80
#define CF_WDMREG   0x2C80
#define CF_RCREG    0x2980
#define CF_WCREG    0x2880
#define CF_RAREG    0x2180
#define CF_WAREG    0x2080
#define CF_READ     0x1900   // | size code
#define CF_WRITE    0x1800
#define CF_DUMP     0x1D00
#define CF_FILL     0x1C00
#define CF_SZ_B     0x0000
#define CF_SZ_W     0x0040
#define CF_SZ_L     0x0080

#define CF_RESP_NOT_READY 0x10000u
#define CF_RESP_BUS_ERROR 0x10001u
#define CF_RESP_ILLEGAL   0x1FFFFu

void     bdm_init(void);
uint32_t bdm_set_speed(uint32_t hz);       // returns actual bit rate
uint32_t bdm_get_speed(void);
void     bdm_set_timeout_us(uint32_t us);
uint32_t bdm_xfer(uint16_t word);          // one raw 17-bit packet, returns 17-bit response

int  bdm_cmd(const uint16_t *out, int nout, uint16_t *in, int nin);
int  bdm_read_mem(int size, uint32_t addr, uint32_t count, uint8_t *dst);
int  bdm_write_mem(int size, uint32_t addr, uint32_t count, const uint8_t *src);
int  bdm_resync(void);

void bdm_bkpt(bool assert);
void bdm_rsti(bool assert);
uint32_t bdm_pin_state(void);
int  bdm_halt(void);
int  bdm_reset(bool halt, uint32_t hold_ms);

// CFM program loop: writes longwords to backdoor_base+offset and launches
// PROGRAM commands, polling CFMUSTAT. Returns status; *done = words programmed.
int  cfm_program(uint32_t backdoor_addr, uint32_t ustat_addr, uint32_t cmd_addr,
                 const uint8_t *data, uint32_t nwords, uint32_t *done);

uint32_t measure_clock_hz(uint32_t gate_us);
