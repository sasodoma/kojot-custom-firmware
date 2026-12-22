/*
 * Firmware update over the web, and the firmware's half of the fallback
 * scheme (fwimg.h describes the flash layout).
 *
 * An upload is a .kfw file holding the firmware linked for both slots.
 * Only the image for the slot that is NOT running is written; the running
 * firmware is never touched. The slot is erased, the image programmed as
 * it arrives, its CRC checked in flash, and only then the header written
 * (magic word last) with a sequence number above the running slot's.
 *
 * After the reboot the bootloader starts the new slot on trial. It stays
 * only once fw_confirm() runs, which happens when the web UI is reached
 * with the right password. If it crashes, hangs (watchdog) or nobody
 * reaches it within FW_TRIAL_S seconds, it is restarted; after three
 * unconfirmed starts the bootloader goes back to the other slot, and that
 * firmware then marks the failed slot bad so it is not tried again.
 */
#include "sys.h"
#include "fmt.h"
#include "uart.h"
#include "flash.h"
#include "fwimg.h"
#include "fwupdate.h"

#ifdef FW_TEST_NOCONFIRM
/* test build for the fallback: never confirms, restarts after 60 s */
#define FW_TRIAL_S  60u
#else
#define FW_TRIAL_S  300u
#endif

#if defined(HOST_TEST)
#define RUNNING_SLOT 0
static struct bootinfo host_bootinfo;
#define BI (&host_bootinfo)
#elif defined(SLOT_BUILD)
#define RUNNING_SLOT (SLOT_BASE == SLOT_A_BASE ? 0 : 1)
#define BI ((struct bootinfo *)BOOTINFO_ADDR)
#else
#define RUNNING_SLOT (-1)
#define BI ((struct bootinfo *)BOOTINFO_ADDR)
#endif

#ifdef SLOT_BUILD
/* Slot header. tools/mkkfw.py fills in len and crc; the updater writes seq. */
__attribute__((section(".apphdr"), used))
const struct app_header app_header = {
    APP_MAGIC, SLOT_BASE, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, FW_VERSION,
    FW_VERSION_STR, BOARD_ID, { 0 }
};
#endif

static uint8_t confirmed, bi_ok;
static struct slotinfo other;          /* the slot we are not running from */

static int bootinfo_valid(void)
{
    return BI->magic == BOOTINFO_MAGIC && BI->magic_inv == ~BOOTINFO_MAGIC;
}

int fw_running_slot(void)
{
    return RUNNING_SLOT;
}

static const char *slot_name(int s)
{
    return s == 0 ? "A" : s == 1 ? "B" : "RAM";
}

void fw_init(void)
{
    const uint8_t *f = flash_mem();
    int run = RUNNING_SLOT;

    if (run < 0)
        return;
    bi_ok = (uint8_t)bootinfo_valid();
    confirmed = rd32be(f + SLOT_BASE_OF(run) + SLOT_CONFIRM_OFF) == 0;

    /* the bootloader gave up on the other slot: make that permanent */
    if (bi_ok && BI->failed == (uint8_t)(1 - run)) {
        uint32_t a = SLOT_BASE_OF(1 - run) + SLOT_BAD_OFF;
        if (rd32be(f + a) == 0xFFFFFFFFu && flash_init() == 0 && flash_program(a, 0) == 0)
            printf("firmware in slot %s did not start properly; marked bad\n", slot_name(1 - run));
    }
    slot_check(f, 1 - run, &other);
}

void fw_confirm(void)
{
    int run = RUNNING_SLOT;

    if (run < 0 || confirmed)
        return;
#ifdef FW_TEST_NOCONFIRM
    return;
#endif
    if (flash_init() == 0 && flash_program(SLOT_BASE_OF(run) + SLOT_CONFIRM_OFF, 0) == 0) {
        confirmed = 1;
        if (bi_ok)
            BI->tries[run] = 0;
        printf("firmware in slot %s confirmed\n", slot_name(run));
    }
}

void fw_poll(void)
{
    if (RUNNING_SLOT < 0 || confirmed || !other.valid)
        return;
    if (uptime_s() >= FW_TRIAL_S) {
        printf("new firmware was not confirmed within %u s, restarting "
               "(after %u tries the previous one starts)\n", FW_TRIAL_S, BOOT_TRIES);
        sys_reset();
    }
}

void fw_print(void)
{
    int run = RUNNING_SLOT;

    if (run < 0) {
        printf("firmware: RAM build (web update off)\n");
        return;
    }
    printf("firmware: slot %s, %s", slot_name(run), confirmed ? "confirmed" : "on trial");
    if (bi_ok)
        printf(" (start %u of %u)", BI->tries[run], BOOT_TRIES);
    if (other.valid)
        printf("; slot %s has %s (seq %u)\n", slot_name(1 - run), other.verstr, other.seq);
    else
        printf("; slot %s empty\n", slot_name(1 - run));
}

void fw_json(struct buf *b)
{
    int run = RUNNING_SLOT;

    bprintf(b, "{\"slot\":\"%s\",\"conf\":%u,\"other\":", slot_name(run), confirmed);
    if (run >= 0 && other.valid)
        bjson_str(b, other.verstr);
    else
        bputs(b, "\"\"");
    bputs(b, "}");
}

/* ------------------------------------------------------------- upload */

#ifdef RAM_BUILD
/* no slots to write to; keep the RAM image small */
const char *fw_begin(uint32_t total)
{
    return "this is the RAM test build: install the flash image over BDM first";
}
const char *fw_data(const uint8_t *d, uint32_t n) { return "no upload in progress"; }
const char *fw_end(void) { return "no upload in progress"; }
#else

static struct {
    uint8_t  active, hdr_ok, img_ok;
    int      target;
    uint32_t total, pos;
    uint32_t off, len;                 /* target image inside the file */
    uint32_t word;
    const char *err;
    uint8_t  fh[KF_HDR_SIZE];
    uint8_t  sh[APP_HDR_SIZE];
} up;

const char *fw_begin(uint32_t total)
{
    if (total < KF_HDR_SIZE + 2u * APP_CODE_OFF || total > KF_HDR_SIZE + 2u * SLOT_MAX_IMAGE)
        return "not a firmware file (size)";
    if (flash_init())
        return "flash clock setup failed";
    memset(&up, 0, sizeof(up));
    up.active = 1;
    up.total = total;
    up.target = 1 - RUNNING_SLOT;
    other.valid = 0;                    /* about to be erased */
    return 0;
}

/* images from before 0.11 carry no board id; they were all F29 builds */
static int board_ok(uint32_t id)
{
#ifdef BOARD_F28
    return id == BOARD_ID;
#else
    return id == BOARD_ID || id == 0;
#endif
}

static const char *check_file_header(void)
{
    const uint8_t *h = up.fh;

    if (rd32be(h + KF_MAGIC) != KFW_MAGIC)
        return "not a Kojot firmware file";
    if (crc32_fast(0, h, KF_HCRC) != rd32be(h + KF_HCRC))
        return "firmware file header damaged";
    if (!board_ok(rd32be(h + KF_BOARD)))
        return "firmware file is for another switch model (this is an " BOARD_NAME ")";
    up.off = rd32be(h + (up.target ? KF_OFF_B : KF_OFF_A));
    up.len = rd32be(h + (up.target ? KF_LEN_B : KF_LEN_A));
    if (up.off < KF_HDR_SIZE || (up.off & 3u) || (up.len & 3u)
        || up.len < APP_CODE_OFF || up.len > SLOT_MAX_IMAGE || up.off + up.len > up.total)
        return "firmware file layout invalid";
    return 0;
}

static const char *check_slot_header(void)
{
    uint32_t base = SLOT_BASE_OF(up.target), a;
    char ver[17];

    if (rd32be(up.sh + AH_MAGIC) != APP_MAGIC || rd32be(up.sh + AH_BASE) != base
        || rd32be(up.sh + AH_LEN) != up.len)
        return "firmware image header invalid";
    if (!board_ok(rd32be(up.sh + AH_BOARD)))
        return "firmware image is for another switch model";
    memcpy(ver, up.sh + AH_VERSTR, 16);
    ver[16] = 0;
    printf("firmware upload: writing %s to slot %s\n", ver, slot_name(up.target));
    for (a = base; a < base + SLOT_SIZE; a += FLASH_PAGE)
        if (flash_erase_page(a))
            return "flash erase failed";
    return 0;
}

const char *fw_data(const uint8_t *d, uint32_t n)
{
    uint32_t base = SLOT_BASE_OF(up.target);

    if (!up.active)
        return "no upload in progress";
    while (n-- && !up.err) {
        uint32_t pos = up.pos++;
        uint8_t c = *d++;

        if (pos < KF_HDR_SIZE) {
            up.fh[pos] = c;
            if (pos == KF_HDR_SIZE - 1) {
                up.err = check_file_header();
                up.hdr_ok = !up.err;
            }
        } else if (up.hdr_ok && pos >= up.off && pos < up.off + up.len) {
            uint32_t io = pos - up.off;
            if (io < APP_HDR_SIZE) {
                up.sh[io] = c;
                if (io == APP_HDR_SIZE - 1) {
                    up.err = check_slot_header();
                    up.img_ok = !up.err;
                }
            } else if (up.img_ok) {
                up.word = (up.word << 8) | c;
                if ((io & 3u) == 3u) {
                    uint32_t a = base + (io & ~3u);
                    if (up.word != 0xFFFFFFFFu && flash_program(a, up.word))
                        up.err = "flash write failed";
                    else if (rd32be(flash_mem() + a) != up.word)
                        up.err = "flash verify failed";
                }
            }
        }
    }
    return up.err;
}

const char *fw_end(void)
{
    const uint8_t *f = flash_mem();
    uint32_t base = SLOT_BASE_OF(up.target), seq = 0, w[APP_HDR_SIZE / 4];
    struct slotinfo run, chk;
    unsigned i;

    if (!up.active)
        return "no upload in progress";
    up.active = 0;
    if (up.err)
        return up.err;
    if (up.pos != up.total || !up.img_ok)
        return "firmware file incomplete";
    if (crc32_fast(0, f + base + APP_HDR_SIZE, up.len - APP_HDR_SIZE) != rd32be(up.sh + AH_CRC))
        return "checksum mismatch (file damaged?)";

    slot_check(f, RUNNING_SLOT, &run);
    if (run.valid)
        seq = run.seq;
    seq++;
    if (seq == 0xFFFFFFFFu)
        seq = 1;
    for (i = 0; i < APP_HDR_SIZE / 4; i++)
        w[i] = rd32be(up.sh + 4 * i);
    w[AH_SEQ / 4] = seq;
    /* header last, magic word last of all: the slot becomes valid at once */
    for (i = 1; i < APP_HDR_SIZE / 4; i++)
        if (w[i] != 0xFFFFFFFFu && flash_program(base + 4 * i, w[i]))
            return "flash write failed (header)";
    if (flash_program(base, w[0]))
        return "flash write failed (header)";

    slot_check(f, up.target, &chk);
    if (!chk.valid)
        return "new image does not verify";
    /* trial starts counted for whatever was in this slot before must not
     * count against the new image (they live in SRAM until a power cycle) */
    if (bootinfo_valid())
        BI->tries[up.target] = 0;
    other = chk;
    printf("firmware upload: slot %s ready (%s, seq %u), restarting\n",
           slot_name(up.target), chk.verstr, chk.seq);
    return 0;
}
#endif /* RAM_BUILD */
