#ifndef AR8328_H
#define AR8328_H

#include <stdint.h>

/* Register access, chip = 0 or 1 (= MDIO bus). */
int      ar_read(int chip, uint32_t addr, uint32_t *val);   /* 0 = ok */
int      ar_write(int chip, uint32_t addr, uint32_t val);
uint32_t ar_rd(int chip, uint32_t addr);                    /* 0xFFFFFFFF on error */
void     ar_rmw(int chip, uint32_t addr, uint32_t clear, uint32_t set);
int      ar_wait(int chip, uint32_t addr, uint32_t mask, uint32_t want);

/* Registers used (AR8328 data sheet, June 2011) */
#define AR_MASK_CTRL        0x0000
#define AR_PAD0             0x0004
#define AR_PAD5             0x0008
#define AR_PAD6             0x000C
#define AR_MODULE_EN        0x0030
#define AR_MIB_FUNC         0x0034
#define AR_LED_CTRL0        0x0050
#define AR_LED_CTRL1        0x0054
#define AR_LED_CTRL2        0x0058
#define AR_LED_CTRL3        0x005C
#define AR_MAC_ADDR0        0x0060
#define AR_MAC_ADDR1        0x0064
#define AR_MAX_FRAME        0x0078
#define AR_PORT_STATUS(p)   (0x007C + 4u * (p))
#define AR_HEADER_CTRL      0x0098
#define AR_PORT_HEADER(p)   (0x009C + 4u * (p))
#define AR_SGMII_CTRL       0x00E0
#define AR_SERVICE_TAG      0x0048
#define AR_FRAME_ACK0       0x0210
#define AR_FRAME_ACK1       0x0214
#define AR_PORT_VLAN0(p)    (0x0420 + 8u * (p))
#define AR_PORT_VLAN1(p)    (0x0424 + 8u * (p))
#define AR_ATU_DATA0        0x0600
#define AR_ATU_DATA1        0x0604
#define AR_ATU_DATA2        0x0608
#define AR_ATU_FUNC         0x060C
#define AR_VTU_FUNC0        0x0610
#define AR_VTU_FUNC1        0x0614
#define AR_ARL_CTRL         0x0618
#define AR_FWD_CTRL0        0x0620
#define AR_FWD_CTRL1        0x0624
#define AR_TOS_MAP(i)       (0x0630 + 4u * (i))   /* DSCP -> priority, one nibble each */
#define AR_PORT_LOOKUP(p)   (0x0660 + 12u * (p))
#define AR_PORT_PRI(p)      (0x0664 + 12u * (p))
#define AR_WAN_QUEUE_MAP    0x0810                /* priority -> queue: ports 0, 5, 6 */
#define AR_LAN_QUEUE_MAP    0x0814                /* ports 1-4 */
#define AR_PORT_WRR(p)      (0x0830 + 4u * (p))
#define AR_EG_RATE(p, n)    (0x0890 + 0x20u * (p) + 4u * (n))
#define AR_ING_RATE0(p)     (0x0B00 + 16u * (p))
#define AR_ING_RATE1(p)     (0x0B04 + 16u * (p))
#define AR_ING_RATE2(p)     (0x0B08 + 16u * (p))
#define AR_MIB(p, off)      (0x1000 + 0x100u * (p) + (off))

/* PORT_STATUS bits */
#define PS_SPEED_MASK   0x3u
#define PS_TXMAC        (1u << 2)
#define PS_RXMAC        (1u << 3)
#define PS_TXFLOW       (1u << 4)
#define PS_RXFLOW       (1u << 5)
#define PS_DUPLEX       (1u << 6)
#define PS_LINK         (1u << 8)
#define PS_LINK_EN      (1u << 9)
#define PS_TXFLOW_AUTO  (1u << 10)
#define PS_RXFLOW_AUTO  (1u << 11)
#define PS_FLOW_LINK_EN (1u << 12)

/* PORT_LOOKUP fields */
#define LK_VLAN_SECURE  (3u << 8)
#define LK_STATE(x)     ((uint32_t)(x) << 16)
#define LK_STATE_DISABLED 0
#define LK_STATE_FORWARD  4
#define LK_LEARN        (1u << 20)

/* PORT_VLAN1 bits */
#define PV1_TAGGED_ONLY (1u << 2)
#define PV1_PROPAGATE   (1u << 6)
#define PV1_CORE_PORT   (1u << 9)     /* QinQ: service tags are read and written here */

/* ATU */
#define ATU_BUSY        (1u << 31)
#define ATU_FLUSH_ALL   1u
#define ATU_FLUSH_DYN   4u
#define ATU_LOAD        2u
#define ATU_NEXT        6u
#define ATU_STATIC      0xFu

/* VTU */
#define VTU0_VALID      (1u << 20)
#define VTU0_IVL        (1u << 19)
#define VTU0_EG(p, m)   ((uint32_t)(m) << (4 + 2 * (p)))
#define EG_UNMOD 0
#define EG_UNTAG 1
#define EG_TAG   2
#define EG_NOT   3
#define VTU1_BUSY       (1u << 31)
#define VTU1_VID(v)     ((uint32_t)(v) << 16)
#define VTU1_FULL       (1u << 4)
#define VTU1_FLUSH      1u
#define VTU1_LOAD       2u

#endif
