/*
 * Kojot network installer for the Innbox F28 (MCF51CN128): turns a unit
 * running the stock firmware (2.1.2-0.1) into a Kojot unit without opening it.
 *
 * How it gets here: the stock firmware's TFTP upgrade (SNMP FirmwarePath +
 * Firmware, or "system set firmware" + "system upgrade" on the serial shell)
 * stores a stock-format image in the SPI flash. After the restart the stock
 * bootloader copies it to internal flash 0x1800-0x1FFFF (fixed address,
 * header address ignored), checks its CRC-8 and starts it.
 * tools/mkstockimg.py --board f28 lays the payload out so that, once copied:
 *
 *   0x01800  this installer (stub at 0x1800, rest copied to RAM)
 *   0x0E000  descriptor (below)
 *   0x0E100  kojot-f28-boot.bin (Kojot bootloader, 0x0000-0x0FFF)
 *   0x10000  Kojot firmware, finished slot B image: already in its place
 *
 * Order of work:
 *   1. check the descriptor, the bootloader CRC-32 and the slot B image
 *   2. build the 4 KB bootloader area in RAM, with this unit's MAC and
 *      oscillator trims from 0x3E0-0x3FF
 *   3. program 0x0000-0x0FFF, sector 0 (reset vectors) last: the only step
 *      a power cut can brick (the stock bootloader is overwritten)
 *   4. erase 0x1000-0xFFFF (old stock bootloader tail, this installer,
 *      Kojot slot A) and the configuration sectors 0x1F000-0x1FFFF
 *   5. reset: the Kojot bootloader finds slot B valid and starts it
 * If step 1 fails nothing has been written. The installer then stops
 * kicking the COP watchdog: after 5 failed starts the stock bootloader
 * switches back to the other SPI bank, i.e. the stock firmware backup.
 *
 * Progress goes to SCI1 (edge fingers B9/T9, 115200 8N1) if anyone listens.
 */
#include <stdint.h>
#include "chip.h"
#include "board.h"
#include "fwimg.h"

#define DESC_ADDR       0x0E000u
#define INST_MAGIC      0x4B494E53u     /* "KINS" */
#define D_MAGIC         0x00
#define D_NMAGIC        0x04
#define D_BOOT_ADDR     0x08
#define D_BOOT_LEN      0x0C
#define D_BOOT_CRC      0x10
#define D_SLOT_ADDR     0x14
#define D_SLOT_LEN      0x18
#define D_SLOT_CRC      0x1C
#define D_VERSTR        0x20            /* 16 chars */

#define STOCK_HZ        48000000u       /* stock bootloader leaves FEI, ~48 MHz */
#define CONFIG_START    0x1F000u
#define CPUCR           0x0802

void inst_main(void);

static uint8_t boot_buf[BOOT_SIZE];

static inline const uint8_t *flash_ptr(void)
{
    const uint8_t *p;
    __asm__ volatile ("sub.l %0,%0" : "=d" (p));    /* flash starts at 0 */
    return p;
}

static void kick(void)
{
    CHIP_KICK();
}

/* ---- console, polled, never blocks for long ---- */
static void con_init(void)
{
    uint32_t sbr = (STOCK_HZ + 115200u * 8u) / (115200u * 16u);

    SIM_SCGC1 = 0xFF;
    MC_PF2(3) = (uint8_t)((MC_PF2(3) & ~0x0Fu) | 0x0Au);  /* PTD1/PTD0 -> RXD1/TXD1 */
    SCI1_C2 = 0;
    SCI1_BDH = (uint8_t)(sbr >> 8);
    SCI1_BDL = (uint8_t)sbr;
    SCI1_C1 = 0;
    SCI1_C3 = 0;
    SCI1_C2 = SCIC2_TE | SCIC2_RE;
}

static void putc_(char c)
{
    uint32_t n;
    if (c == '\n')
        putc_('\r');
    for (n = 0; n < 20000u && !(SCI1_S1 & SCIS1_TDRE); n++)
        ;
    SCI1_D = (uint8_t)c;
}

static void puts_(const char *s)
{
    while (*s)
        putc_(*s++);
}

static void puthex(uint32_t v, int digits)
{
    while (digits--)
        putc_("0123456789ABCDEF"[(v >> (4 * digits)) & 15u]);
}

static void wait_tx(void)
{
    uint32_t n;
    for (n = 0; n < 40000u && !(SCI1_S1 & 0x40u /* TC */); n++)
        ;
}

/* ---- flash (this code runs from RAM) ---- */
static uint8_t ftsr_run(uint8_t cmd, uint32_t addr, uint32_t data)
{
    uint8_t st;

    FTSR_FSTAT = FSTAT_FPVIOL | FSTAT_FACCERR;
    REG32(addr) = data;
    FTSR_FCMD = cmd;
    FTSR_FSTAT = FSTAT_FCBEF;
    __asm__ volatile ("nop");
    do {
        st = FTSR_FSTAT;
    } while (!(st & FSTAT_FCCF));
    return st & (FSTAT_FPVIOL | FSTAT_FACCERR);
}

static int flash_setup(void)
{
    if (FTSR_FCDIV & FCDIV_FDIVLD)
        return 0;                           /* the stock bootloader set 0x4E */
    FTSR_FCDIV = 0x4E;                      /* 24 MHz bus / 8 / 15 = 200 kHz */
    return 0;
}

static uint32_t rd32(uint32_t addr)
{
    return rd32be(flash_ptr() + addr);
}

/*
 * Erase one 1 KB sector and program it from src (NULL = leave erased).
 * With vectors_last, words 0 and 1 (reset SP and PC) go in at the very end.
 * Verifies everything; 0 = ok.
 */
static int write_sector(uint32_t sec, const uint8_t *src, int vectors_last)
{
    uint32_t off, w;
    int tries;

    for (tries = 0; tries < 3; tries++) {
        int bad = 0;
        kick();
        if (ftsr_run(FCMD_SECTOR_ERASE, sec, 0xFFFFFFFFu))
            continue;
        kick();
        if (src) {
            for (off = vectors_last ? 8u : 0u; off < FLASH_PAGE && !bad; off += 4u) {
                w = rd32be(src + off);
                if (w != 0xFFFFFFFFu && ftsr_run(FCMD_PROGRAM, sec + off, w))
                    bad = 1;
            }
            if (vectors_last && !bad) {
                if (ftsr_run(FCMD_PROGRAM, sec + 4u, rd32be(src + 4u)) ||
                    ftsr_run(FCMD_PROGRAM, sec + 0u, rd32be(src + 0u)))
                    bad = 1;
            }
        }
        kick();
        for (off = 0; off < FLASH_PAGE && !bad; off += 4u) {
            w = src ? rd32be(src + off) : 0xFFFFFFFFu;
            if (rd32(sec + off) != w)
                bad = 1;
        }
        if (!bad)
            return 0;
    }
    return -1;
}

/* ---- endings ---- */

/* MCU reset: with CPUCR cleared, a privilege violation resets (SRS ILOP) */
static void mcu_reset(void)
{
    wait_tx();
    __asm__ volatile (
        "move.w #0x2700,%%sr\n\t"
        "moveq #0,%%d0\n\t"
        ".word 0x4E7B, 0x0802\n\t"
        "move.w #0x0700,%%sr\n\t"
        "move.w #0x2700,%%sr\n\t"
        ::: "d0");
    for (;;)
        ;
}

/*
 * Nothing written yet: let the COP watchdog reset the chip. The stock
 * bootloader counts these as failed starts and after 5 switches back to
 * the stock firmware backup in the other SPI bank.
 */
static void give_up(const char *why)
{
    puts_(why);
    puts_("\nNothing was changed. Back to the stock firmware after a few restarts.\n");
    wait_tx();
    for (;;)
        ;
}

static void halt_forever(const char *why)
{
    puts_(why);
    puts_("\nInstaller stopped. Recover with the BDM probe.\n");
    for (;;) {
        kick();
        wait_tx();
    }
}

void inst_main(void)
{
    const uint8_t *flash = flash_ptr();
    struct slotinfo si;
    uint32_t boot_src, boot_len, slot_len, sec, i;
    int mac_ok;

    kick();
    con_init();
    puts_("\n\nKojot installer (F28)\n");
    flash_setup();

    /* 1. descriptor, bootloader, slot B */
    boot_src = rd32(DESC_ADDR + D_BOOT_ADDR);
    boot_len = rd32(DESC_ADDR + D_BOOT_LEN);
    slot_len = rd32(DESC_ADDR + D_SLOT_LEN);
    if (rd32(DESC_ADDR + D_MAGIC) != INST_MAGIC || rd32(DESC_ADDR + D_NMAGIC) != ~INST_MAGIC ||
        boot_src < DESC_ADDR + 0x40u || boot_len < 0x420u || boot_len > BOOT_SIZE ||
        boot_src + boot_len > SLOT_B_BASE || rd32(DESC_ADDR + D_SLOT_ADDR) != SLOT_B_BASE)
        give_up("Bad descriptor");
    if (crc32_fast(0, flash + boot_src, boot_len) != rd32(DESC_ADDR + D_BOOT_CRC))
        give_up("Bootloader CRC mismatch");
    if (crc32_fast(0, flash + SLOT_B_BASE, slot_len) != rd32(DESC_ADDR + D_SLOT_CRC))
        give_up("Firmware CRC mismatch");
    slot_check(flash, 1, &si);
    if (!si.valid)
        give_up("Firmware slot B not valid");
    puts_("Kojot ");
    for (i = 0; i < 16 && flash[DESC_ADDR + D_VERSTR + i]; i++)
        putc_((char)flash[DESC_ADDR + D_VERSTR + i]);
    puts_(" ok\n");

    /* 2. bootloader area in RAM with this unit's data */
    for (i = 0; i < BOOT_SIZE; i++)
        boot_buf[i] = i < boot_len ? flash[boot_src + i] : 0xFFu;
    for (i = UNIT_DATA_START; i < UNIT_DATA_END; i++)
        boot_buf[i] = flash[i];
    mac_ok = 0;
    for (i = UNIT_DATA_START; i < UNIT_DATA_START + 6u; i++)
        if (flash[i] != 0x00 && flash[i] != 0xFF)
            mac_ok = 1;
    puts_("MAC ");
    for (i = 0; i < 6; i++) {
        puthex(flash[UNIT_DATA_START + i], 2);
        putc_(i < 5 ? ':' : '\n');
    }
    if (!mac_ok)
        puts_("(no MAC found; Kojot will use its default)\n");

    /* 3. the bootloader: the only step a power cut can brick */
    puts_("Writing bootloader... ");
    wait_tx();
    for (sec = BOOT_SIZE - FLASH_PAGE; sec > 0; sec -= FLASH_PAGE)
        for (i = 0; write_sector(sec, boot_buf + sec, 0); i++)
            if (i >= 20)
                halt_forever("bootloader sector failed");
    for (i = 0; write_sector(0, boot_buf, 1); i++)
        if (i >= 20)
            halt_forever("sector 0 failed");
    puts_("ok\n");

    /* 4. everything below slot B, then the configuration */
    puts_("Erasing old firmware");
    for (sec = BOOT_SIZE; sec < SLOT_B_BASE; sec += FLASH_PAGE) {
        if (write_sector(sec, 0, 0))
            puts_(" (sector failed, not fatal)");
        if (!(sec & 0x1FFFu))
            putc_('.');
    }
    for (sec = CONFIG_START; sec < FW_FLASH_SIZE; sec += FLASH_PAGE)
        if (write_sector(sec, 0, 0))
            puts_(" (config sector failed, not fatal)");
    puts_(" ok\n");

    /* 5. fresh start for the Kojot bootloader (boot info, status block) */
    for (i = 0x805F00u; i < 0x806000u; i += 4u)
        REG32(i) = 0;
    REG32(0x800000u) = 0;
    puts_("Done, starting Kojot\n");
    mcu_reset();
}
