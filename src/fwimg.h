/*
 * Flash image format for the bootloader + two firmware slots, shared by
 * the bootloader, the firmware and the PC tests. Where things are comes
 * from the board header (board/f29.h, board/f28.h):
 *
 *               F29 (512 KB)       F28 (128 KB)
 *   bootloader  0x00000-0x03FFF    0x00000-0x00FFF  (never written by the web update)
 *   slot A      0x04000-0x23FFF    0x01000-0x0FFFF
 *   slot B      0x24000-0x43FFF    0x10000-0x1EFFF
 *   config      0x7C000-0x7FFFF    0x1F000-0x1FFFF  (config.c)
 *
 * A slot holds:  +0x000 header (64 bytes, below)
 *                +0x040 vector table (copied to SRAM by the firmware)
 *                +APP_CODE_OFF code
 *                +SLOT_SIZE-16  status words, erased = 0xFFFFFFFF:
 *                    CONFIRM  0 once the firmware has proven itself
 *                    BAD      0 once it failed its trial boots
 *
 * The header is written last during an update, magic word last of all,
 * so a slot only becomes valid once its whole image is in place.
 * All words are big-endian (native on the ColdFire).
 */
#ifndef FWIMG_H
#define FWIMG_H

#include <stdint.h>
#include "board.h"

#define SLOT_BASE_OF(s)   ((s) ? SLOT_B_BASE : SLOT_A_BASE)
#define SLOT_CONFIRM_OFF  (SLOT_SIZE - 16u)
#define SLOT_BAD_OFF      (SLOT_SIZE - 12u)
#define SLOT_MAX_IMAGE    (SLOT_SIZE - 16u)

#define APP_MAGIC         0x4B415050u       /* "KAPP" */
#define APP_HDR_SIZE      0x40u
#define APP_VEC_OFF       0x40u
#define APP_CODE_OFF      (APP_VEC_OFF + 4u * BOARD_NVECTORS)

/* header offsets */
#define AH_MAGIC   0x00
#define AH_BASE    0x04
#define AH_LEN     0x08     /* whole image incl. header */
#define AH_CRC     0x0C     /* CRC-32 (zlib) of image bytes [0x40, len) */
#define AH_SEQ     0x10     /* written by the updater: newest valid slot boots */
#define AH_VERSION 0x14
#define AH_VERSTR  0x18     /* 16 chars, NUL padded */
#define AH_BOARD   0x28     /* BOARD_ID; 0 in images older than 0.11 (F29 only) */

struct app_header {
    uint32_t magic, base, len, crc, seq, version;
    char     verstr[16];
    uint32_t board;
    uint32_t reserved[5];
};

/* update file (.kfw): 64-byte header, then the slot A and slot B images */
#define KFW_MAGIC  0x4B465731u              /* "KFW1" */
#define KF_MAGIC   0x00
#define KF_VERSION 0x04
#define KF_OFF_A   0x08
#define KF_LEN_A   0x0C
#define KF_OFF_B   0x10
#define KF_LEN_B   0x14
#define KF_HCRC    0x18     /* CRC-32 of bytes [0, 0x18) */
#define KF_VERSTR  0x1C
#define KF_BOARD   0x2C     /* BOARD_ID, 0 in files older than 0.11 */
#define KF_HDR_SIZE 0x40u

/* Passed from the bootloader to the firmware in SRAM. It survives soft
 * and watchdog resets (not power cycles), which is what counts trial boots. */
#define BOOTINFO_MAGIC    0x4B424F54u       /* "KBOT" */
#define BOOT_TRIES        3
struct bootinfo {
    uint32_t magic, magic_inv;
    uint8_t  slot;          /* slot that was started */
    uint8_t  failed;        /* slot skipped because its trials ran out, 0xFF = none */
    uint8_t  tries[2];      /* unconfirmed boots per slot */
    uint32_t boots;
};

/* what the boot logic knows about a slot (bootsel.c) */
struct slotinfo {
    int      valid;         /* header, length and CRC good, not marked bad */
    int      confirmed;
    uint32_t seq, version, len;
    char     verstr[17];
};

uint32_t rd32be(const uint8_t *p);
uint32_t crc32_fast(uint32_t crc, const uint8_t *p, uint32_t n);
void     slot_check(const uint8_t *flash, int s, struct slotinfo *si);
int      boot_select(const uint8_t *flash, struct bootinfo *bi);

#endif
