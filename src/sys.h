#ifndef SYS_H
#define SYS_H

#include <stdint.h>

#ifdef FW_TEST_NOCONFIRM
#define FW_VERSION_STR "0.13.3-noconf"
#else
#define FW_VERSION_STR "0.13.3"
#endif
#define FW_VERSION     0x00000D03u

/* Status block at a fixed SRAM address (STATUS_ADDR in the board header),
 * readable over BDM:
 *     F29: python host/cfv2bdm.py read 0x2000FF00 0x40
 *     F28: python host/cfv1bdm.py read 0x805F00 0x40                         */
#define STATUS_MAGIC 0x4B4F4A54u          /* "KOJT" */

struct status_block {
    uint32_t magic;           /* 0x00 STATUS_MAGIC once main() runs       */
    uint32_t version;         /* 0x04 firmware version                    */
    uint32_t heartbeat;       /* 0x08 main loop counter                   */
    uint32_t sysclk_hz;       /* 0x0C system clock                        */
    uint8_t  rsr;             /* 0x10 reset status register at boot (F28: SRS) */
    uint8_t  pll_xtal;        /* 0x11 1 = PLL on the crystal, 0 = fallback */
    uint16_t cir;             /* 0x12 chip id                             */
    uint32_t sw_id[2];        /* 0x14 AR8328 reg 0 per chip               */
    uint8_t  ip[4];           /* 0x1C current IP address                  */
    uint32_t uptime_s;        /* 0x20 low 32 bits of uptime_s()           */
    uint32_t rx_frames;       /* 0x24 FEC frames received                 */
    uint32_t tx_frames;       /* 0x28 FEC frames sent                     */
    uint32_t exc_vector;      /* 0x2C last exception vector (0 = none)    */
    uint32_t exc_pc;          /* 0x30 last exception PC                   */
    uint32_t dtim_cal;        /* 0x34 timer input clock in Hz             */
    uint32_t board_id;        /* 0x38 BOARD_ID ("F29" / "F28")            */
};

extern struct status_block __status_block;
#define STATUS (&__status_block)

extern uint32_t sys_hz;      /* CPU clock */
extern uint32_t bus_hz;      /* peripheral bus clock */

void sys_init(void);
uint32_t micros(void);
uint32_t millis(void);       /* wraps after 49.7 days: compare differences only */
uint64_t uptime_s(void);     /* never wraps */
void udelay(uint32_t us);
void mdelay(uint32_t ms);
void wdog_start(void);
void wdog_kick(void);
int  wdog_running(void);
void sys_reset(void) __attribute__((noreturn));

#endif
