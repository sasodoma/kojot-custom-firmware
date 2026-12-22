/*
 * MCF51CN128 (ColdFire V1) register map, only what this firmware uses.
 * Source: MCF51CN128 Reference Manual Rev. 6 (MCF51CN128RM.pdf).
 * Peripherals sit at 0x(FF)FF_8000; the 32-bit addresses used here reach
 * them with short absolute addressing.
 */
#ifndef MCF51CN_H
#define MCF51CN_H

#include <stdint.h>

#define REG8(a)  (*(volatile uint8_t  *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))
#define REG32(a) (*(volatile uint32_t *)(a))

#define FLASH_BASE      0x00000000u
#define FLASH_SIZE      (128u * 1024u)
#define SRAM_BASE       0x00800000u
#define SRAM_SIZE       (24u * 1024u)

/* ---- Ports: data, direction, pull-up, slew, drive strength, filter ---- */
#define PORT_BASE(n)    (0xFFFF8000u + 0x10u * (n))     /* n: 0 = A ... 4 = E */
#define PTD_(n)         REG8(PORT_BASE(n) + 0x0)
#define PTDD_(n)        REG8(PORT_BASE(n) + 0x1)
#define PTPE_(n)        REG8(PORT_BASE(n) + 0x8)
#define PTSE_(n)        REG8(PORT_BASE(n) + 0x9)
#define PTDS_(n)        REG8(PORT_BASE(n) + 0xA)
#define PTIFE_(n)       REG8(PORT_BASE(n) + 0xB)

/* ---- Pin mux (MC): two bits per pin, PF1 = pins 7..4, PF2 = pins 3..0.
 * 00 = default function (GPIO, except PTC3 = RESET, PTD6 = BKGD) ---- */
#define MC_PF1(n)       REG8(0xFFFF80C0u + 2u * (n))
#define MC_PF2(n)       REG8(0xFFFF80C1u + 2u * (n))

/* ---- SIM ---- */
#define SIM_SRS         REG8(0xFFFF8100)
#define SIM_SOPT1       REG8(0xFFFF8101)
#define SIM_SOPT3       REG8(0xFFFF8103)   /* PHYCLK / CLKOUT pin source */
#define SOPT3_PCS_OSCOUT 0x01u
#define SIM_SDIDH       REG8(0xFFFF8106)
#define SIM_SDIDL       REG8(0xFFFF8107)
#define SIM_SCGC1       REG8(0xFFFF8108)
#define SIM_SCGC2       REG8(0xFFFF8109)
#define SIM_SCGC3       REG8(0xFFFF810A)
#define SIM_SCGC4       REG8(0xFFFF810B)
#define SRS_POR         0x80u
#define SRS_PIN         0x40u
#define SRS_COP         0x20u
#define SRS_ILOP        0x10u
#define SRS_ILAD        0x08u
#define SRS_LOC         0x04u
#define SRS_LVD         0x02u
/* SOPT1 (write-once after any reset): WAITE, COP 2^10 cycles of the 1 kHz
 * LPO = 1.024 s, normal (not window) mode, STOP disabled */
#define SOPT1_KOJOT     0x1Cu
#define SOPT1_COPT_MASK 0x0Cu

/* ---- SCI1 (console) ---- */
#define SCI1_BDH        REG8(0xFFFF8160)
#define SCI1_BDL        REG8(0xFFFF8161)
#define SCI1_C1         REG8(0xFFFF8162)
#define SCI1_C2         REG8(0xFFFF8163)
#define SCI1_S1         REG8(0xFFFF8164)
#define SCI1_S2         REG8(0xFFFF8165)
#define SCI1_C3         REG8(0xFFFF8166)
#define SCI1_D          REG8(0xFFFF8167)
#define SCIC2_TE        0x08u
#define SCIC2_RE        0x04u
#define SCIS1_TDRE      0x80u
#define SCIS1_RDRF      0x20u
#define SCIS1_ERR       0x0Fu            /* OR NF FE PF */

/* ---- MCG ---- */
#define MCG_C1          REG8(0xFFFF8240)
#define MCG_C2          REG8(0xFFFF8241)
#define MCG_TRM         REG8(0xFFFF8242)
#define MCG_SC          REG8(0xFFFF8243)
#define MCG_C3          REG8(0xFFFF8244)
#define MCG_C4          REG8(0xFFFF8245)
#define MCGC1_CLKS_FLL  0x00u
#define MCGC1_CLKS_EXT  0x80u
#define MCGC1_CLKS_MASK 0xC0u
#define MCGC1_RDIV(x)   (((x) & 7u) << 3)
#define MCGC1_IREFS     0x04u
#define MCGC1_IRCLKEN   0x02u
#define MCGC2_BDIV1     0x00u
#define MCGC2_RANGE     0x20u
#define MCGC2_HGO       0x10u
#define MCGC2_EREFS     0x04u
#define MCGC2_ERCLKEN   0x02u
#define MCGSC_LOLS      0x80u
#define MCGSC_LOCK      0x40u
#define MCGSC_PLLST     0x20u
#define MCGSC_IREFST    0x10u
#define MCGSC_CLKST_MASK 0x0Cu
#define MCGSC_CLKST_FLL 0x00u
#define MCGSC_CLKST_EXT 0x08u
#define MCGSC_CLKST_PLL 0x0Cu
#define MCGSC_OSCINIT   0x02u
#define MCGSC_FTRIM     0x01u
#define MCGC3_PLLS      0x40u
#define MCGC3_DIV32     0x10u
#define MCGC3_VDIV(x)   ((x) & 0x0Fu)
#define MCGC4_DRS_HIGH  0x02u

/* nonvolatile trim copies in flash (written by the factory programmer):
 * 0x3FE = FTRIM (bit 0), 0x3FF = MCGTRM */
#define NV_FTRIM_ADDR   0x000003FEu

/* ---- TPM1 ---- */
#define TPM1_SC         REG8(0xFFFF8260)
#define TPM1_CNTH       REG8(0xFFFF8261)
#define TPM1_CNTL       REG8(0xFFFF8262)
#define TPM1_MODH       REG8(0xFFFF8263)
#define TPM1_MODL       REG8(0xFFFF8264)
#define TPMSC_CLKS_BUS  0x08u
#define TPMSC_PS128     0x07u

/* ---- Flash controller (FTSR) ---- */
#define FTSR_FCDIV      REG8(0xFFFF82E0)
#define FTSR_FOPT       REG8(0xFFFF82E1)
#define FTSR_FCNFG      REG8(0xFFFF82E3)
#define FTSR_FPROT      REG8(0xFFFF82E4)
#define FTSR_FSTAT      REG8(0xFFFF82E5)
#define FTSR_FCMD       REG8(0xFFFF82E6)
#define FCDIV_FDIVLD    0x80u
#define FCDIV_PRDIV8    0x40u
#define FSTAT_FCBEF     0x80u
#define FSTAT_FCCF      0x40u
#define FSTAT_FPVIOL    0x20u
#define FSTAT_FACCERR   0x10u
#define FCMD_PROGRAM    0x20u
#define FCMD_SECTOR_ERASE 0x40u

/* ---- FEC: registers in src/fecregs.h ---- */
#define FEC_BASE        0xFFFFE000u

#endif
