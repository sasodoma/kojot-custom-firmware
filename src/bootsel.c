/*
 * Slot checks and the boot decision. Used by the bootloader, by the
 * firmware (to see the other slot) and by the PC tests, so it only looks
 * at flash through a byte pointer and reads words as big-endian.
 */
#include "fwimg.h"

#ifdef HOST_TEST
#define KICK() do { } while (0)
#else
#include "chip.h"
/* the watchdog may still be running after a soft or watchdog reset */
#define KICK() CHIP_KICK()
#endif

uint32_t rd32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* zlib-compatible CRC-32, 4 bits at a time (small table, fine for a
 * bootloader). Chain calls by passing the previous result; start with 0. */
uint32_t crc32_fast(uint32_t crc, const uint8_t *p, uint32_t n)
{
    static const uint32_t t[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
        0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
    };
    uint32_t i;

    crc = ~crc;
    for (i = 0; i < n; i++) {
        crc ^= p[i];
        crc = (crc >> 4) ^ t[crc & 15u];
        crc = (crc >> 4) ^ t[crc & 15u];
        if ((i & 0xFFFu) == 0)
            KICK();
    }
    return ~crc;
}

void slot_check(const uint8_t *flash, int s, struct slotinfo *si)
{
    uint32_t base = SLOT_BASE_OF(s);
    const uint8_t *h = flash + base;
    int i;

    si->valid = 0;
    si->confirmed = rd32be(h + SLOT_CONFIRM_OFF) == 0;
    si->seq = rd32be(h + AH_SEQ);
    si->version = rd32be(h + AH_VERSION);
    si->len = rd32be(h + AH_LEN);
    for (i = 0; i < 16; i++) {
        char c = (char)h[AH_VERSTR + i];
        si->verstr[i] = (c >= 0x20 && c < 0x7F) ? c : 0;
    }
    si->verstr[16] = 0;

    if (rd32be(h + AH_MAGIC) != APP_MAGIC || rd32be(h + AH_BASE) != base)
        return;
    if (si->len < APP_HDR_SIZE + 0x400u || si->len > SLOT_MAX_IMAGE)
        return;
    if (rd32be(h + SLOT_BAD_OFF) == 0)
        return;                                /* marked bad by the other firmware */
    if (crc32_fast(0, h + APP_HDR_SIZE, si->len - APP_HDR_SIZE) != rd32be(h + AH_CRC))
        return;
    si->valid = 1;
}

/*
 * Pick the slot to start: the valid slot with the highest sequence number,
 * unless it is unconfirmed and has used up its trial boots, in which case
 * the other one. Returns the slot, or -1 if neither slot is usable.
 */
int boot_select(const uint8_t *flash, struct bootinfo *bi)
{
    struct slotinfo si[2];
    int order[2], n = 0, i, chosen = -1;

    if (bi->magic != BOOTINFO_MAGIC || bi->magic_inv != ~BOOTINFO_MAGIC) {
        bi->magic = BOOTINFO_MAGIC;            /* power-on: start counting afresh */
        bi->magic_inv = ~BOOTINFO_MAGIC;
        bi->tries[0] = bi->tries[1] = 0;
        bi->boots = 0;
    }
    bi->failed = 0xFF;
    bi->boots++;

    slot_check(flash, 0, &si[0]);
    slot_check(flash, 1, &si[1]);
    if (si[0].valid) order[n++] = 0;
    if (si[1].valid) order[n++] = 1;
    if (n == 2 && (int32_t)(si[1].seq - si[0].seq) > 0) {
        order[0] = 1;
        order[1] = 0;
    }

    for (i = 0; i < n; i++) {
        int s = order[i];
        if (si[s].confirmed) {
            chosen = s;
            break;
        }
        if (bi->tries[s] < BOOT_TRIES) {
            bi->tries[s]++;
            chosen = s;
            break;
        }
        bi->failed = (uint8_t)s;               /* out of trials: try the other one */
    }
    if (chosen < 0 && n) {
        chosen = order[0];                     /* nothing better: keep trying the newest */
        bi->failed = 0xFF;
    }
    if (chosen >= 0) {
        bi->slot = (uint8_t)chosen;
        if (si[chosen].confirmed)
            bi->tries[chosen] = 0;
    }
    return chosen;
}
