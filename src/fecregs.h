/*
 * Fast Ethernet Controller registers. The MCF5225x and the MCF51CN have
 * the same FEC block at different addresses; chip.h gives FEC_BASE.
 */
#ifndef FECREGS_H
#define FECREGS_H

#include "chip.h"

#define FEC_EIR         REG32(FEC_BASE + 0x004)
#define FEC_EIMR        REG32(FEC_BASE + 0x008)
#define FEC_RDAR        REG32(FEC_BASE + 0x010)
#define FEC_TDAR        REG32(FEC_BASE + 0x014)
#define FEC_ECR         REG32(FEC_BASE + 0x024)
#define FEC_MMFR        REG32(FEC_BASE + 0x040)
#define FEC_MSCR        REG32(FEC_BASE + 0x044)
#define FEC_MIBC        REG32(FEC_BASE + 0x064)
#define FEC_RCR         REG32(FEC_BASE + 0x084)
#define FEC_TCR         REG32(FEC_BASE + 0x0C4)
#define FEC_PALR        REG32(FEC_BASE + 0x0E4)
#define FEC_PAUR        REG32(FEC_BASE + 0x0E8)
#define FEC_OPD         REG32(FEC_BASE + 0x0EC)
#define FEC_IAUR        REG32(FEC_BASE + 0x118)
#define FEC_IALR        REG32(FEC_BASE + 0x11C)
#define FEC_GAUR        REG32(FEC_BASE + 0x120)
#define FEC_GALR        REG32(FEC_BASE + 0x124)
#define FEC_TFWR        REG32(FEC_BASE + 0x144)
#define FEC_ERDSR       REG32(FEC_BASE + 0x180)
#define FEC_ETSDR       REG32(FEC_BASE + 0x184)
#define FEC_EMRBR       REG32(FEC_BASE + 0x188)

#define FEC_ECR_RESET   0x1u
#define FEC_ECR_ETHER_EN 0x2u
#define FEC_RCR_MII_MODE 0x4u
#define FEC_RCR_LOOP    0x1u
#define FEC_RCR_DRT     0x2u
#define FEC_RCR_MAX_FL(x) (((x) & 0x7FFu) << 16)
#define FEC_TCR_FDEN    0x4u
#define FEC_EIR_MII     0x00800000u
#define FEC_EIR_BABT    0x20000000u
#define FEC_EIR_EBERR   0x00400000u
#define FEC_EIR_UN      0x00080000u
#define FEC_EIR_LC      0x00200000u
#define FEC_EIR_RL      0x00100000u

#define MMFR_ST_01      0x40000000u
#define MMFR_OP_READ    0x20000000u
#define MMFR_OP_WRITE   0x10000000u
#define MMFR_PA(x)      (((x) & 0x1Fu) << 23)
#define MMFR_RA(x)      (((x) & 0x1Fu) << 18)
#define MMFR_TA_10      0x00020000u
#define MSCR_MII_SPEED(x) (((x) & 0x3Fu) << 1)

#endif
