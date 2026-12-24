#ifndef CONFIG_H
#define CONFIG_H

#include <stdint.h>
#include "board.h"

/* Front ports, numbered as on the case: 0..7 = LAN1..LAN8, 8 = fiber. */
#define NPORTS      9
#define PORT_FIBER  8
#define NVLANS      BOARD_NVLANS
#define PORTMASK_ALL 0x1FFu

enum { SPEED_AUTO = 0, SPEED_10H, SPEED_10F, SPEED_100H, SPEED_100F, SPEED_1000F };
enum { FIBER_AUTO = 0, FIBER_1000, FIBER_100 };
enum { QOS_OFF = 0, QOS_TAG, QOS_DSCP };    /* DSCP: other than IP goes by its tag */

/* Bandwidth limits are stored in the switch's unit of 32 kbit/s. */
#define RATE_UNIT_KBPS  32u
#define RATE_MAX_KBPS   1000000u

struct port_cfg {
    uint8_t enabled;
    uint8_t speed;            /* SPEED_*; fiber port uses cfg.fiber_mode */
    uint8_t flowctl;          /* advertise PAUSE */
    uint8_t prio;             /* 0..7, for frames that carry no priority */
    uint16_t in_limit;        /* x 32 kbit/s, 0 = off */
    uint16_t out_limit;
    char    name[16];
};

struct vlan_cfg {
    uint16_t vid;             /* 1..4094, 0 = unused slot */
    uint16_t untagged;        /* front port bitmask */
    uint16_t tagged;          /* front port bitmask */
    char     name[16];
};

#define CFG_MAGIC   0x4B43464Eu   /* "KCFN" */
#define CFG_VERSION 3         /* 1 = firmware before 0.13, 2 = 0.13.0; converted when loaded */

/* The number of VLAN entries depends on the board; the stored size tells
 * how many a saved config has. Keep the size of everything before vlan[]
 * a multiple of 4. */
struct config {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint32_t seq;             /* bumped on every save; newest slot wins */

    char     hostname[24];
    char     password[24];    /* web UI password, user "admin" */
    uint8_t  dhcp;
    uint8_t  ip[4], mask[4], gw[4];
    uint8_t  qos;             /* QOS_* */
    uint16_t mgmt_vid;        /* VLAN the switch's own IP lives in */

    uint8_t  fiber_mode;      /* FIBER_* */
    uint8_t  qos_weighted;    /* queues share the port 8:4:2:1, else strict */
    uint16_t storm_kbps;      /* per-port limit for broadcast + unknown
                                 uni/multicast, 0 = off */
    uint16_t cpu_limit_kbps;  /* hard cap on traffic the MCU may send */
    uint16_t qinq_tpid;       /* service tag type, 0 = QinQ off */
    uint16_t qinq_customer;   /* customer ports, front port bitmask */
    uint8_t  igmp;            /* IGMP/MLD snooping on */
    uint8_t  igmp_router;     /* front port toward the multicast router */
    uint8_t  leds_off;        /* all LEDs dark (new in version 3, with the spare bytes) */
    uint8_t  spare[3];        /* always 0 */

    struct port_cfg port[NPORTS];
    struct vlan_cfg vlan[NVLANS];

    uint32_t crc;             /* CRC-32 of everything before it */
};

extern struct config cfg;          /* running config */
extern const char *const port_names[NPORTS];

void cfg_defaults(struct config *c);
extern int cfg_from_flash;     /* running config came from (or was saved to) flash */
int  cfg_load(void);               /* 0 = loaded from flash, -1 = defaults */
int  cfg_save(void);               /* 0 = ok */
int  cfg_validate(const struct config *c, const char **why);
uint32_t crc32(const void *data, unsigned len);

/* kbit/s to the stored unit, rounded, never down to "off"; 0 = ok */
int cfg_set_limit(uint16_t *limit, uint32_t kbps);

/* which untagged VLAN a port belongs to (its PVID), 0 = none */
uint16_t cfg_port_pvid(const struct config *c, int port);

#endif
