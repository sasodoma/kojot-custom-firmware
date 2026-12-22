/*
 * FEC driver (MCF5225x and MCF51CN), polled. MII to AR8328 chip 0 port 0
 * (PHY mode, 100/full). Descriptors and buffers live in internal SRAM
 * (on the MCF52258 the FEC reaches it through the RAMBAR back door,
 * enabled in sys_init).
 */
#include "fecregs.h"
#include "board.h"
#include "sys.h"
#include "fmt.h"
#include "mdio.h"
#include "fec.h"

#define NRX BOARD_FEC_NRX
#define NTX BOARD_FEC_NTX

struct bd {
    volatile uint16_t status;
    volatile uint16_t len;
    uint8_t *volatile buf;
};

#define BD_E_R   0x8000u          /* RX empty / TX ready */
#define BD_W     0x2000u          /* wrap */
#define BD_L     0x0800u          /* last in frame */
#define BD_TC    0x0400u          /* TX: append CRC */
#define BD_RX_ERR 0x0037u         /* LG NO CR OV TR */

static struct bd rx_bd[NRX] __attribute__((aligned(16)));
static struct bd tx_bd[NTX] __attribute__((aligned(16)));
static uint8_t rx_buf[NRX][FEC_BUF_SIZE] __attribute__((aligned(16)));
static uint8_t tx_buf[NTX][FEC_BUF_SIZE] __attribute__((aligned(16)));
static uint8_t rx_i, tx_i;
static uint8_t mac_addr[6];
static uint32_t last_tx_ok;

struct fec_counters fec_cnt;

static void fec_hw_init_mode(int loop)
{
    int i;

    chip_fec_pins();

    FEC_ECR = FEC_ECR_RESET;
    for (i = 0; i < 1000 && (FEC_ECR & FEC_ECR_RESET); i++)
        udelay(1);
    mdio_reinit_speed();                    /* reset cleared MSCR */

    FEC_EIMR = 0;
    FEC_EIR = 0xFFFFFFFFu;
    FEC_PALR = ((uint32_t)mac_addr[0] << 24) | ((uint32_t)mac_addr[1] << 16)
             | ((uint32_t)mac_addr[2] << 8) | mac_addr[3];
    FEC_PAUR = ((uint32_t)mac_addr[4] << 24) | ((uint32_t)mac_addr[5] << 16) | 0x8808u;
    FEC_IAUR = 0;
    FEC_IALR = 0;
    FEC_GAUR = 0;
    FEC_GALR = 0;
    FEC_OPD = 0x00010020;
    FEC_TFWR = 2;                           /* start TX after 128 bytes */
    FEC_EMRBR = FEC_BUF_SIZE;

    for (i = 0; i < NRX; i++) {
        rx_bd[i].buf = rx_buf[i];
        rx_bd[i].len = 0;
        rx_bd[i].status = (uint16_t)(BD_E_R | (i == NRX - 1 ? BD_W : 0));
    }
    for (i = 0; i < NTX; i++) {
        tx_bd[i].buf = tx_buf[i];
        tx_bd[i].len = 0;
        tx_bd[i].status = (uint16_t)(i == NTX - 1 ? BD_W : 0);
    }
    rx_i = tx_i = 0;
    FEC_ERDSR = (uint32_t)rx_bd;
    FEC_ETSDR = (uint32_t)tx_bd;

    FEC_RCR = FEC_RCR_MAX_FL(1522) | FEC_RCR_MII_MODE
            | (loop ? FEC_RCR_LOOP : 0);          /* LOOP needs DRT = 0 */
    FEC_TCR = loop ? 0 : FEC_TCR_FDEN;
    FEC_ECR = FEC_ECR_ETHER_EN;
    FEC_RDAR = 0x01000000u;
    last_tx_ok = millis();
}

static void fec_hw_init(void)
{
    fec_hw_init_mode(0);
}

/* Debug: send one broadcast through the FEC's internal loopback (the bus
 * clock stands in for the MII clocks), then go back to normal mode.
 * Returns the received BD status, or -1 if nothing came back. */
int fec_loop_test(uint16_t *len)
{
    uint32_t start;
    int r = -1;

    fec_hw_init_mode(1);
    memset(tx_buf[0], 0xFF, 6);
    memcpy(tx_buf[0] + 6, mac_addr, 6);
    tx_buf[0][12] = 0x88;
    tx_buf[0][13] = 0xB5;                   /* local experimental ethertype */
    memset(tx_buf[0] + 14, 0x5A, 50);
    tx_bd[0].len = 64;
    tx_bd[0].status = (uint16_t)(BD_E_R | BD_L | BD_TC | (NTX == 1 ? BD_W : 0));
    FEC_TDAR = 0x01000000u;
    start = millis();
    while (millis() - start < 50u) {
        if (!(rx_bd[0].status & BD_E_R)) {
            r = rx_bd[0].status;
            *len = rx_bd[0].len;
            break;
        }
    }
    *len = r < 0 ? (uint16_t)tx_bd[0].status : *len;
    fec_hw_init_mode(0);
    return r;
}

void fec_init(const uint8_t *mac)
{
    memcpy(mac_addr, mac, 6);
    fec_hw_init();
}

uint8_t *fec_rx_get(uint16_t *len)
{
    for (;;) {
        struct bd *d = &rx_bd[rx_i];
        uint16_t st = d->status;

        if (st & BD_E_R)
            return 0;
        if ((st & (BD_L | BD_RX_ERR)) == BD_L && d->len >= 18) {
            *len = (uint16_t)(d->len - 4);  /* strip CRC */
            fec_cnt.rx++;
            return d->buf;
        }
        fec_cnt.rx_err++;
        fec_rx_done();
    }
}

void fec_rx_done(void)
{
    struct bd *d = &rx_bd[rx_i];

    d->status = (uint16_t)(BD_E_R | (rx_i == NRX - 1 ? BD_W : 0));
    rx_i = (uint8_t)((rx_i + 1) % NRX);
    FEC_RDAR = 0x01000000u;
}

uint8_t *fec_tx_buf(void)
{
    struct bd *d = &tx_bd[tx_i];

    if (d->status & BD_E_R) {
        fec_cnt.tx_busy++;
        return 0;
    }
    last_tx_ok = millis();
    return tx_buf[tx_i];
}

void fec_tx_send(uint16_t len)
{
    struct bd *d = &tx_bd[tx_i];

    if (len < 60) {
        memset(tx_buf[tx_i] + len, 0, 60u - len);
        len = 60;
    }
    d->len = len;
    d->status = (uint16_t)(BD_E_R | BD_L | BD_TC | (tx_i == NTX - 1 ? BD_W : 0));
    FEC_TDAR = 0x01000000u;
    tx_i = (uint8_t)((tx_i + 1) % NTX);
    fec_cnt.tx++;
}

/* If the TX ring has been stuck for a second, or the FEC reported a bus
 * error, reset and restart it rather than hang (or keep resending). */
void fec_check(void)
{
    uint32_t eir = FEC_EIR;
    int stuck = (tx_bd[tx_i].status & BD_E_R) && (millis() - last_tx_ok > 1000u);

    if (eir & (FEC_EIR_EBERR | FEC_EIR_BABT | FEC_EIR_UN | FEC_EIR_LC | FEC_EIR_RL))
        FEC_EIR = eir & (FEC_EIR_EBERR | FEC_EIR_BABT | FEC_EIR_UN | FEC_EIR_LC | FEC_EIR_RL);
    if (stuck || (eir & FEC_EIR_EBERR) || !(FEC_ECR & FEC_ECR_ETHER_EN)) {
        fec_cnt.resets++;
        fec_hw_init();
    }
    /* RX ring may have stopped if it ran full: poke it */
    FEC_RDAR = 0x01000000u;
}
