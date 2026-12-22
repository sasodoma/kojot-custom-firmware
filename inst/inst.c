/*
 * Kojot network installer: turns a unit running the stock firmware into a
 * Kojot unit without the BDM probe.
 *
 * How it gets here: the stock firmware's TFTP upgrade ("system set firmware"
 * + "system upgrade" on its telnet shell) stores a stock-format image in the
 * external SPI flash, and after the reboot the stock bootloader copies it to
 * internal flash at the address in the image header. tools/mkstockimg.py
 * builds that image so it lands at 0x2000, where the stock bootloader jumps:
 *
 *   0x02000  this installer (stub at 0x2000, rest copied to SRAM)
 *   0x24000  descriptor (struct below), then kojot-flash.bin (bootloader +
 *            slot A) as it would be programmed over BDM
 *
 * Order of work, chosen so that a power cut is harmless except during
 * step 4 (erasing and reprogramming the 4 KB page at address 0):
 *   1. check the descriptor and CRC-32 of the Kojot image
 *   2. program slot A (0x4000-0x23FFF) from the image
 *   3. erase leftover stock code above the payload and the config pages
 *   4. program 0x0000-0x3FFF (Kojot bootloader), keeping this unit's MAC
 *      and other per-unit data from 0x418-0x43F, reset vectors last
 *   5. erase the payload copy (0x24000-...), which is slot B for Kojot
 *   6. switch the clocks back and soft reset into the Kojot bootloader
 * Before step 4 a power cut restarts this installer (the stock bootloader is
 * still at 0 and jumps to 0x2000). If the image is bad or flash fails before
 * step 4, the installer asks the stock bootloader to copy the image from the
 * SPI flash again (at most 3 times), then stops.
 *
 * Progress goes to UART0 (edge fingers B9/T9, 115200 8N1) if anyone listens.
 */
#include <stdint.h>
#include "mcf52258.h"
#include "fwimg.h"

#define SRC_DESC        0x24000u
#define SRC_IMAGE       (SRC_DESC + 0x40u)
#define INST_MAGIC      0x4B494E53u     /* "KINS" */
#define UNIT_START      0x418u
#define UNIT_END        0x440u
#define CONFIG_END      0x80000u

/* descriptor at SRC_DESC, written by tools/mkstockimg.py */
#define D_MAGIC   0x00
#define D_LEN     0x04
#define D_CRC     0x08
#define D_NMAGIC  0x0C          /* ~magic */
#define D_VERSTR  0x10          /* 16 chars */

/* stock bootloader mailbox (top of SRAM, see stock-firmware-map.md) */
#define MB_FLAG   0x2000FFF7u   /* 32-bit, unaligned */
#define MB_MAGIC  0x2000FFFBu   /* 32-bit 0x34DA, unaligned */
#define MB_BYTE   0x2000FFFFu
#define STOCK_MB_MAGIC 0x34DAu

/* retry counter that survives soft resets */
#define RETRY_ADDR  0x2000FF80u
#define RETRY_MAGIC 0x4B495254u /* "KIRT" */
#define MAX_RETRY   3

void inst_main(void);

static uint32_t sys_hz;
static uint8_t page_buf[FLASH_PAGE];

static inline const uint8_t *flash_ptr(void)
{
    const uint8_t *p;
    __asm__ volatile ("sub.l %0,%0" : "=d" (p));    /* flash starts at 0 */
    return p;
}

static void kick(void)
{
    BWT_WSR = 0x5555;           /* harmless if the backup watchdog is off */
    BWT_WSR = 0xAAAA;
}

/* ---- console, polled, never blocks for long ---- */
static void con_init(void)
{
    uint32_t baud = 115200u, div = (sys_hz + baud * 16u) / (baud * 32u);

    GPIO_PUAPAR = (uint8_t)((GPIO_PUAPAR & ~0x0Fu) | 0x05u);
    UART_UCR(0) = UCR_RESET_TX;
    UART_UCR(0) = UCR_RESET_RX;
    UART_UCR(0) = UCR_RESET_ERR;
    UART_UCR(0) = UCR_RESET_MR;
    UART_UMR(0) = UMR1_PM_NONE | UMR1_BC_8;
    UART_UMR(0) = UMR2_SB_1;
    UART_UCSR(0) = UCSR_SYSCLK;
    UART_UIMR(0) = 0;
    UART_UBG1(0) = (uint8_t)(div >> 8);
    UART_UBG2(0) = (uint8_t)div;
    UART_UCR(0) = UCR_TX_EN | UCR_RX_EN;
}

static void putc_(char c)
{
    uint32_t n;
    if (c == '\n')
        putc_('\r');
    for (n = 0; n < 100000u && !(UART_USR(0) & USR_TXRDY); n++)
        ;
    UART_UTB(0) = (uint8_t)c;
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
    for (n = 0; n < 200000u && !(UART_USR(0) & USR_TXEMP); n++)
        ;
}

/* ---- flash ---- */
static int flash_setup(void)
{
    uint32_t fin = sys_hz / 2u, div;
    uint8_t clkd = 0;

    CFM_CFMPROT = 0;
    if (CFM_CFMCLKD & CFMCLKD_DIVLD)
        return 0;               /* the stock bootloader set 0x58 for 80 MHz */
    if (fin > 12800000u) {
        fin /= 8u;
        clkd = CFMCLKD_PRDIV8;
    }
    for (div = 0; div < 64; div++) {
        uint32_t f = fin / (div + 1u);
        if (f >= 150000u && f <= 200000u)
            break;
    }
    if (div == 64)
        return -1;
    CFM_CFMCLKD = (uint8_t)(clkd | div);
    return 0;
}

static int cfm_run(uint8_t cmd, uint32_t addr, uint32_t data)
{
    uint8_t st;

    CFM_CFMUSTAT = CFMUSTAT_PVIOL | CFMUSTAT_ACCERR;
    REG32(FLASH_BACKDOOR + addr) = data;
    CFM_CFMCMD = cmd;
    CFM_CFMUSTAT = CFMUSTAT_CBEIF;
    do {
        st = CFM_CFMUSTAT;
    } while (!(st & CFMUSTAT_CCIF));
    return (st & (CFMUSTAT_PVIOL | CFMUSTAT_ACCERR)) ? -1 : 0;
}

static uint32_t rd32(uint32_t addr)
{
    return rd32be(flash_ptr() + addr);
}

static uint32_t buf32(const uint8_t *p)
{
    return rd32be(p);
}

/*
 * Erase one 4 KB page and program it from src (NULL = leave erased).
 * With vectors_last, words 0 and 1 (reset SP and PC) go in at the very end.
 * Verifies everything; 0 = ok.
 */
static int write_page(uint32_t page, const uint8_t *src, int vectors_last)
{
    uint32_t off, w;
    int tries;

    for (tries = 0; tries < 3; tries++) {
        int bad = 0;
        kick();
        if (cfm_run(CFMCMD_PAGE_ERASE, page, 0xFFFFFFFFu))
            continue;
        kick();
        if (src) {
            for (off = vectors_last ? 8u : 0u; off < FLASH_PAGE && !bad; off += 4u) {
                w = buf32(src + off);
                if (w != 0xFFFFFFFFu && cfm_run(CFMCMD_PROGRAM, page + off, w))
                    bad = 1;
            }
            if (vectors_last && !bad) {
                if (cfm_run(CFMCMD_PROGRAM, page + 4u, buf32(src + 4u)) ||
                    cfm_run(CFMCMD_PROGRAM, page + 0u, buf32(src + 0u)))
                    bad = 1;
            }
        }
        kick();
        for (off = 0; off < FLASH_PAGE && !bad; off += 4u) {
            w = src ? buf32(src + off) : 0xFFFFFFFFu;
            if (rd32(page + off) != w)
                bad = 1;
        }
        if (!bad)
            return 0;
    }
    return -1;
}

/* copy one page of the Kojot image (or 0xFF past its end) into page_buf */
static void image_page(uint32_t page, uint32_t len)
{
    const uint8_t *img = flash_ptr() + SRC_IMAGE;
    uint32_t i;

    for (i = 0; i < FLASH_PAGE; i++)
        page_buf[i] = (page + i < len) ? img[page + i] : 0xFFu;
}

/* ---- reset paths ---- */
static void soft_reset(void)
{
    wait_tx();
    clock_revert();             /* the chip hangs on a soft reset from the PLL */
    RCM_RCR = RCM_RCR_SOFTRST;
    for (;;)
        ;
}

static void halt_forever(const char *why)
{
    puts_(why);
    puts_("\nInstaller stopped. Recover with the BDM probe.\n");
    wait_tx();
    for (;;)
        __asm__ volatile ("halt");
}

/* Ask the stock bootloader to copy the image from SPI flash again. */
static void retry_from_spi(const char *why)
{
    volatile uint32_t *r = (volatile uint32_t *)RETRY_ADDR;
    volatile uint8_t *mb = (volatile uint8_t *)MB_FLAG;

    puts_(why);
    if (r[0] != RETRY_MAGIC) {
        r[0] = RETRY_MAGIC;
        r[1] = 0;
    }
    if (r[1] >= MAX_RETRY)
        halt_forever("\nRetries used up.");
    r[1]++;
    puts_("\nRetry ");
    puthex(r[1], 1);
    puts_(": stock bootloader reloads the image from SPI flash\n");
    /* MB_FLAG..MB_BYTE: flag 1 = "upgrade", magic 0x34DA, byte 1 */
    mb[0] = 0; mb[1] = 0; mb[2] = 0; mb[3] = 1;
    mb[4] = 0; mb[5] = 0; mb[6] = (uint8_t)(STOCK_MB_MAGIC >> 8); mb[7] = (uint8_t)STOCK_MB_MAGIC;
    mb[8] = 1;
    soft_reset();
}

void inst_main(void)
{
    const uint8_t *flash = flash_ptr();
    uint8_t unit[UNIT_END - UNIT_START];
    uint32_t len, crc, page, src_end, i;
    int mac_ok;

    kick();
    SCM_CWCR = 0;                               /* core watchdog off */
    sys_hz = (CLOCK_SYNCR & SYNCR_CLKSRC) ? 80000000u : 8000000u;
    con_init();
    puts_("\n\nKojot installer\nclock ");
    puthex(sys_hz, 8);
    puts_("\n");

    if (flash_setup())
        retry_from_spi("Flash clock setup failed");

    /* 1. descriptor and image */
    len = rd32(SRC_DESC + D_LEN);
    if (rd32(SRC_DESC + D_MAGIC) != INST_MAGIC || rd32(SRC_DESC + D_NMAGIC) != ~INST_MAGIC ||
        len < SLOT_A_BASE + 0x500u || len > SLOT_A_BASE + SLOT_SIZE ||
        SRC_IMAGE + len > 0x7C000u)
        retry_from_spi("Bad descriptor");
    crc = crc32_fast(0, flash + SRC_IMAGE, len);
    if (crc != rd32(SRC_DESC + D_CRC)) {
        puts_("CRC ");
        puthex(crc, 8);
        retry_from_spi(" Image CRC mismatch");
    }
    puts_("Image ");
    for (i = 0; i < 16 && flash[SRC_DESC + D_VERSTR + i]; i++)
        putc_((char)flash[SRC_DESC + D_VERSTR + i]);
    puts_(" len ");
    puthex(len, 5);
    puts_(" CRC ok\n");
    src_end = (SRC_IMAGE + len + FLASH_PAGE - 1u) & ~(FLASH_PAGE - 1u);

    /* per-unit data from the stock bootloader page, taken before erasing */
    for (i = 0; i < sizeof unit; i++)
        unit[i] = flash[UNIT_START + i];
    mac_ok = 0;
    for (i = 8; i < 14; i++)
        if (unit[i] != 0x00 && unit[i] != 0xFF)
            mac_ok = 1;
    puts_("MAC ");
    for (i = 8; i < 14; i++) {
        puthex(unit[i], 2);
        putc_(i < 13 ? ':' : '\n');
    }
    if (!mac_ok)
        puts_("No MAC at 0x420; Kojot will use its default\n");

    /* 2. slot A */
    puts_("Slot A");
    for (page = SLOT_A_BASE; page < SLOT_A_BASE + SLOT_SIZE; page += FLASH_PAGE) {
        image_page(page, len);
        if (write_page(page, page_buf, 0))
            retry_from_spi(" write failed");
        putc_('.');
    }
    puts_(" ok\n");

    /* 3. old stock code above the payload and the config pages */
    puts_("Erase rest");
    for (page = src_end; page < CONFIG_END; page += FLASH_PAGE) {
        if (write_page(page, 0, 0))
            retry_from_spi(" erase failed");
        if (!(page & 0x7FFFu))
            putc_('.');
    }
    puts_(" ok\n");

    /* 4. bootloader pages: the only step a power cut can brick */
    puts_("Bootloader page 0 ");
    image_page(0, len);
    if (mac_ok)
        for (i = 0; i < sizeof unit; i++)
            page_buf[UNIT_START + i] = unit[i];
    wait_tx();
    for (i = 0; write_page(0, page_buf, 1); i++)
        if (i >= 20)
            halt_forever("page 0 failed");
    puts_("ok\n");
    for (page = FLASH_PAGE; page < BOOT_SIZE; page += FLASH_PAGE) {
        image_page(page, len);
        if (write_page(page, page_buf, 0))
            puts_("bootloader page failed (not fatal)\n");
    }

    /* 5. payload copy = Kojot slot B */
    puts_("Erase payload");
    for (page = SLOT_B_BASE; page < src_end; page += FLASH_PAGE)
        if (write_page(page, 0, 0))
            puts_(" (page failed, not fatal)");
    puts_(" ok\n");

    /* 6. fresh start for the Kojot bootloader */
    for (i = 0; i < 0x80u; i += 4u)
        REG32(0x2000FF80u + i) = 0;
    puts_("Done, starting Kojot\n");
    soft_reset();
}
