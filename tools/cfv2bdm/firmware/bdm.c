// ColdFire V2 BDM driver for RP2040 (PIO based).
#include "bdm.h"
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/clocks.h"
#include "hardware/pwm.h"
#include "cfv2bdm.pio.h"

static PIO  bdm_pio = pio0;
static uint bdm_sm  = 0;
static uint bdm_offset;
static uint32_t bdm_hz = 250000;
static uint32_t timeout_us = 50000;

static void od_init(uint pin) {
    gpio_init(pin);
    gpio_put(pin, 0);
    gpio_set_dir(pin, GPIO_IN);
    gpio_pull_up(pin);
}

static void in_init(uint pin) {
    gpio_init(pin);
    gpio_set_dir(pin, GPIO_IN);
    gpio_pull_up(pin);
}

void bdm_bkpt(bool assert) { gpio_set_dir(PIN_BKPT, assert ? GPIO_OUT : GPIO_IN); }
void bdm_rsti(bool assert) { gpio_set_dir(PIN_RSTI, assert ? GPIO_OUT : GPIO_IN); }

uint32_t bdm_pin_state(void) {
    return (gpio_get(PIN_DSO)    ? 1u  : 0) |
           (gpio_get(PIN_ALLPST) ? 2u  : 0) |
           (gpio_get(PIN_RSTI)   ? 4u  : 0) |
           (gpio_get(PIN_BKPT)   ? 8u  : 0) |
           (gpio_get(PIN_RSTO)   ? 16u : 0);
}

static float clkdiv_for(uint32_t hz) {
    float div = (float)clock_get_hz(clk_sys) / ((float)hz * CFV2BDM_CYCLES_PER_BIT);
    if (div < 1.0f) div = 1.0f;
    if (div > 65535.0f) div = 65535.0f;
    return div;
}

void bdm_init(void) {
    od_init(PIN_BKPT);
    od_init(PIN_RSTI);
    in_init(PIN_ALLPST);
    in_init(PIN_RSTO);
    bdm_offset = pio_add_program(bdm_pio, &cfv2bdm_program);
    cfv2bdm_program_init(bdm_pio, bdm_sm, bdm_offset, PIN_DSCLK, PIN_DSI, PIN_DSO,
                       clkdiv_for(bdm_hz));
}

uint32_t bdm_set_speed(uint32_t hz) {
    if (hz < 1000) hz = 1000;
    float div = clkdiv_for(hz);
    pio_sm_set_clkdiv(bdm_pio, bdm_sm, div);
    pio_sm_clkdiv_restart(bdm_pio, bdm_sm);
    bdm_hz = (uint32_t)((float)clock_get_hz(clk_sys) / (div * CFV2BDM_CYCLES_PER_BIT));
    return bdm_hz;
}

uint32_t bdm_get_speed(void) { return bdm_hz; }
void bdm_set_timeout_us(uint32_t us) { timeout_us = us ? us : 50000; }

uint32_t bdm_xfer(uint16_t word) {
    pio_sm_put_blocking(bdm_pio, bdm_sm, (uint32_t)word << 15);
    return pio_sm_get_blocking(bdm_pio, bdm_sm) & 0x1FFFFu;
}

static int resp_to_status(uint32_t r) {
    switch (r) {
        case CF_RESP_NOT_READY: return ST_NOT_READY;
        case CF_RESP_BUS_ERROR: return ST_BUS_ERROR;
        case CF_RESP_ILLEGAL:   return ST_ILLEGAL;
        default:                return ST_NO_CONNECTION;
    }
}

// Send NOPs until the target delivers a valid (status bit 0) word.
static int get_result(uint16_t *data) {
    uint64_t t0 = time_us_64();
    for (;;) {
        uint32_t r = bdm_xfer(CF_NOP);
        if ((r & 0x10000u) == 0) {
            if (data) *data = (uint16_t)r;
            return ST_OK;
        }
        if (r != CF_RESP_NOT_READY) return resp_to_status(r);
        if (time_us_64() - t0 > timeout_us) return ST_NOT_READY;
    }
}

// Transmit a command (first word + extension words) without waiting for its result.
static int send_cmd(const uint16_t *out, int nout) {
    bdm_xfer(out[0]);                 // response here belongs to the idle link
    for (int i = 1; i < nout; i++) {
        uint32_t r = bdm_xfer(out[i]);
        if (r != CF_RESP_NOT_READY) return resp_to_status(r);
    }
    return ST_OK;
}

// Generic command: send nout words, then collect nin result words
// (nin == 0: wait for the "command complete" response).
int bdm_cmd(const uint16_t *out, int nout, uint16_t *in, int nin) {
    if (nout < 1) return ST_BAD_PARAMS;
    int st = send_cmd(out, nout);
    if (st != ST_OK) return st;
    if (nin == 0) return get_result(NULL);
    for (int i = 0; i < nin; i++) {
        st = get_result(&in[i]);
        if (st != ST_OK) return st;
    }
    return ST_OK;
}

static uint16_t size_code(int size) {
    return size == 1 ? CF_SZ_B : size == 2 ? CF_SZ_W : CF_SZ_L;
}

int bdm_read_mem(int size, uint32_t addr, uint32_t count, uint8_t *dst) {
    if (size != 1 && size != 2 && size != 4) return ST_BAD_PARAMS;
    uint16_t sc = size_code(size);
    for (uint32_t i = 0; i < count; i++) {
        int st;
        if (i == 0) {
            uint16_t c[3] = { (uint16_t)(CF_READ | sc), (uint16_t)(addr >> 16), (uint16_t)addr };
            st = send_cmd(c, 3);
        } else {
            uint16_t c = CF_DUMP | sc;
            st = send_cmd(&c, 1);
        }
        if (st != ST_OK) return st;
        uint16_t hi = 0, lo = 0;
        if (size == 4) {
            if ((st = get_result(&hi)) != ST_OK) return st;
            if ((st = get_result(&lo)) != ST_OK) return st;
            *dst++ = hi >> 8; *dst++ = hi; *dst++ = lo >> 8; *dst++ = lo;
        } else {
            if ((st = get_result(&lo)) != ST_OK) return st;
            if (size == 2) *dst++ = lo >> 8;
            *dst++ = lo;
        }
    }
    return ST_OK;
}

int bdm_write_mem(int size, uint32_t addr, uint32_t count, const uint8_t *src) {
    if (size != 1 && size != 2 && size != 4) return ST_BAD_PARAMS;
    uint16_t sc = size_code(size);
    for (uint32_t i = 0; i < count; i++) {
        uint16_t c[5];
        int n = 0;
        if (i == 0) {
            c[n++] = CF_WRITE | sc;
            c[n++] = addr >> 16;
            c[n++] = (uint16_t)addr;
        } else {
            c[n++] = CF_FILL | sc;
        }
        if (size == 4) {
            c[n++] = (src[0] << 8) | src[1];
            c[n++] = (src[2] << 8) | src[3];
        } else if (size == 2) {
            c[n++] = (src[0] << 8) | src[1];
        } else {
            c[n++] = src[0];
        }
        src += size;
        int st = bdm_cmd(c, n, NULL, 0);
        if (st != ST_OK) return st;
    }
    return ST_OK;
}

// ---------------------------------------------------------------------------
// Resync: bit-bang single DSCLK pulses until the target's status bit (0)
// shows up, which re-aligns the 17-bit framing.
static uint32_t half_bit_us(void) {
    uint32_t us = 500000u / bdm_hz;
    return us ? us : 1;
}

static int bb_bit(int out) {
    uint32_t h = half_bit_us();
    gpio_put(PIN_DSI, out);
    sleep_us(h);
    gpio_put(PIN_DSCLK, 1);
    sleep_us(h);
    gpio_put(PIN_DSCLK, 0);
    sleep_us(h);
    return gpio_get(PIN_DSO);
}

static uint32_t bb_word(uint16_t w) {
    uint32_t r = bb_bit(0);
    for (int i = 15; i >= 0; i--) r = (r << 1) | bb_bit((w >> i) & 1);
    return r;
}

int bdm_resync(void) {
    pio_sm_set_enabled(bdm_pio, bdm_sm, false);
    gpio_init(PIN_DSCLK); gpio_put(PIN_DSCLK, 0); gpio_set_dir(PIN_DSCLK, GPIO_OUT);
    gpio_init(PIN_DSI);   gpio_put(PIN_DSI, 0);   gpio_set_dir(PIN_DSI, GPIO_OUT);

    bb_word(CF_NOP);
    bb_word(CF_NOP);
    bb_word(CF_NOP);
    int st = ST_NO_CONNECTION;
    for (int i = 0; i < 20; i++) {
        if (bb_bit(0) == 0) {                     // status bit of a fresh packet
            for (int b = 0; b < 16; b++) bb_bit(0); // finish the NOP
            st = ST_OK;
            break;
        }
    }

    pio_sm_clear_fifos(bdm_pio, bdm_sm);
    pio_sm_restart(bdm_pio, bdm_sm);
    pio_sm_exec(bdm_pio, bdm_sm, pio_encode_jmp(bdm_offset));
    pio_gpio_init(bdm_pio, PIN_DSCLK);
    pio_gpio_init(bdm_pio, PIN_DSI);
    pio_sm_set_enabled(bdm_pio, bdm_sm, true);
    return st;
}

int bdm_halt(void) {
    bdm_bkpt(true);
    sleep_us(1000);
    bdm_bkpt(false);
    sleep_us(100);
    // ColdFire V2 is known to drop the first packet after a BKPT halt.
    get_result(NULL);
    return ST_OK;
}

int bdm_reset(bool halt, uint32_t hold_ms) {
    if (hold_ms == 0) hold_ms = 50;
    bdm_rsti(true);
    if (halt) bdm_bkpt(true);
    sleep_ms(hold_ms);
    bdm_rsti(false);
    sleep_ms(hold_ms);
    bdm_bkpt(false);
    sleep_ms(2);
    if (halt) get_result(NULL);
    return ST_OK;
}

// ---------------------------------------------------------------------------
#define CFM_CBEIF  0x80
#define CFM_CCIF   0x40
#define CFM_PVIOL  0x20
#define CFM_ACCERR 0x10
#define CFM_CMD_PROGRAM 0x20

int cfm_program(uint32_t backdoor_addr, uint32_t ustat_addr, uint32_t cmd_addr,
                const uint8_t *data, uint32_t nwords, uint32_t *done) {
    *done = 0;
    for (uint32_t i = 0; i < nwords; i++, data += 4) {
        // Skip erased words, nothing to program.
        if (data[0] == 0xFF && data[1] == 0xFF && data[2] == 0xFF && data[3] == 0xFF) {
            (*done)++;
            continue;
        }
        int st = bdm_write_mem(4, backdoor_addr + 4 * i, 1, data);
        if (st) return st;
        uint8_t b = CFM_CMD_PROGRAM;
        if ((st = bdm_write_mem(1, cmd_addr, 1, &b))) return st;
        b = CFM_CBEIF;
        if ((st = bdm_write_mem(1, ustat_addr, 1, &b))) return st;
        uint64_t t0 = time_us_64();
        for (;;) {
            uint8_t s;
            if ((st = bdm_read_mem(1, ustat_addr, 1, &s))) return st;
            if (s & (CFM_PVIOL | CFM_ACCERR)) return ST_FLASH_ERROR;
            if (s & CFM_CCIF) break;
            if (time_us_64() - t0 > 20000) return ST_FLASH_TIMEOUT;
        }
        (*done)++;
    }
    return ST_OK;
}

// ---------------------------------------------------------------------------
// Count rising edges on PSTCLK (CLKOUT = fsys) with a PWM slice in edge
// counting mode. Usable up to about clk_sys/2 (62 MHz at the default 125 MHz).
uint32_t measure_clock_hz(uint32_t gate_us) {
    uint slice = pwm_gpio_to_slice_num(PIN_PSTCLK);
    gpio_set_function(PIN_PSTCLK, GPIO_FUNC_PWM);
    pwm_config cfg = pwm_get_default_config();
    pwm_config_set_clkdiv_mode(&cfg, PWM_DIV_B_RISING);
    pwm_config_set_clkdiv(&cfg, 1.f);
    pwm_init(slice, &cfg, false);
    pwm_set_counter(slice, 0);

    uint64_t total = 0;
    uint16_t last = 0;
    pwm_set_enabled(slice, true);
    uint64_t t0 = time_us_64();
    uint64_t t;
    do {
        uint16_t now = pwm_get_counter(slice);
        total += (uint16_t)(now - last);
        last = now;
        t = time_us_64();
    } while (t - t0 < gate_us);
    pwm_set_enabled(slice, false);
    uint16_t now = pwm_get_counter(slice);
    total += (uint16_t)(now - last);
    gpio_set_function(PIN_PSTCLK, GPIO_FUNC_SIO);
    gpio_set_dir(PIN_PSTCLK, GPIO_IN);
    return (uint32_t)(total * 1000000ull / (t - t0));
}
