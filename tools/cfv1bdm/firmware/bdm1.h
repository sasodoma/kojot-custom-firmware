#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "pico/types.h"

// ---- Default pin map (Raspberry Pi Pico GPIO numbers, changeable at run time) ----
// GP5/GP6 are the BKPT/RSTI positions of the F29 (V2) probe harness, so if the
// F28 routes BKGD to the old BKPT finger and RESET to the old RSTI finger the
// same wiring works unchanged.
#define DEFAULT_PIN_BKGD   5
#define DEFAULT_PIN_RESET  6
#define PIN_LED            25

// ---- Status codes (shared with host tool) ----
enum {
    ST_OK            = 0,
    ST_NO_SYNC       = 1,   // no SYNC answer: no target, wrong pin, BKGD disabled
    ST_NO_ACK        = 2,   // target did not ACK a command
    ST_NOT_SYNCED    = 3,   // BDC speed unknown, run SYNC first
    ST_RESET_STUCK   = 4,   // RESET line stayed low
    ST_BAD_PARAMS    = 5,
    ST_UNKNOWN_CMD   = 6,
    ST_REFUSED       = 7,   // command would mass-erase the flash, needs explicit flag
};

// ---- ColdFire V1 BDM commands (from the CF1 debug chapter / USBDM) ----
#define V1_NOP          0x00
#define V1_SYNC_PC      0x01
#define V1_ACK_ENABLE   0x02
#define V1_ACK_DISABLE  0x03
#define V1_BACKGROUND   0x04
#define V1_GO           0x08
#define V1_WRITE_MEM    0x10
#define V1_FILL_MEM     0x12
#define V1_READ_MEM     0x30
#define V1_DUMP_MEM     0x32
#define V1_WRITE_XCSR   0x0D
#define V1_WRITE_CSR2   0x0E
#define V1_WRITE_CSR3   0x0F
#define V1_READ_XCSR    0x2D
#define V1_READ_CSR2    0x2E
#define V1_READ_CSR3    0x2F
#define V1_WRITE_RN     0x40
#define V1_READ_RN      0x60
#define V1_WRITE_DREG   0x80
#define V1_READ_DREG    0xA0
#define V1_WRITE_CREG   0xC0
#define V1_READ_CREG    0xE0
#define V1_SZ_B         0x00
#define V1_SZ_W         0x04
#define V1_SZ_L         0x08

#define XCSR_ERASE_BIT  0x02   // when written: start mass erase (!)

#define CSR2_BDFR       0x01
#define CSR2_BFHBR      0x02
#define CSR2_COPHR      0x20
#define CSR2_IOPHR      0x10
#define CSR2_IADHR      0x08

// Command flags for v1_cmd()
#define CMDF_ACK_AFTER_TX  0x01   // wait for ACK (or fixed delay) after the tx bytes
#define CMDF_HOLD_LOW      0x02   // drive BKGD low after the tx bytes (reset into halt)
#define CMDF_ALLOW_ERASE   0x80   // allow XCSR writes with the ERASE bit

void     v1_init(void);
int      v1_set_pins(uint bkgd, uint reset);
uint     v1_pin_bkgd(void);
uint     v1_pin_reset(void);
uint32_t v1_pin_state(void);              // bit0 BKGD level, bit1 RESET level
void     v1_drive_bkgd(int mode);         // 0 release, 1 drive low
void     v1_drive_reset(bool assert);

int      v1_sync(uint32_t low_us, uint32_t *ticks);  // measure BDC clock
uint32_t v1_get_bdc_hz(void);
void     v1_set_bdc_hz(uint32_t hz);       // manual override
void     v1_set_ack(bool on, uint32_t timeout_us);
bool     v1_ack_on(void);

int      v1_cmd(uint8_t flags, const uint8_t *tx, int ntx, uint8_t *rx, int nrx);
int      v1_read_mem(int size, uint32_t addr, uint32_t count, uint8_t *dst);
int      v1_write_mem(int size, uint32_t addr, uint32_t count, const uint8_t *src);

// mode: 0 = reset and run, 1 = reset into halt (RESET pin with BKGD low),
//       2 = BDM soft reset (CSR2.BDFR) into halt, 3 = BDM soft reset and run
int      v1_reset(int mode, uint32_t hold_ms);
// Hold BKGD low for ms (power-on-reset into halt, user power-cycles the board)
int      v1_hold_bkgd(uint32_t ms);
