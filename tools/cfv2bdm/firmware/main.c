// Pico ColdFire V2 BDM probe - USB CDC command server.
//
// Frame format (host -> probe):  A5 cmd lenLo lenHi payload[len]
// Frame format (probe -> host):  5A status lenLo lenHi payload[len]
// Integers in payloads are little-endian, target memory data is raw bytes
// in target (big-endian) order.
#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"
#include "bdm.h"
#include "ezport.h"

/* ID strings keep the old CFBDM name, so they match pico_cfv2bdm.uf2 and
 * probes flashed before the rename. */
#define FW_VERSION "PICO-CFBDM 1.0"
#define MAX_PAYLOAD 16400

enum {
    CMD_INFO = 0x01, CMD_SET_SPEED = 0x02, CMD_PINS = 0x03, CMD_RESET = 0x04,
    CMD_HALT = 0x05, CMD_RESYNC = 0x06, CMD_SET_TIMEOUT = 0x07,
    CMD_BDM = 0x10, CMD_READ_MEM = 0x11, CMD_WRITE_MEM = 0x12, CMD_RAW = 0x13,
    CMD_EZ_ENTER = 0x20, CMD_EZ_EXIT = 0x21, CMD_EZ_XFER = 0x22,
    CMD_MEASURE_CLK = 0x30,
    CMD_CFM_PROGRAM = 0x40,
};

static uint8_t rxbuf[MAX_PAYLOAD + 4];
static uint32_t rxlen;
static uint8_t txbuf[MAX_PAYLOAD + 4];

static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t get16(const uint8_t *p) { return p[0] | p[1] << 8; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

static void usb_write_all(const uint8_t *p, uint32_t n) {
    while (n) {
        if (!tud_cdc_connected()) return;
        uint32_t avail = tud_cdc_write_available();
        if (avail == 0) { tud_task(); tud_cdc_write_flush(); continue; }
        uint32_t k = n < avail ? n : avail;
        k = tud_cdc_write(p, k);
        p += k; n -= k;
    }
    tud_cdc_write_flush();
}

static void respond(uint8_t status, uint32_t len) {
    txbuf[0] = 0x5A;
    txbuf[1] = status;
    put16(&txbuf[2], (uint16_t)len);
    usb_write_all(txbuf, len + 4);
}

static void handle(uint8_t cmd, const uint8_t *p, uint32_t n) {
    uint8_t *out = txbuf + 4;
    uint32_t olen = 0;
    int st = ST_OK;

    switch (cmd) {
    case CMD_INFO:
        olen = strlen(FW_VERSION) + 1;
        memcpy(out, FW_VERSION, olen);
        put32(out + olen, bdm_get_speed());
        olen += 4;
        break;
    case CMD_SET_SPEED:
        if (n < 4) { st = ST_BAD_PARAMS; break; }
        put32(out, bdm_set_speed(get32(p)));
        olen = 4;
        break;
    case CMD_PINS:
        if (n >= 2) {
            if (p[0] & 1) bdm_bkpt(p[1] & 1);
            if (p[0] & 2) bdm_rsti(p[1] & 2);
            sleep_us(50);
        }
        put32(out, bdm_pin_state());
        olen = 4;
        break;
    case CMD_RESET:
        if (n < 3) { st = ST_BAD_PARAMS; break; }
        st = bdm_reset(p[0], get16(p + 1));
        break;
    case CMD_HALT:
        st = bdm_halt();
        break;
    case CMD_RESYNC:
        st = bdm_resync();
        break;
    case CMD_SET_TIMEOUT:
        if (n < 4) { st = ST_BAD_PARAMS; break; }
        bdm_set_timeout_us(get32(p));
        break;
    case CMD_BDM: {
        if (n < 3 || ((n - 1) & 1)) { st = ST_BAD_PARAMS; break; }
        int nin = p[0], nout = (n - 1) / 2;
        uint16_t w[64], r[64];
        if (nout > 64 || nin > 64) { st = ST_BAD_PARAMS; break; }
        for (int i = 0; i < nout; i++) w[i] = get16(p + 1 + 2 * i);
        st = bdm_cmd(w, nout, r, nin);
        if (st == ST_OK) {
            for (int i = 0; i < nin; i++) put16(out + 2 * i, r[i]);
            olen = 2 * nin;
        }
        break;
    }
    case CMD_READ_MEM: {
        if (n < 9) { st = ST_BAD_PARAMS; break; }
        int size = p[0];
        uint32_t addr = get32(p + 1), count = get32(p + 5);
        if (count * size > MAX_PAYLOAD - 16) { st = ST_BAD_PARAMS; break; }
        st = bdm_read_mem(size, addr, count, out);
        if (st == ST_OK) olen = count * size;
        break;
    }
    case CMD_WRITE_MEM: {
        if (n < 5) { st = ST_BAD_PARAMS; break; }
        int size = p[0];
        if (size != 1 && size != 2 && size != 4) { st = ST_BAD_PARAMS; break; }
        uint32_t addr = get32(p + 1);
        uint32_t bytes = n - 5;
        if (bytes % size) { st = ST_BAD_PARAMS; break; }
        st = bdm_write_mem(size, addr, bytes / size, p + 5);
        break;
    }
    case CMD_RAW: {
        uint32_t cnt = n / 2;
        if (cnt * 4 > MAX_PAYLOAD) { st = ST_BAD_PARAMS; break; }
        for (uint32_t i = 0; i < cnt; i++) put32(out + 4 * i, bdm_xfer(get16(p + 2 * i)));
        olen = cnt * 4;
        break;
    }
    case CMD_EZ_ENTER:
        put32(out, ezport_enter(n >= 4 ? get32(p) : 0));
        olen = 4;
        break;
    case CMD_EZ_EXIT:
        ezport_exit(n >= 1 && p[0]);
        break;
    case CMD_EZ_XFER: {
        if (n < 3) { st = ST_BAD_PARAMS; break; }
        uint32_t nrx = get16(p);
        if (nrx > MAX_PAYLOAD - 16) { st = ST_BAD_PARAMS; break; }
        st = ezport_xfer(p + 2, n - 2, out, nrx);
        if (st == ST_OK) olen = nrx;
        break;
    }
    case CMD_MEASURE_CLK:
        put32(out, measure_clock_hz(n >= 4 ? get32(p) : 10000));
        olen = 4;
        break;
    case CMD_CFM_PROGRAM: {
        if (n < 12 || ((n - 12) & 3)) { st = ST_BAD_PARAMS; break; }
        uint32_t done = 0;
        st = cfm_program(get32(p), get32(p + 4), get32(p + 8), p + 12, (n - 12) / 4, &done);
        put32(out, done);
        olen = 4;
        break;
    }
    default:
        st = ST_UNKNOWN_CMD;
    }
    respond(st, olen);
}

static void poll_usb(void) {
    while (tud_cdc_available()) {
        if (rxlen < 4) {
            uint8_t c;
            tud_cdc_read(&c, 1);
            if (rxlen == 0 && c != 0xA5) continue;  // hunt for frame start
            rxbuf[rxlen++] = c;
            if (rxlen == 4 && get16(rxbuf + 2) > MAX_PAYLOAD) {
                rxlen = 0;
                respond(ST_BAD_PARAMS, 0);
            }
            continue;
        }
        uint32_t want = 4 + get16(rxbuf + 2) - rxlen;
        if (want) rxlen += tud_cdc_read(rxbuf + rxlen, want);
        if (rxlen == 4u + get16(rxbuf + 2)) break;
    }
    if (rxlen >= 4 && rxlen == 4u + get16(rxbuf + 2)) {
        gpio_put(PIN_LED, 1);
        handle(rxbuf[1], rxbuf + 4, rxlen - 4);
        gpio_put(PIN_LED, 0);
        rxlen = 0;
    }
}

void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts) {
    (void)itf; (void)rts;
    if (dtr) rxlen = 0;   // fresh connection: drop partial frames
}

int main(void) {
    gpio_init(PIN_LED);
    gpio_set_dir(PIN_LED, GPIO_OUT);
    bdm_init();
    ezport_init();
    tusb_init();
    for (;;) {
        tud_task();
        poll_usb();
    }
}
