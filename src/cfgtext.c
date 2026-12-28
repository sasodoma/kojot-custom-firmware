/*
 * Settings as a text file: "key=value" lines, # for comments. A file may
 * hold any part of the settings; what it doesn't mention stays as it is.
 * The password is never written to a file, but may be set from one.
 */
#include "cfgtext.h"

static const char *const onoff_t[]  = { "off", "on", 0 };
static const char *const speed_t[]  = { "auto", "10half", "10full", "100half", "100full", "1000full", 0 };
static const char *const fiber_t[]  = { "auto", "1000", "100", 0 };
static const char *const qos_t[]    = { "off", "tag", "dscp", 0 };
static const char *const sched_t[]  = { "strict", "weighted", 0 };

const char cfgtext_notes[] =
#ifndef RAM_BUILD   /* every byte counts there */
    "\n"
    "# Notes. Lines may be left out: those settings stay as they are.\n"
    "# <port>=on|off,speed,flow control on|off,priority 0-7,in limit,out limit,name\n"
    "#   speed: auto 10half 10full 100half 100full 1000full, Fiber: auto 1000 100\n"
    "#   limits in kbit/s, 0 = none\n"
    "# vlan=ID,ports LAN1-LAN8 and Fiber (U untagged, T tagged, - not a member),name\n"
    "#   the vlan lines together replace the whole VLAN table\n"
    "# mgmt=management VLAN, storm=storm control in kbit/s\n"
    "# qos=off|tag|dscp, queues=strict|weighted, igmp=off|on, router=port\n"
    "# qinq=off|88a8|8100|9100, customers=customer ports (C) as in the vlan lines\n"
    "# leds=on|off (off: all LEDs dark)\n"
    "# pw=new password (never exported)\n"
#endif
    "";

void clean_name(char *d, const char *s, unsigned n)
{
    unsigned i = 0;
    while (*s && i + 1 < n) {
        char c = *s++;
        if ((unsigned char)c >= 0x20 && c != '"' && c != '\\' && c != '<' && c != '>')
            d[i++] = c;
    }
    d[i] = 0;
}

/* ------------------------------------------------------------- export */

static void line_ip(struct buf *b, const char *key, const uint8_t *ip)
{
    bputs(b, key);
    bip(b, ip);
    bputc(b, '\n');
}

void cfgtext_export(struct buf *b, const struct config *c)
{
    int i, p;

    bprintf(b, "# Kojot switch settings (notes at the end)\nhost=%s\ndhcp=%s\n",
            c->hostname, onoff_t[c->dhcp ? 1 : 0]);
    line_ip(b, "ip=", c->ip);
    line_ip(b, "mask=", c->mask);
    line_ip(b, "gw=", c->gw);
    for (i = 0; i < NPORTS; i++) {
        const struct port_cfg *pc = &c->port[i];
        bprintf(b, "%s=%s,%s,%s,%u,%u,%u,%s\n", port_names[i], onoff_t[pc->enabled ? 1 : 0],
                i == PORT_FIBER ? fiber_t[c->fiber_mode] : speed_t[pc->speed],
                onoff_t[pc->flowctl ? 1 : 0], pc->prio, pc->in_limit * RATE_UNIT_KBPS,
                pc->out_limit * RATE_UNIT_KBPS, pc->name);
    }
    for (i = 0; i < NVLANS; i++) {
        const struct vlan_cfg *v = &c->vlan[i];
        if (!v->vid)
            continue;
        bprintf(b, "vlan=%u,", v->vid);
        for (p = 0; p < NPORTS; p++)
            bputc(b, (v->untagged >> p) & 1 ? 'U' : (v->tagged >> p) & 1 ? 'T' : '-');
        bprintf(b, ",%s\n", v->name);
    }
    bprintf(b, "mgmt=%u\nstorm=%u\nqos=%s\nqueues=%s\nigmp=%s\nrouter=%s\n",
            c->mgmt_vid, c->storm_kbps, qos_t[c->qos], sched_t[c->qos_weighted ? 1 : 0],
            onoff_t[c->igmp ? 1 : 0], port_names[c->igmp_router]);
    if (c->qinq_tpid)
        bprintf(b, "qinq=%x\n", c->qinq_tpid);
    else
        bputs(b, "qinq=off\n");
    bprintf(b, "leds=%s\n", onoff_t[c->leds_off ? 0 : 1]);
    bputs(b, "customers=");
    for (p = 0; p < NPORTS; p++)
        bputc(b, (c->qinq_customer >> p) & 1 ? 'C' : '-');
    bputc(b, '\n');
}

#ifdef RAM_BUILD    /* no room there */
const char *cfgtext_line(struct config *c, char *l, unsigned *vlans)
{
    return "not in the RAM test build";
}
#else

/* ------------------------------------------------------------- import */

static int word(const char *s, const char *const *tbl)
{
    int i;
    for (i = 0; tbl[i]; i++)
        if (streq(s, tbl[i]))
            return i;
    return -1;
}

static int port_no(const char *s)
{
    int i;
    for (i = 0; i < NPORTS; i++)
        if (streq(s, port_names[i]))
            return i;
    return -1;
}

/* cut the next comma-separated field off; the rest stays in *s */
static char *field(char **s)
{
    char *f = *s;

    while (**s && **s != ',')
        (*s)++;
    if (**s)
        *(*s)++ = 0;
    return f;
}

/* nine characters, one per port: bits where s has the character c */
static int port_mask(const char *s, char c, const char *allowed, uint16_t *mask)
{
    int i;
    const char *a;

    *mask = 0;
    for (i = 0; i < NPORTS; i++) {
        for (a = allowed; *a && *a != s[i]; a++)
            ;
        if (!*a)                        /* also catches a short string */
            return -1;
        if (s[i] == c)
            *mask |= (uint16_t)(1u << i);
    }
    return s[NPORTS] ? -1 : 0;
}

static const char *port_line(struct config *c, int i, char *v)
{
    struct port_cfg *pc = &c->port[i];
    int en, sp, fc;
    uint32_t prio, in, out;

    en = word(field(&v), onoff_t);
    sp = word(field(&v), i == PORT_FIBER ? fiber_t : speed_t);
    fc = word(field(&v), onoff_t);
    if (en < 0 || sp < 0 || fc < 0 || parse_u32(field(&v), &prio) || prio > 7
        || parse_u32(field(&v), &in) || parse_u32(field(&v), &out)
        || cfg_set_limit(&pc->in_limit, in) || cfg_set_limit(&pc->out_limit, out))
        return "bad port line";
    pc->enabled = (uint8_t)en;
    pc->flowctl = (uint8_t)fc;
    pc->prio = (uint8_t)prio;
    if (i == PORT_FIBER)
        c->fiber_mode = (uint8_t)sp;
    else
        pc->speed = (uint8_t)sp;
    clean_name(pc->name, v, sizeof(pc->name));
    return 0;
}

static const char *vlan_line(struct config *c, char *v, unsigned *vlans)
{
    struct vlan_cfg *vl;
    uint32_t vid;
    const char *ports;

    if (!*vlans)
        memset(c->vlan, 0, sizeof(c->vlan));
    if (*vlans >= NVLANS)
        return "too many VLANs for this switch";
    vl = &c->vlan[(*vlans)++];
    if (parse_u32(field(&v), &vid) || !vid || vid > 4094)
        return "VLAN ID must be 1-4094";
    ports = field(&v);
    if (port_mask(ports, 'U', "UT-", &vl->untagged) || port_mask(ports, 'T', "UT-", &vl->tagged))
        return "bad VLAN port list";
    vl->vid = (uint16_t)vid;
    clean_name(vl->name, v, sizeof(vl->name));
    return 0;
}

const char *cfgtext_line(struct config *c, char *l, unsigned *vlans)
{
    static const char bad[] = "bad value";
    char *v;
    uint32_t n = 0;
    int i, num_ok;

    while (*l == ' ' || *l == '\t')
        l++;
    for (i = (int)strlen(l); i && (l[i - 1] == ' ' || l[i - 1] == '\t' || l[i - 1] == '\r'); )
        l[--i] = 0;
    if (!*l || *l == '#')
        return 0;
    for (v = l; *v && *v != '='; v++)
        ;
    if (!*v)
        return "not a key=value line";
    *v++ = 0;
    num_ok = parse_u32(v, &n) == 0 && n <= 0xFFFFu;

    if ((i = port_no(l)) >= 0)
        return port_line(c, i, v);
    if (streq(l, "vlan"))
        return vlan_line(c, v, vlans);
    if (streq(l, "host")) {
        clean_name(c->hostname, v, sizeof(c->hostname));
    } else if (streq(l, "pw")) {
        if (strlen(v) >= sizeof(c->password))
            return "password too long";
        strlcpy_(c->password, v, sizeof(c->password));
    } else if (streq(l, "ip")) {
        if (parse_ip(v, c->ip)) return bad;
    } else if (streq(l, "mask")) {
        if (parse_ip(v, c->mask)) return bad;
    } else if (streq(l, "gw")) {
        if (parse_ip(v, c->gw)) return bad;
    } else if (streq(l, "mgmt")) {
        if (!num_ok) return bad;
        c->mgmt_vid = (uint16_t)n;
    } else if (streq(l, "storm")) {
        if (!num_ok) return bad;
        c->storm_kbps = (uint16_t)n;
    } else if (streq(l, "customers")) {
        if (port_mask(v, 'C', "C-", &c->qinq_customer)) return bad;
    } else if (streq(l, "qinq")) {
        c->qinq_tpid = streq(v, "88a8") ? 0x88A8 : streq(v, "8100") ? 0x8100
                     : streq(v, "9100") ? 0x9100 : 0;
        if (!c->qinq_tpid && !streq(v, "off")) return bad;
    } else if (streq(l, "leds")) {
        if ((i = word(v, onoff_t)) < 0) return bad;
        c->leds_off = (uint8_t)!i;
    } else if (streq(l, "router")) {
        if ((i = port_no(v)) < 0) return bad;
        c->igmp_router = (uint8_t)i;
    } else {
        uint8_t *d;
        const char *const *tbl = onoff_t;
        if (streq(l, "dhcp")) d = &c->dhcp;
        else if (streq(l, "igmp")) d = &c->igmp;
        else if (streq(l, "qos")) { d = &c->qos; tbl = qos_t; }
        else if (streq(l, "queues")) { d = &c->qos_weighted; tbl = sched_t; }
        else return "unknown setting";
        if ((i = word(v, tbl)) < 0) return bad;
        *d = (uint8_t)i;
    }
    return 0;
}
#endif
