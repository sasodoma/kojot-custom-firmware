// Pico ColdFire V1 (single-wire BKGD) BDM probe - USB CDC command server.
//
// Frame format (host -> probe):  A5 cmd lenLo lenHi payload[len]
// Frame format (probe -> host):  5A status lenLo lenHi payload[len]
// Integers in payloads are little-endian, target memory data is raw bytes in
// target (big-endian) order.
#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"
#include "bdm1.h"

#define FW_VERSION "PICO-CFV1BDM 1.1"
#define MAX_PAYLOAD 16400

enum {
    CMD_INFO = 0x01, CMD_SET_PINS = 0x02, CMD_PINS = 0x03, CMD_RESET = 0x04,
    CMD_SYNC = 0x05, CMD_SET_BDC = 0x06, CMD_SET_ACK = 0x07, CMD_HOLD_BKGD = 0x08,
    CMD_BDM = 0x10, CMD_READ_MEM = 0x11, CMD_WRITE_MEM = 0x12,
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
        put32(out + olen, v1_get_bdc_hz());
        out[olen + 4] = v1_pin_bkgd();
        out[olen + 5] = v1_pin_reset();
        out[olen + 6] = v1_ack_on();
        olen += 7;
        break;
    case CMD_SET_PINS:
        if (n < 2) { st = ST_BAD_PARAMS; break; }
        st = v1_set_pins(p[0], p[1]);
        break;
    case CMD_PINS:
        // p[0]: mask (1 = BKGD, 2 = RESET), p[1]: 1 = drive low, 0 = release
        if (n >= 2) {
            if (p[0] & 1) v1_drive_bkgd(p[1] & 1);
            if (p[0] & 2) v1_drive_reset(p[1] & 2);
            sleep_us(50);
        }
        put32(out, v1_pin_state());
        olen = 4;
        break;
    case CMD_RESET:
        if (n < 3) { st = ST_BAD_PARAMS; break; }
        st = v1_reset(p[0], get16(p + 1));
        break;
    case CMD_SYNC: {
        uint32_t ticks = 0;
        st = v1_sync(n >= 4 ? get32(p) : 1000, &ticks);
        put32(out, v1_get_bdc_hz());
        put32(out + 4, ticks);
        olen = 8;
        break;
    }
    case CMD_SET_BDC:
        if (n < 4) { st = ST_BAD_PARAMS; break; }
        v1_set_bdc_hz(get32(p));
        break;
    case CMD_SET_ACK:
        if (n < 5) { st = ST_BAD_PARAMS; break; }
        v1_set_ack(p[0] & 1, get32(p + 1));
        break;
    case CMD_HOLD_BKGD:
        if (n < 4) { st = ST_BAD_PARAMS; break; }
        // Long holds starve USB, so keep servicing it while waiting.
        v1_drive_bkgd(1);
        for (absolute_time_t end = make_timeout_time_ms(get32(p)); !time_reached(end);) tud_task();
        st = v1_hold_bkgd(0);
        break;
    case CMD_BDM: {
        // p[0] flags, p[1] rx count, p[2..] tx bytes
        if (n < 3 || p[1] > 64) { st = ST_BAD_PARAMS; break; }
        st = v1_cmd(p[0], p + 2, n - 2, out, p[1]);
        if (st == ST_OK) olen = p[1];
        break;
    }
    case CMD_READ_MEM: {
        if (n < 9) { st = ST_BAD_PARAMS; break; }
        int size = p[0];
        uint32_t addr = get32(p + 1), count = get32(p + 5);
        if (count * size > MAX_PAYLOAD - 16) { st = ST_BAD_PARAMS; break; }
        st = v1_read_mem(size, addr, count, out);
        if (st == ST_OK) olen = count * size;
        break;
    }
    case CMD_WRITE_MEM: {
        if (n < 5) { st = ST_BAD_PARAMS; break; }
        int size = p[0];
        if (size != 1 && size != 2 && size != 4) { st = ST_BAD_PARAMS; break; }
        uint32_t bytes = n - 5;
        if (bytes % size) { st = ST_BAD_PARAMS; break; }
        st = v1_write_mem(size, get32(p + 1), bytes / size, p + 5);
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
    v1_init();
    tusb_init();
    for (;;) {
        tud_task();
        poll_usb();
    }
}
