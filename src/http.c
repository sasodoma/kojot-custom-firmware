/*
 * HTTP/1.1 server for the web UI (one request per connection).
 *
 *   GET  /                 the UI (gzip-compressed page from flash)
 *   GET  /api/status       live port state and counters
 *   GET  /api/sfp          SFP module contents as hex (sfp.c), decoded by the page
 *   GET  /api/config       running configuration
 *   POST /api/ports        port settings          (applied, not saved)
 *   POST /api/vlans        VLAN table             (applied, not saved)
 *   POST /api/system       IP, password, fiber... (applied, not saved)
 *   POST /api/traffic      priority, snooping, QinQ (applied, not saved)
 *   POST /api/save | /api/reboot | /api/defaults | /api/clear
 *   GET  /backup.bin       the whole internal flash
 *   GET  /config.txt       the settings as a text file (cfgtext.c)
 *   POST /api/import       such a file as the raw body (applied, not saved)
 *   POST /api/tftp         fetch a firmware update from a TFTP server
 *   POST /api/firmware     .kfw update file as the raw body (fwupdate.c)
 *
 * Every request needs HTTP basic auth (user "admin") unless the password
 * is empty. POSTs must also carry "X-Kojot: 1", which a cross-site form
 * cannot send, as a cheap CSRF guard.
 */
#include "sys.h"
#include "fmt.h"
#include "uart.h"
#include "config.h"
#include "switch.h"
#include "fec.h"
#include "net.h"
#include "tcp.h"
#include "app.h"
#include "web_data.h"
#include "flash.h"
#include "fwimg.h"
#include "fwupdate.h"
#include "tftp.h"
#include "sfp.h"
#include "cfgtext.h"

enum { H_LINE = 0, H_HEAD, H_BODY, H_FW, H_IMPORT, H_DONE };
enum { M_OTHER = 0, M_GET, M_POST };

static struct config tmp;          /* edited copy for POST handlers */
static struct tcb *fw_owner;       /* connection doing a firmware upload */
static const char *fw_err;
static struct tcb *imp_owner;      /* connection sending a settings file (collected in tmp) */
static const char *imp_err;
static unsigned imp_line, imp_errline, imp_vlans;

void http_reset(struct tcb *t)
{
    if (fw_owner == t) fw_owner = 0;        /* left over from a broken connection */
    if (imp_owner == t) imp_owner = 0;
    t->hstate = H_LINE;
    t->llen = 0;
    t->method = M_OTHER;
    t->authed = cfg.password[0] ? 0 : 1;    /* bit 0: logged in, bit 1: X-Kojot */
    t->clen = 0;
    t->blen = 0;
    t->path[0] = 0;
    t->have_resp = 0;
    t->l1 = t->l2 = 0;
}

/* ------------------------------------------------------------ helpers */

static char lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static const char *hdr_match(const char *line, const char *name)
{
    while (*name)
        if (lc(*line++) != *name++)
            return 0;
    while (*line == ' ')
        line++;
    return line;
}

static void b64(const uint8_t *in, unsigned n, char *out)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    while (n >= 3) {
        *out++ = tbl[in[0] >> 2];
        *out++ = tbl[((in[0] & 3) << 4) | (in[1] >> 4)];
        *out++ = tbl[((in[1] & 15) << 2) | (in[2] >> 6)];
        *out++ = tbl[in[2] & 63];
        in += 3;
        n -= 3;
    }
    if (n) {
        *out++ = tbl[in[0] >> 2];
        if (n == 1) {
            *out++ = tbl[(in[0] & 3) << 4];
            *out++ = '=';
        } else {
            *out++ = tbl[((in[0] & 3) << 4) | (in[1] >> 4)];
            *out++ = tbl[(in[1] & 15) << 2];
        }
        *out++ = '=';
    }
    *out = 0;
}

static int auth_ok(const char *cred)
{
    char plain[40], enc[56];
    unsigned n;

    strlcpy_(plain, "admin:", sizeof(plain));
    n = strlen(plain);
    strlcpy_(plain + n, cfg.password, sizeof(plain) - n);
    b64((const uint8_t *)plain, strlen(plain), enc);
    return streq(cred, enc);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') {
            *o++ = ' ';
        } else if (*s == '%' && hexval(s[1]) >= 0 && hexval(s[2]) >= 0) {
            *o++ = (char)(hexval(s[1]) * 16 + hexval(s[2]));
            s += 2;
        } else {
            *o++ = *s;
        }
    }
    *o = 0;
}

/* Walk "k=v&k=v" in place (values still URL-encoded, so commas inside
 * a field survive the split). Returns next position, or 0 at the end. */
static char *next_kv(char *p, char **k, char **v)
{
    char *amp;

    if (!p || !*p)
        return 0;
    amp = p;
    while (*amp && *amp != '&')
        amp++;
    if (*amp)
        *amp++ = 0;
    *k = p;
    *v = p;
    while (**v && **v != '=')
        (*v)++;
    if (**v)
        *(*v)++ = 0;
    return amp;
}

/* split a comma list in place: returns count, fills up to max fields */
static int split(char *s, char **f, int max)
{
    int n = 0;
    while (n < max) {
        f[n++] = s;
        while (*s && *s != ',')
            s++;
        if (!*s)
            break;
        *s++ = 0;
    }
    return n;
}

static uint32_t num(const char *s)
{
    uint32_t v = 0;
    parse_u32(s, &v);
    return v;
}

/* ------------------------------------------------------------ responses */

static void respond_static(struct tcb *t, const char *type, const uint8_t *body, uint32_t len, int gz)
{
    struct buf b;

    buf_init(&b, (char *)t->buf, TCP_BUF);
    bprintf(&b, "HTTP/1.1 200 OK\r\nContent-Type: %s\r\n%sContent-Length: %u\r\n"
                "Cache-Control: no-cache\r\nConnection: close\r\n\r\n",
            type, gz ? "Content-Encoding: gzip\r\n" : "", len);
    t->p1 = t->buf;
    t->l1 = b.len;
    t->p2 = body;
    t->l2 = len;
    t->have_resp = 1;
}

/* the whole internal flash, streamed straight from the flash array */
static void respond_backup(struct tcb *t)
{
    struct buf b;

    buf_init(&b, (char *)t->buf, TCP_BUF);
    bprintf(&b, "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                "Content-Disposition: attachment; filename=\"kojot-flash-%02x%02x%02x%02x%02x%02x.bin\"\r\n"
                "Content-Length: %u\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
            net_mac[0], net_mac[1], net_mac[2], net_mac[3], net_mac[4], net_mac[5], FW_FLASH_SIZE);
    t->p1 = t->buf;
    t->l1 = b.len;
    t->p2 = flash_mem();
    t->l2 = FW_FLASH_SIZE;
    t->have_resp = 1;
}

/* body has already been written at buf + TCP_HDR_RES; it may go on with a
 * constant text */
static void respond_tail(struct tcb *t, int code, const char *type, struct buf *body, const char *tail)
{
    uint32_t tlen = tail ? strlen(tail) : 0;
    char h[TCP_HDR_RES];
    struct buf b;
    const char *reason = code == 200 ? "OK" : code == 401 ? "Unauthorized"
                       : code == 404 ? "Not Found" : code == 413 ? "Too Large" : "Error";

    if (body->overflow) {
        body->len = 0;
        bputs(body, "{\"ok\":0,\"err\":\"response too large\"}");
        code = 500;
        reason = "Error";
        tlen = 0;
    }
    buf_init(&b, h, sizeof(h));
    bprintf(&b, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n"
                "Cache-Control: no-store\r\nConnection: close\r\n", code, reason, type, body->len + tlen);
    if (code == 401)
        bputs(&b, "WWW-Authenticate: Basic realm=\"switch\"\r\n");
    bputs(&b, "\r\n");
    memcpy(t->buf + TCP_HDR_RES - b.len, h, b.len);
    t->p1 = t->buf + TCP_HDR_RES - b.len;
    t->l1 = (uint16_t)(b.len + body->len);
    t->p2 = (const uint8_t *)tail;
    t->l2 = tlen;
    t->have_resp = 1;
}

static void respond_dyn(struct tcb *t, int code, const char *type, struct buf *body)
{
    respond_tail(t, code, type, body, 0);
}

static void body_init(struct tcb *t, struct buf *b)
{
    buf_init(b, (char *)t->buf + TCP_HDR_RES, TCP_BUF - TCP_HDR_RES);
}

static void respond_msg(struct tcb *t, int code, const char *err)
{
    struct buf b;
    body_init(t, &b);
    if (err)
        bprintf(&b, "{\"ok\":0,\"err\":\"%s\"}", err);
    else
        bputs(&b, "{\"ok\":1}");
    respond_dyn(t, code, "application/json", &b);
}

/* ---------------------------------------------------------------- JSON */

static void json_status(struct buf *b)
{
    int i;

    bprintf(b, "{\"fw\":\"%s\",\"bd\":\"%s\",\"up\":%llu,\"host\":", FW_VERSION_STR,
            BOARD_NAME, uptime_s());
    bjson_str(b, cfg.hostname);
    bputs(b, ",\"ip\":\"");
    bip(b, net_ip);
    bputs(b, "\",\"mask\":\"");
    bip(b, net_mask);
    bputs(b, "\",\"gw\":\"");
    bip(b, net_gw);
    bprintf(b, "\",\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"dhcp\":%u,\"sw\":[%u,%u],"
               "\"clk\":%u,\"wd\":%u,\"dirty\":%u,\"fec\":[%u,%u,%u,%u],\"fwi\":",
            net_mac[0], net_mac[1], net_mac[2], net_mac[3], net_mac[4], net_mac[5],
            net_dhcp_state, switch_ok[0], switch_ok[1], sys_hz / 1000000u,
            wdog_running(), cfg_dirty,
            fec_cnt.rx, fec_cnt.tx, fec_cnt.rx_err, fec_cnt.resets);
    fw_json(b);
    tftp_json(b);
    bputs(b, ",\"p\":[");
    for (i = 0; i < NPORTS; i++) {
        const struct port_state *s = &port_state[i];
        const struct port_stats *m = &port_stats[i];
        bprintf(b, "%s[%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]", i ? "," : "",
                s->link, s->speed, s->duplex, s->flow,
                m->rx_bytes_lo, m->rx_bytes_hi, m->tx_bytes_lo, m->tx_bytes_hi,
                m->rx_pkts, m->tx_pkts, m->rx_err, m->tx_err, m->rx_drop,
                m->rx_bcast + m->tx_bcast, m->rx_mcast + m->tx_mcast);
    }
    bputs(b, "]}");
}

#ifndef RAM_BUILD
static void bhex(struct buf *b, const uint8_t *d, int n)
{
    while (n--)
        bprintf(b, "%02x", *d++);
}

/* Raw module memory as hex, empty = no module / no live values */
static void json_sfp(struct buf *b)
{
    bputs(b, "{\"id\":\"");
    if (sfp.present)
        bhex(b, sfp.id, SFP_ID_LEN);
    bputs(b, "\",\"dd\":\"");
    if (sfp.present && sfp.has_dd)
        bhex(b, sfp.dd, SFP_DD_LEN);
    bputs(b, "\"}");
}
#endif

static void json_config(struct buf *b)
{
    int i, first = 1;

    bputs(b, "{\"host\":");
    bjson_str(b, cfg.hostname);
    bprintf(b, ",\"dhcp\":%u,\"ip\":\"", cfg.dhcp);
    bip(b, cfg.ip);
    bputs(b, "\",\"mask\":\"");
    bip(b, cfg.mask);
    bputs(b, "\",\"gw\":\"");
    bip(b, cfg.gw);
    bprintf(b, "\",\"mgmt\":%u,\"fiber\":%u,\"storm\":%u,\"cpulim\":%u,\"pw\":%u,\"ports\":[",
            cfg.mgmt_vid, cfg.fiber_mode, cfg.storm_kbps, cfg.cpu_limit_kbps,
            cfg.password[0] ? 1u : 0u);
    for (i = 0; i < NPORTS; i++) {
        const struct port_cfg *p = &cfg.port[i];
        bprintf(b, "%s[%u,%u,%u,", i ? "," : "", p->enabled, p->speed, p->flowctl);
        bjson_str(b, p->name);
        bprintf(b, ",%u,%u,%u]", p->prio, p->in_limit * RATE_UNIT_KBPS, p->out_limit * RATE_UNIT_KBPS);
    }
    bputs(b, "],\"vlans\":[");
    for (i = 0; i < NVLANS; i++) {
        const struct vlan_cfg *v = &cfg.vlan[i];
        if (!v->vid)
            continue;
        bprintf(b, "%s[%u,%u,%u,", first ? "" : ",", v->vid, v->untagged, v->tagged);
        bjson_str(b, v->name);
        bputc(b, ']');
        first = 0;
    }
    bprintf(b, "],\"nvl\":%u,\"qos\":[%u,%u],\"igmp\":[%u,%u],\"qinq\":[%u,%u],\"leds\":%u}", NVLANS,
            cfg.qos, cfg.qos_weighted, cfg.igmp, cfg.igmp_router, cfg.qinq_tpid, cfg.qinq_customer,
            cfg.leds_off ? 0u : 1u);
}

/* ------------------------------------------------------------ handlers */

/* body: p0=en,speed,fc,name,priority,in kbit/s,out kbit/s&p1=...
 * (the last four may be left out) */
static const char *post_ports(char *body)
{
    char *k, *v, *f[7];
    int n;

    while ((body = next_kv(body, &k, &v)) != 0) {
        uint32_t i;
        if (k[0] != 'p' || parse_u32(k + 1, &i) || i >= NPORTS)
            continue;
        n = split(v, f, 7);
        if (n < 3)
            return "bad port entry";
        tmp.port[i].enabled = num(f[0]) ? 1 : 0;
        tmp.port[i].speed = (uint8_t)num(f[1]);
        tmp.port[i].flowctl = num(f[2]) ? 1 : 0;
        if (n >= 4) {
            url_decode(f[3]);
            clean_name(tmp.port[i].name, f[3], sizeof(tmp.port[i].name));
        }
        if (n == 7) {
            tmp.port[i].prio = (uint8_t)num(f[4]);
            if (cfg_set_limit(&tmp.port[i].in_limit, num(f[5]))
                || cfg_set_limit(&tmp.port[i].out_limit, num(f[6])))
                return "bandwidth limit above 1 Gb/s";
        }
    }
    return 0;
}

/* body: v=vid,untagged,tagged,name&v=... (replaces the whole table) */
static const char *post_vlans(char *body)
{
    char *k, *v, *f[4];
    int n, slot = 0;

    memset(tmp.vlan, 0, sizeof(tmp.vlan));
    while ((body = next_kv(body, &k, &v)) != 0) {
        if (!streq(k, "v"))
            continue;
        if (slot >= NVLANS)
            return "too many VLANs";
        n = split(v, f, 4);
        if (n < 3)
            return "bad VLAN entry";
        tmp.vlan[slot].vid = (uint16_t)num(f[0]);
        tmp.vlan[slot].untagged = (uint16_t)num(f[1]);
        tmp.vlan[slot].tagged = (uint16_t)num(f[2]);
        if (n == 4) {
            url_decode(f[3]);
            clean_name(tmp.vlan[slot].name, f[3], sizeof(tmp.vlan[slot].name));
        }
        if (!tmp.vlan[slot].vid)
            return "VLAN ID must be 1-4094";
        slot++;
    }
    if (!slot)
        return "need at least one VLAN";
    return 0;
}

static const char *post_system(char *body)
{
    char *k, *v;

    while ((body = next_kv(body, &k, &v)) != 0) {
        url_decode(v);
        if (streq(k, "host")) {
            clean_name(tmp.hostname, v, sizeof(tmp.hostname));
        } else if (streq(k, "dhcp")) {
            tmp.dhcp = num(v) ? 1 : 0;
        } else if (streq(k, "ip")) {
            if (parse_ip(v, tmp.ip)) return "bad IP address";
        } else if (streq(k, "mask")) {
            if (parse_ip(v, tmp.mask)) return "bad netmask";
        } else if (streq(k, "gw")) {
            if (parse_ip(v, tmp.gw)) return "bad gateway";
        } else if (streq(k, "mgmt")) {
            tmp.mgmt_vid = (uint16_t)num(v);
        } else if (streq(k, "fiber")) {
            tmp.fiber_mode = (uint8_t)num(v);
        } else if (streq(k, "leds")) {
            tmp.leds_off = num(v) ? 0 : 1;
        } else if (streq(k, "storm")) {
            uint32_t s = num(v);
            tmp.storm_kbps = (uint16_t)(s > 60000u ? 60000u : s);
        } else if (streq(k, "pw")) {
            if (strlen(v) >= sizeof(tmp.password)) return "password too long";
            strlcpy_(tmp.password, v, sizeof(tmp.password));
        }
    }
    return 0;
}

static const char *post_traffic(char *body)
{
    char *k, *v;

    while ((body = next_kv(body, &k, &v)) != 0) {
        uint32_t n = num(v);
        if (streq(k, "qos")) tmp.qos = (uint8_t)n;
        else if (streq(k, "weighted")) tmp.qos_weighted = n ? 1 : 0;
        else if (streq(k, "igmp")) tmp.igmp = n ? 1 : 0;
        else if (streq(k, "router")) tmp.igmp_router = (uint8_t)n;
        else if (streq(k, "qinq")) tmp.qinq_tpid = (uint16_t)n;
        else if (streq(k, "cust")) tmp.qinq_customer = (uint16_t)n;
    }
    return 0;
}

/* body: ip=server&file=name */
static const char *post_tftp(char *body)
{
    char *k, *v, *file = 0;
    uint8_t ip[4] = { 0, 0, 0, 0 };

    while ((body = next_kv(body, &k, &v)) != 0) {
        url_decode(v);
        if (streq(k, "ip") && parse_ip(v, ip))
            return "bad server address";
        if (streq(k, "file"))
            file = v;
    }
    fw_owner = 0;                          /* an upload that is still open is dropped */
    return tftp_start(ip, file ? file : "");
}

static void dispatch(struct tcb *t)
{
    struct buf b;
    const char *err = 0;
    char *body = (char *)t->buf;
    const char *p = t->path;

    if (t->method == M_OTHER) {
        respond_msg(t, 404, "method");
        return;
    }
    if (!(t->authed & 1)) {
        respond_msg(t, 401, "login required");
        return;
    }
    fw_confirm();                          /* the UI is reachable: keep this firmware */
    if (t->method == M_GET) {
        if (streq(p, "/backup.bin")) {
            respond_backup(t);
        } else if (streq(p, "/") || streq(p, "/index.html")) {
            respond_static(t, "text/html; charset=utf-8", web_index_gz, web_index_gz_len, 1);
        } else if (streq(p, "/api/status")) {
            body_init(t, &b);
            json_status(&b);
            respond_dyn(t, 200, "application/json", &b);
#ifndef RAM_BUILD
        } else if (streq(p, "/api/sfp")) {
            body_init(t, &b);
            json_sfp(&b);
            respond_dyn(t, 200, "application/json", &b);
#endif
        } else if (streq(p, "/config.txt")) {
            body_init(t, &b);
            cfgtext_export(&b, &cfg);
            respond_tail(t, 200, "text/plain; charset=utf-8", &b, cfgtext_notes);
        } else if (streq(p, "/api/config")) {
            body_init(t, &b);
            json_config(&b);
            respond_dyn(t, 200, "application/json", &b);
        } else {
            respond_msg(t, 404, "not found");
        }
        return;
    }

    /* POST */
    if (!(t->authed & 2)) {
        respond_msg(t, 403, "missing X-Kojot header");
        return;
    }
    body[t->blen] = 0;
    if (streq(p, "/api/save")) {
#ifdef RAM_BUILD
        respond_msg(t, 200, "RAM test build: not saved (use 'save force' on the console)");
#else
        int r = cfg_save();
        if (r == 0)
            cfg_dirty = 0;
        respond_msg(t, 200, r ? "flash write failed" : 0);
#endif
        return;
    }
    if (streq(p, "/api/reboot")) {
        app_schedule(APP_REBOOT);
        respond_msg(t, 200, 0);
        return;
    }
    if (streq(p, "/api/clear")) {
        switch_clear_counters();
        respond_msg(t, 200, 0);
        return;
    }
    if (streq(p, "/api/tftp")) {
        respond_msg(t, 200, post_tftp(body));
        return;
    }
    imp_owner = 0;                         /* an import under way loses its working copy */
    memcpy(&tmp, &cfg, sizeof(tmp));
    if (streq(p, "/api/ports"))
        err = post_ports(body);
    else if (streq(p, "/api/vlans"))
        err = post_vlans(body);
    else if (streq(p, "/api/system"))
        err = post_system(body);
    else if (streq(p, "/api/traffic"))
        err = post_traffic(body);
    else if (streq(p, "/api/defaults")) {
        cfg_defaults(&tmp);
        /* keep the address and password so the browser can still reach us */
        tmp.dhcp = cfg.dhcp;
        memcpy(tmp.ip, cfg.ip, 4);
        memcpy(tmp.mask, cfg.mask, 4);
        memcpy(tmp.gw, cfg.gw, 4);
        memcpy(tmp.password, cfg.password, sizeof(tmp.password));
    } else {
        respond_msg(t, 404, "not found");
        return;
    }
    if (!err && cfg_validate(&tmp, &err) == 0) {
        app_stage(&tmp);
        respond_msg(t, 200, 0);
    } else {
        respond_msg(t, 200, err ? err : "invalid");
    }
}

/* Both uploads (firmware, settings file) are handled as they arrive.
 * Errors are only reported once the whole body is in, so the browser sees
 * them. */
static int upload_ok(struct tcb *t)
{
    t->hstate = H_DONE;
    if (!(t->authed & 1))
        respond_msg(t, 401, "login required");
    else if (!(t->authed & 2))
        respond_msg(t, 403, "missing X-Kojot header");
    else if (!t->clen)
        respond_msg(t, 200, "empty upload");
    else {
        fw_confirm();
        return 1;
    }
    return 0;
}

static void import_start(struct tcb *t)
{
    if (!upload_ok(t))
        return;
    imp_owner = t;
    imp_err = 0;
    imp_line = imp_vlans = 0;
    memcpy(&tmp, &cfg, sizeof(tmp));
    t->hstate = H_IMPORT;
}

static void import_line(struct tcb *t)
{
    t->line[t->llen] = 0;
    t->llen = 0;
    imp_line++;
    if (!imp_err && (imp_err = cfgtext_line(&tmp, t->line, &imp_vlans)) != 0)
        imp_errline = imp_line;
}

static void import_byte(struct tcb *t, char c)
{
    t->clen--;
    if (imp_owner == t) {
        if (c != '\n' && t->llen < sizeof(t->line) - 1)
            t->line[t->llen++] = c;
        if (c == '\n' || !t->clen)
            import_line(t);
    }
    if (t->clen)
        return;
    t->hstate = H_DONE;
    if (imp_owner != t) {
        respond_msg(t, 200, "other settings were changed meanwhile, try again");
        return;
    }
    imp_owner = 0;
    if (imp_err) {
        struct buf b;
        body_init(t, &b);
        bprintf(&b, "{\"ok\":0,\"err\":\"line %u: %s\"}", imp_errline, imp_err);
        respond_dyn(t, 200, "application/json", &b);
    } else if (cfg_validate(&tmp, &imp_err)) {
        respond_msg(t, 200, imp_err);
    } else {
        app_stage(&tmp);
        respond_msg(t, 200, 0);
    }
}

static void fw_start(struct tcb *t)
{
    if (!upload_ok(t))
        return;
    tftp_abort("replaced by an upload from the web page");
    fw_owner = t;
    fw_err = fw_begin(t->clen);
    t->hstate = H_FW;
}

static void fw_body(struct tcb *t, const uint8_t *d, uint32_t n)
{
    const char *err;

    if (fw_owner == t && !fw_err)
        fw_err = fw_data(d, n);
    t->clen -= n;
    if (t->clen)
        return;
    t->hstate = H_DONE;
    if (fw_owner != t) {
        respond_msg(t, 200, "another upload was started");
        return;
    }
    err = fw_err ? fw_err : fw_end();
    fw_owner = 0;
    fw_err = 0;
    if (err) {
        printf("firmware upload failed: %s\n", err);
        respond_msg(t, 200, err);
    } else {
        respond_msg(t, 200, 0);
        app_schedule(APP_REBOOT);
    }
}

static void handle_line(struct tcb *t)
{
    char *l = t->line;
    const char *v;

    t->line[t->llen] = 0;
    if (t->llen && l[t->llen - 1] == '\r')
        l[t->llen - 1] = 0;
    t->llen = 0;

    if (t->hstate == H_LINE) {
        int i = 0;
        if (!l[0])
            return;                        /* tolerate a leading blank line */
        if (strprefix(l, "GET ")) { t->method = M_GET; l += 4; }
        else if (strprefix(l, "POST ")) { t->method = M_POST; l += 5; }
        else { t->method = M_OTHER; l = (char *)""; }
        while (*l && *l != ' ' && *l != '?' && i < (int)sizeof(t->path) - 1)
            t->path[i++] = *l++;
        t->path[i] = 0;
        t->hstate = H_HEAD;
        return;
    }
    /* headers */
    if (!l[0]) {
        if (t->method == M_POST && streq(t->path, "/api/firmware")) {
            fw_start(t);
            return;
        }
        if (t->method == M_POST && streq(t->path, "/api/import")) {
            import_start(t);
            return;
        }
        if (t->method == M_POST && t->clen) {
            if (t->clen >= TCP_BUF - 1) {
                respond_msg(t, 413, "request too large");
                t->hstate = H_DONE;
                return;
            }
            t->hstate = H_BODY;
            return;
        }
        t->hstate = H_DONE;
        dispatch(t);
        return;
    }
    if ((v = hdr_match(l, "content-length:")) != 0)
        t->clen = num(v);
    else if ((v = hdr_match(l, "authorization:")) != 0 && strprefix(v, "Basic "))
        t->authed |= auth_ok(v + 6) ? 1 : 0;
    else if ((v = hdr_match(l, "x-kojot:")) != 0)
        t->authed |= 2;
}

void http_input(struct tcb *t, const uint8_t *d, uint16_t len)
{
    while (len && t->hstate != H_DONE) {
        if (t->hstate == H_FW) {
            uint32_t n = len < t->clen ? len : t->clen;
            fw_body(t, d, n);
            d += n;
            len = (uint16_t)(len - n);
            continue;
        }
        if (t->hstate == H_IMPORT) {
            import_byte(t, (char)*d++);
            len--;
            continue;
        }
        if (t->hstate == H_BODY) {
            uint16_t n = (uint16_t)(t->clen - t->blen);
            if (n > len) n = len;
            memcpy(t->buf + t->blen, d, n);
            t->blen = (uint16_t)(t->blen + n);
            d += n;
            len = (uint16_t)(len - n);
            if (t->blen == t->clen) {
                t->hstate = H_DONE;
                dispatch(t);
            }
            continue;
        }
        if (*d == '\n') {
            handle_line(t);
        } else if (t->llen < sizeof(t->line) - 1) {
            t->line[t->llen++] = (char)*d;
        }
        d++;
        len--;
    }
}
