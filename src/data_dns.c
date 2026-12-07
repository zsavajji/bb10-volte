#include "data_dns.h"
#include "platform_paths.h"
#include "platform_log.h"
#include "platform_file.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifndef MOBILE_DNS_IFACE_DIR
#define MOBILE_DNS_IFACE_DIR "/pps/services/networking/interfaces"
#endif
#ifndef MOBILE_DNS_CONTROL_PATH
#define MOBILE_DNS_CONTROL_PATH "/pps/services/networking/control"
#endif

#define SEND_GAP_SEC 10       /* between two net_dyn writes */
#define REFUSED_GAP_SEC 300   /* once the same write was sent REFUSED_TRIES times without effect */
#define REFUSED_TRIES 3

typedef char dns_pair_t[2][16];

static struct
{
    int loaded;
    char mode[16];     /* carrier | google | cloudflare | manual */
    dns_pair_t manual;
    dns_pair_t carrier; /* the carrier's own servers, from dns-carrier */
    dns_pair_t ours;    /* last pair of ours seen live on the internet interface */
    dns_pair_t sent;    /* last pair written to net_pps */
    time_t sent_at;
    int tries;          /* writes of sent in a row that have not shown up live */
    int msg_id;
} g_dns;

/* --- pure helpers --- */

int data_dns_valid_ipv4(const char *s)
{
    unsigned long all = 0;
    int part;

    if (!s)
        return 0;
    for (part = 0; part < 4; part++)
    {
        int digits = 0, value = 0;

        if (part && *s++ != '.')
            return 0;
        while (isdigit((unsigned char)*s))
        {
            if (++digits > 3)
                return 0;
            value = value * 10 + (*s++ - '0');
        }
        if (digits == 0 || value > 255 || (digits > 1 && s[-digits] == '0'))
            return 0;
        all = all << 8 | (unsigned long)value;
    }
    return *s == '\0' && all != 0 && all != 0xffffffffUL;
}

/* "a" or "a,b", both valid. Count, or -1 (out empty). */
static int parse_pair(const char *s, dns_pair_t out)
{
    const char *comma = strchr(s, ',');
    size_t n = comma ? (size_t)(comma - s) : strlen(s);

    out[0][0] = out[1][0] = '\0';
    if (n == 0 || n > 15)
        return -1;
    memcpy(out[0], s, n);
    out[0][n] = '\0';
    if (!data_dns_valid_ipv4(out[0]))
        goto bad;
    if (!comma)
        return 1;
    if (strlen(comma + 1) > 15 || !data_dns_valid_ipv4(comma + 1))
        goto bad;
    snprintf(out[1], sizeof(out[1]), "%s", comma + 1);
    return 2;
bad:
    out[0][0] = '\0';
    return -1;
}

/* The value after key on a line that starts with key, or NULL. */
static const char *line_value(const char *text, const char *key)
{
    size_t n = strlen(key);

    while (text && *text)
    {
        if (strncmp(text, key, n) == 0)
            return text + n;
        text = strchr(text, '\n');
        if (text)
            text++;
    }
    return NULL;
}

int data_dns_parse_nameservers(const char *pps_text, char out[2][16])
{
    const char *p = pps_text ? line_value(pps_text, "nameservers:json:") : NULL;
    const char *eol;
    int count = 0;

    out[0][0] = out[1][0] = '\0';
    if (!p)
        return 0;
    eol = p + strcspn(p, "\n");

    while (count < 2)
    {
        const char *q = memchr(p, '"', (size_t)(eol - p));
        const char *end = q ? memchr(q + 1, '"', (size_t)(eol - q - 1)) : NULL;
        size_t n;

        if (!end)
            break;
        n = (size_t)(end - q - 1);
        if (n < sizeof(out[0]))
        {
            memcpy(out[count], q + 1, n);
            out[count][n] = '\0';
            if (data_dns_valid_ipv4(out[count]))
                count++;
            else
                out[count][0] = '\0';
        }
        p = end + 1;
    }
    return count;
}

/* dhclient_pid must be there: net_pps's net_dyn_pre_check (FUN_0001d6fc in the Classic's net_pps)
   reads it into an uninitialised double and refuses the message unless it is 0 or the
   interface's running DHCP client. Without it the check passed on the Q20 by luck and failed on
   the Classic with pid 2147483647 (2026-11-28). Only that check reads the field. */
#define NET_DYN_HEAD "msg::net_dyn\nid::%d\ndat:json:[\"%s\",{\"type\":\"cellular\",\"manual\":\"yes\"," \
                     "\"manual6\":\"off\",\"dhclient_pid\":0,\"nameservers\":["

int data_dns_build_msg(char *out, size_t n, int id, const char *ifname, const char *a,
                         const char *b)
{
    int len;

    if (!out || !ifname || strncmp(ifname, "msm", 3) != 0 || !isdigit((unsigned char)ifname[3]) ||
        ifname[4] || !data_dns_valid_ipv4(a) || (b && b[0] && !data_dns_valid_ipv4(b)))
        return -1;
    /* manual:yes keeps net_pps from starting a DHCP client, which manual:no may do. */
    if (b && b[0])
        len = snprintf(out, n, NET_DYN_HEAD "\"%s\",\"%s\"]}]\n", id, ifname, a, b);
    else
        len = snprintf(out, n, NET_DYN_HEAD "\"%s\"]}]\n", id, ifname, a);
    return len < 0 || (size_t)len >= n ? -1 : len;
}

int data_dns_parse_setting(const char *spec, char *mode, size_t mode_n, char *a, size_t a_n,
                             char *b, size_t b_n)
{
    dns_pair_t pair = {"", ""};
    const char *m;

    if (!spec || !mode || !a || !b)
        return -1;
    if (strncmp(spec, "manual,", 7) == 0)
    {
        if (parse_pair(spec + 7, pair) < 1)
            return -1;
        m = "manual";
    }
    else if (strcmp(spec, "carrier") == 0 || strcmp(spec, "google") == 0 ||
             strcmp(spec, "cloudflare") == 0)
        m = spec;
    else
        return -1;

    if (strlen(m) >= mode_n || strlen(pair[0]) >= a_n || strlen(pair[1]) >= b_n)
        return -1;
    snprintf(mode, mode_n, "%s", m);
    snprintf(a, a_n, "%s", pair[0]);
    snprintf(b, b_n, "%s", pair[1]);
    return 0;
}

const char *data_dns_preset(const char *mode, const char **a, const char **b)
{
    *a = *b = NULL;
    if (mode && strcmp(mode, "google") == 0)
    {
        *a = "8.8.8.8";
        *b = "8.8.4.4";
    }
    else if (mode && strcmp(mode, "cloudflare") == 0)
    {
        *a = "1.1.1.1";
        *b = "1.0.0.1";
    }
    return *a;
}

/* 1 when text has a line that is exactly key. */
static int has_line(const char *text, const char *key)
{
    const char *p = line_value(text, key);
    return p && (*p == '\n' || *p == '\0');
}

int data_inet_iface(char *name, size_t name_n, char *text, size_t text_n)
{
    char path[600];
    int i;

    for (i = 0; i < 5; i++)
    {
        snprintf(path, sizeof(path), "%s/msm%d", MOBILE_DNS_IFACE_DIR, i);
        if (read_file(path, text, text_n) >= 0 && has_line(text, "type::cellular") &&
            has_line(text, "connected:b:true"))
        {
            snprintf(name, name_n, "msm%d", i);
            return 1;
        }
    }
    name[0] = '\0';
    text[0] = '\0';
    return 0;
}

/* --- daemon side --- */

static time_t now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec;
}

static int same(dns_pair_t p, dns_pair_t q)
{
    return strcmp(p[0], q[0]) == 0 && strcmp(p[1], q[1]) == 0;
}

static void join(char *out, size_t n, dns_pair_t p)
{
    snprintf(out, n, "%s%s%s", p[0], p[1][0] ? "," : "", p[1]);
}

static void data_file(char *out, size_t n, const char *name)
{
    snprintf(out, n, "%s/%s", g_data_path, name);
}

/* The servers the mode wants on the internet interface; 0 for carrier. */
static int wanted(dns_pair_t out)
{
    const char *a, *b;

    out[0][0] = out[1][0] = '\0';
    if (strcmp(g_dns.mode, "manual") == 0)
    {
        memcpy(out, g_dns.manual, sizeof(dns_pair_t));
        return 1;
    }
    if (!data_dns_preset(g_dns.mode, &a, &b))
        return 0;
    snprintf(out[0], sizeof(out[0]), "%s", a);
    snprintf(out[1], sizeof(out[1]), "%s", b);
    return 1;
}

static void load(void)
{
    char path[600], buf[128];
    char a[16], b[16];

    if (g_dns.loaded)
        return;
    g_dns.loaded = 1;
    snprintf(g_dns.mode, sizeof(g_dns.mode), "carrier");

    data_file(path, sizeof(path), "dns-mode");
    if (read_file(path, buf, sizeof(buf)) >= 0)
    {
        buf[strcspn(buf, " \t\r\n")] = '\0';
        if (data_dns_parse_setting(buf, g_dns.mode, sizeof(g_dns.mode), a, sizeof(a), b,
                                     sizeof(b)) == 0)
        {
            snprintf(g_dns.manual[0], sizeof(g_dns.manual[0]), "%s", a);
            snprintf(g_dns.manual[1], sizeof(g_dns.manual[1]), "%s", b);
        }
        else
            snprintf(g_dns.mode, sizeof(g_dns.mode), "carrier");
    }

    data_file(path, sizeof(path), "dns-carrier");
    if (read_file(path, buf, sizeof(buf)) >= 0)
    {
        buf[strcspn(buf, " \t\r\n")] = '\0';
        parse_pair(buf, g_dns.carrier);
    }

    /* A run before this one applied the stored override: seen live before our first check (the
       app switching to carrier at once), it is still not the carrier's.
       ponytail: in carrier mode a restore still pending from that run is forgotten; persist the
       applied pair if that ever shows up. */
    wanted(g_dns.ours);
}

/* A pair we put on the interface, as opposed to one net_pps learned from the carrier. */
static int is_ours(dns_pair_t p)
{
    return p[0][0] && (same(p, g_dns.ours) || same(p, g_dns.sent));
}

static int send_pair(const char *ifname, dns_pair_t p)
{
    char msg[256];
    time_t now = now_sec();

    if (!same(p, g_dns.sent))
        g_dns.tries = 0;
    if (g_dns.sent[0][0] &&
        now - g_dns.sent_at < (g_dns.tries >= REFUSED_TRIES ? REFUSED_GAP_SEC : SEND_GAP_SEC))
        return 0;
    if (data_dns_build_msg(msg, sizeof(msg), ++g_dns.msg_id, ifname, p[0], p[1]) < 0)
        return 0;

    memcpy(g_dns.sent, p, sizeof(dns_pair_t));
    g_dns.sent_at = now;
    g_dns.tries++;
    if (append_file(MOBILE_DNS_CONTROL_PATH, msg) != 0)
    {
        log_msg("[BBE] DNS: net_pps control write failed");
        return 0;
    }
    return 1;
}

void data_dns_check(void)
{
    char text[8192], path[600], line[40], ifname[8];
    dns_pair_t cur, want;

    load();
    if (!data_inet_iface(ifname, sizeof(ifname), text, sizeof(text)))
        return;
    /* No IPv4 server at all (an IPv6-only APN, or DNS lost): IPv4 servers of ours could only
       make it worse. */
    if (data_dns_parse_nameservers(text, cur) == 0)
        return;

    if (!wanted(want))
    {
        if (!g_dns.carrier[0][0] || same(cur, g_dns.carrier))
        {
            g_dns.tries = 0;
            return;
        }
        /* Anything else not of ours is the carrier's own, new servers: leave them. */
        if (is_ours(cur) && send_pair(ifname, g_dns.carrier))
            log_msg("[BBE] DNS: carrier restored on %s", ifname);
        return;
    }

    if (same(cur, want))
    {
        memcpy(g_dns.ours, want, sizeof(dns_pair_t));
        g_dns.tries = 0;
        return;
    }

    /* net_pps learned these from the carrier (first run, reconnect, radio cycle). */
    if (!is_ours(cur) && !same(cur, g_dns.carrier))
    {
        memcpy(g_dns.carrier, cur, sizeof(dns_pair_t));
        join(line, sizeof(line), cur);
        strcat(line, "\n");
        data_file(path, sizeof(path), "dns-carrier");
        if (write_file(path, line, 0644) != 0)
            log_msg("[BBE] DNS: could not save the carrier servers");
    }
    if (send_pair(ifname, want))
        log_msg("[BBE] DNS: %s applied on %s", g_dns.mode, ifname);
}

void data_dns_status(char *mode, size_t mode_n, char *servers, size_t servers_n, char *active,
                       size_t active_n)
{
    char text[8192], ifname[8];
    dns_pair_t p;

    load();
    snprintf(mode, mode_n, "%s", g_dns.mode);
    wanted(p);
    join(servers, servers_n, p);
    data_inet_iface(ifname, sizeof(ifname), text, sizeof(text));
    data_dns_parse_nameservers(text, p);
    join(active, active_n, p);
}

int data_dns_set(const char *spec)
{
    char mode[16], a[16], b[16], path[600], line[64];

    if (data_dns_parse_setting(spec, mode, sizeof(mode), a, sizeof(a), b, sizeof(b)) != 0)
        return -1;
    load();
    snprintf(line, sizeof(line), "%s\n", spec);
    data_file(path, sizeof(path), "dns-mode");
    if (write_file(path, line, 0644) != 0)
    {
        log_msg("[BBE] DNS: could not save dns-mode");
        return -2;
    }

    snprintf(g_dns.mode, sizeof(g_dns.mode), "%s", mode);
    snprintf(g_dns.manual[0], sizeof(g_dns.manual[0]), "%s", a);
    snprintf(g_dns.manual[1], sizeof(g_dns.manual[1]), "%s", b);
    g_dns.tries = 0; /* the user asked again: a refused write gets its 3 quick tries back */
    log_msg("[BBE] DNS: mode %s", mode);
    data_dns_check();
    return 0;
}
