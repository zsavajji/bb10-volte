/* Run with `make test`. Builds data_dns.c against fake PPS files in a temp dir and a fake clock. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_LOG_H
#define LOG_VERBOSE(...) ((void)0)
void log_msg(const char *fmt, ...);

static char g_iface_dir[600], g_iface[600], g_control[600];
static const char *g_expect_if = "msm0"; /* the only interface a net_dyn may name */
#define MOBILE_DNS_IFACE_DIR g_iface_dir
#define MOBILE_DNS_CONTROL_PATH g_control

static time_t g_now = 100000;
static int fake_clock(struct timespec *ts)
{
    ts->tv_sec = g_now;
    ts->tv_nsec = 0;
    return 0;
}
#define clock_gettime(id, ts) fake_clock(ts)

#include "../src/data_dns.c"

#undef clock_gettime

#include "../src/platform_file.c"

char g_data_path[512];
static char g_last_log[160];

void log_msg(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(g_last_log, sizeof(g_last_log), fmt, args);
    va_end(args);
}

/* What net_pps publishes for msm0. servers is the inside of the JSON array, NULL for no line. */
static void set_iface(int connected, const char *servers)
{
    char text[512];
    int n = snprintf(text, sizeof(text), "@msm0\nip4_ok:b:true\nconnected:b:%s\n",
                     connected ? "true" : "false");
    if (servers)
        n += snprintf(text + n, sizeof(text) - (size_t)n, "nameservers:json:[%s]\n", servers);
    snprintf(text + n, sizeof(text) - (size_t)n, "type::cellular\n");
    assert(write_file(g_iface, text, 0644) == 0);
}

static int g_sent_count;
static char g_sent_msg[512];

/* Takes the messages written to the control object since the last call. net_pps accepts them
   when accept is set: msm0 then lists the servers of the last one. */
static int take_sent(int accept)
{
    char buf[4096];
    int count = 0;
    const char *p;

    g_sent_msg[0] = '\0';
    if (read_file(g_control, buf, sizeof(buf)) < 0)
        return 0;
    unlink(g_control);
    for (p = buf; (p = strstr(p, "msg::net_dyn\n")); p++)
        count++;
    /* Only ever the internet APN's interface. */
    for (p = buf; (p = strstr(p, "dat:json:[\"")); p++)
        assert(strncmp(p + 11, g_expect_if, 4) == 0 && p[15] == '"');
    snprintf(g_sent_msg, sizeof(g_sent_msg), "%s", buf);
    if (accept && count)
    {
        char servers[64];
        const char *s = strstr(g_sent_msg, "\"nameservers\":[");
        size_t n;
        assert(s);
        s += strlen("\"nameservers\":[");
        n = strcspn(s, "]");
        memcpy(servers, s, n);
        servers[n] = '\0';
        set_iface(1, servers);
    }
    g_sent_count += count;
    return count;
}

static void read_data(const char *name, char *out, size_t n)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/%s", g_data_path, name);
    if (read_file(path, out, n) < 0)
        out[0] = '\0';
}

/* A new daemon: nothing in memory, everything from the data folder. */
static void restart_daemon(void)
{
    memset(&g_dns, 0, sizeof(g_dns));
}

/* Runs the monitor loop for secs seconds, one check every 5 s; returns the writes. */
static int run_for(int secs, int accept)
{
    int writes = 0;
    for (int t = 0; t < secs; t += 5)
    {
        g_now += 5;
        mobile_dns_check();
        writes += take_sent(accept);
    }
    return writes;
}

static void test_valid_ipv4(void)
{
    assert(mobile_dns_valid_ipv4("1.2.3.4"));
    assert(mobile_dns_valid_ipv4("8.8.8.8"));
    assert(mobile_dns_valid_ipv4("10.0.0.0"));
    assert(mobile_dns_valid_ipv4("0.1.2.3"));
    assert(mobile_dns_valid_ipv4("255.255.255.254"));
    assert(mobile_dns_valid_ipv4("192.168.100.200"));

    assert(!mobile_dns_valid_ipv4(NULL));
    assert(!mobile_dns_valid_ipv4(""));
    assert(!mobile_dns_valid_ipv4("0.0.0.0"));
    assert(!mobile_dns_valid_ipv4("255.255.255.255"));
    assert(!mobile_dns_valid_ipv4("256.1.1.1"));
    assert(!mobile_dns_valid_ipv4("1.2.3.256"));
    assert(!mobile_dns_valid_ipv4("1.2.3"));
    assert(!mobile_dns_valid_ipv4("1.2.3.4.5"));
    assert(!mobile_dns_valid_ipv4("1..3.4"));
    assert(!mobile_dns_valid_ipv4("1.2.3."));
    assert(!mobile_dns_valid_ipv4(".1.2.3"));
    assert(!mobile_dns_valid_ipv4("01.2.3.4"));
    assert(!mobile_dns_valid_ipv4("1.2.3.00"));
    assert(!mobile_dns_valid_ipv4("1234.1.1.1"));
    assert(!mobile_dns_valid_ipv4("0001.1.1.1"));
    assert(!mobile_dns_valid_ipv4(" 1.2.3.4"));
    assert(!mobile_dns_valid_ipv4("1.2.3.4 "));
    assert(!mobile_dns_valid_ipv4("1.2.3.4\n"));
    assert(!mobile_dns_valid_ipv4("+1.2.3.4"));
    assert(!mobile_dns_valid_ipv4("1.2.3.4a"));
    assert(!mobile_dns_valid_ipv4("1.2.3.-4"));
    assert(!mobile_dns_valid_ipv4("1.2.3.4,5.6.7.8"));
    assert(!mobile_dns_valid_ipv4("::1"));
    assert(!mobile_dns_valid_ipv4("1.2.3.4\"]}]"));
}

static void test_parse_nameservers(void)
{
    char out[2][16];

    assert(mobile_dns_parse_nameservers("@msm0\nconnected:b:true\n"
                                        "nameservers:json:[\"10.1.2.3\",\"10.1.2.4\"]\ntype::cellular\n",
                                        out) == 2);
    assert(strcmp(out[0], "10.1.2.3") == 0 && strcmp(out[1], "10.1.2.4") == 0);

    /* IPv6 skipped, at most two, no trailing newline. */
    assert(mobile_dns_parse_nameservers("nameservers:json:[\"2a01::1\",\"10.0.0.1\",\"10.0.0.2\","
                                        "\"10.0.0.3\"]",
                                        out) == 2);
    assert(strcmp(out[0], "10.0.0.1") == 0 && strcmp(out[1], "10.0.0.2") == 0);

    assert(mobile_dns_parse_nameservers("nameservers:json:[\"10.0.0.1\"]\n", out) == 1);
    assert(strcmp(out[0], "10.0.0.1") == 0 && out[1][0] == '\0');

    /* Only IPv6 (an IPv6-only APN), an empty list, no line, another attribute. */
    assert(mobile_dns_parse_nameservers("nameservers:json:[\"2a01::1\",\"2a01::2\"]\n", out) == 0);
    assert(out[0][0] == '\0' && out[1][0] == '\0');
    assert(mobile_dns_parse_nameservers("nameservers:json:[]\n", out) == 0);
    assert(mobile_dns_parse_nameservers("@msm0\nconnected:b:true\n", out) == 0);
    assert(mobile_dns_parse_nameservers("ip6_nameservers:json:[\"10.0.0.1\"]\n", out) == 0);
    assert(mobile_dns_parse_nameservers("", out) == 0);
    assert(mobile_dns_parse_nameservers(NULL, out) == 0);

    /* The list ends at its line: the next line's quotes are not servers. */
    assert(mobile_dns_parse_nameservers("nameservers:json:[\"10.0.0.1\n\"10.0.0.2\"]\n", out) == 0);
    assert(mobile_dns_parse_nameservers("nameservers:json:[\"bogus\",\"10.0.0.9\"]\n", out) == 1);
    assert(strcmp(out[0], "10.0.0.9") == 0);
}

static void test_build_msg(void)
{
    char out[256];
    const char *two = "msg::net_dyn\nid::7\ndat:json:[\"msm0\",{\"type\":\"cellular\",\"manual\":\"yes\","
                      "\"manual6\":\"off\",\"dhclient_pid\":0,\"nameservers\":[\"1.1.1.1\",\"1.0.0.1\"]}]\n";
    const char *one = "msg::net_dyn\nid::8\ndat:json:[\"msm0\",{\"type\":\"cellular\",\"manual\":\"yes\","
                      "\"manual6\":\"off\",\"dhclient_pid\":0,\"nameservers\":[\"9.9.9.9\"]}]\n";

    assert(mobile_dns_build_msg(out, sizeof(out), 7, "msm0", "1.1.1.1", "1.0.0.1") == (int)strlen(two));
    assert(strcmp(out, two) == 0);
    assert(mobile_dns_build_msg(out, sizeof(out), 8, "msm0", "9.9.9.9", NULL) == (int)strlen(one));
    assert(strcmp(out, one) == 0);
    assert(mobile_dns_build_msg(out, sizeof(out), 8, "msm0", "9.9.9.9", "") == (int)strlen(one));
    assert(strcmp(out, one) == 0);
    assert(mobile_dns_build_msg(out, sizeof(out), 8, "msm1", "9.9.9.9", "") > 0);
    assert(strstr(out, "dat:json:[\"msm1\",{"));

    assert(mobile_dns_build_msg(out, sizeof(out), 1, "msm0", "1.1.1.1\"]", NULL) == -1);
    assert(mobile_dns_build_msg(out, sizeof(out), 1, "msm0", NULL, NULL) == -1);
    assert(mobile_dns_build_msg(out, sizeof(out), 1, "msm0", "1.1.1.1", "x") == -1);
    assert(mobile_dns_build_msg(out, 40, 1, "msm0", "1.1.1.1", "1.0.0.1") == -1);
    /* Only an msmN name goes into the JSON. */
    assert(mobile_dns_build_msg(out, sizeof(out), 1, NULL, "1.1.1.1", NULL) == -1);
    assert(mobile_dns_build_msg(out, sizeof(out), 1, "bcm0", "1.1.1.1", NULL) == -1);
    assert(mobile_dns_build_msg(out, sizeof(out), 1, "msm10", "1.1.1.1", NULL) == -1);
    assert(mobile_dns_build_msg(out, sizeof(out), 1, "msm\"", "1.1.1.1", NULL) == -1);
}

static void test_parse_setting(void)
{
    char mode[16], a[16], b[16];

    assert(mobile_dns_parse_setting("carrier", mode, sizeof(mode), a, sizeof(a), b, sizeof(b)) == 0);
    assert(strcmp(mode, "carrier") == 0 && a[0] == '\0' && b[0] == '\0');
    assert(mobile_dns_parse_setting("google", mode, sizeof(mode), a, sizeof(a), b, sizeof(b)) == 0);
    assert(strcmp(mode, "google") == 0 && a[0] == '\0');
    assert(mobile_dns_parse_setting("cloudflare", mode, sizeof(mode), a, sizeof(a), b, sizeof(b)) == 0);
    assert(strcmp(mode, "cloudflare") == 0);
    assert(mobile_dns_parse_setting("manual,1.2.3.4", mode, sizeof(mode), a, sizeof(a), b, sizeof(b)) == 0);
    assert(strcmp(mode, "manual") == 0 && strcmp(a, "1.2.3.4") == 0 && b[0] == '\0');
    assert(mobile_dns_parse_setting("manual,1.2.3.4,5.6.7.8", mode, sizeof(mode), a, sizeof(a), b,
                                    sizeof(b)) == 0);
    assert(strcmp(a, "1.2.3.4") == 0 && strcmp(b, "5.6.7.8") == 0);

    const char *bad[] = {"", "Google", "CARRIER", "google ", "manual", "manual,", "manual,,1.2.3.4",
                         "manual,1.2.3.4,", "manual,1.2.3.4,5.6.7.8,9.9.9.9", "manual,0.0.0.0",
                         "manual,1.2.3.4,255.255.255.255", "manual,300.1.1.1", "manual, 1.2.3.4",
                         "manual;1.2.3.4", "Manual,1.2.3.4", "opendns", "dns:google",
                         "manual,1.2.3.4,5.6.7.8\n"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        assert(mobile_dns_parse_setting(bad[i], mode, sizeof(mode), a, sizeof(a), b, sizeof(b)) == -1);
    assert(mobile_dns_parse_setting(NULL, mode, sizeof(mode), a, sizeof(a), b, sizeof(b)) == -1);
    assert(mobile_dns_parse_setting("cloudflare", mode, 8, a, sizeof(a), b, sizeof(b)) == -1);
    assert(mobile_dns_parse_setting("manual,1.2.3.4", mode, sizeof(mode), a, 4, b, sizeof(b)) == -1);
}

static void test_preset(void)
{
    const char *a, *b;

    assert(strcmp(mobile_dns_preset("google", &a, &b), "8.8.8.8") == 0);
    assert(strcmp(a, "8.8.8.8") == 0 && strcmp(b, "8.8.4.4") == 0);
    assert(strcmp(mobile_dns_preset("cloudflare", &a, &b), "1.1.1.1") == 0);
    assert(strcmp(a, "1.1.1.1") == 0 && strcmp(b, "1.0.0.1") == 0);
    assert(mobile_dns_preset("carrier", &a, &b) == NULL && a == NULL && b == NULL);
    assert(mobile_dns_preset("manual", &a, &b) == NULL);
    assert(mobile_dns_preset(NULL, &a, &b) == NULL);
}

static void test_check(void)
{
    char buf[256], mode[16], servers[40], active[40];

    /* Nothing chosen yet: carrier, never a write. */
    set_iface(1, "\"10.0.0.1\",\"10.0.0.2\"");
    assert(run_for(30, 1) == 0);
    mobile_dns_status(mode, sizeof(mode), servers, sizeof(servers), active, sizeof(active));
    assert(strcmp(mode, "carrier") == 0 && servers[0] == '\0' && strcmp(active, "10.0.0.1,10.0.0.2") == 0);

    /* Chosen while msm0 is down: saved, nothing sent, carrier pair not learned. */
    set_iface(0, "\"10.0.0.1\",\"10.0.0.2\"");
    assert(mobile_dns_set("google") == 0);
    read_data("dns-mode", buf, sizeof(buf));
    assert(strcmp(buf, "google\n") == 0);
    assert(take_sent(1) == 0);
    assert(run_for(30, 1) == 0);
    read_data("dns-carrier", buf, sizeof(buf));
    assert(buf[0] == '\0');

    /* msm0 comes up with the carrier's servers: they are kept, google goes on. */
    set_iface(1, "\"10.0.0.1\",\"10.0.0.2\"");
    assert(run_for(5, 1) == 1);
    assert(strstr(g_sent_msg, "[\"msm0\",{") && strstr(g_sent_msg, "[\"8.8.8.8\",\"8.8.4.4\"]"));
    assert(strstr(g_sent_msg, "\"manual\":\"yes\""));
    assert(strcmp(g_last_log, "[BBE] DNS: google applied on msm0") == 0);
    read_data("dns-carrier", buf, sizeof(buf));
    assert(strcmp(buf, "10.0.0.1,10.0.0.2\n") == 0);

    /* Applied: nothing more to do. */
    assert(run_for(120, 1) == 0);
    mobile_dns_status(mode, sizeof(mode), servers, sizeof(servers), active, sizeof(active));
    assert(strcmp(mode, "google") == 0 && strcmp(servers, "8.8.8.8,8.8.4.4") == 0 &&
           strcmp(active, "8.8.8.8,8.8.4.4") == 0);

    /* A reconnect brings the carrier's servers back (a new pair): reapplied, the new pair kept. */
    set_iface(1, "\"10.9.9.1\"");
    assert(run_for(5, 1) == 1);
    read_data("dns-carrier", buf, sizeof(buf));
    assert(strcmp(buf, "10.9.9.1\n") == 0);
    assert(run_for(60, 1) == 0);

    /* Back to carrier: its pair is restored once. */
    g_now += 30;
    assert(mobile_dns_set("carrier") == 0);
    assert(take_sent(1) == 1);
    assert(strstr(g_sent_msg, "\"nameservers\":[\"10.9.9.1\"]"));
    assert(strcmp(g_last_log, "[BBE] DNS: carrier restored on msm0") == 0);
    assert(run_for(120, 1) == 0);

    /* In carrier mode new carrier servers are left alone. */
    set_iface(1, "\"10.7.7.7\",\"10.7.7.8\"");
    assert(run_for(60, 1) == 0);

    /* Rate limit: two choices within 10 s write once; the second follows after the gap. */
    g_now += 30;
    assert(mobile_dns_set("cloudflare") == 0);
    assert(take_sent(1) == 1 && strstr(g_sent_msg, "\"1.1.1.1\",\"1.0.0.1\""));
    read_data("dns-carrier", buf, sizeof(buf));
    assert(strcmp(buf, "10.7.7.7,10.7.7.8\n") == 0);
    g_now += 2;
    assert(mobile_dns_set("manual,9.9.9.9,149.112.112.112") == 0);
    assert(take_sent(1) == 0);
    g_now += 3;
    mobile_dns_check();
    assert(take_sent(1) == 0);
    g_now += 5;
    mobile_dns_check();
    assert(take_sent(1) == 1 && strstr(g_sent_msg, "\"9.9.9.9\",\"149.112.112.112\""));
    assert(strcmp(g_last_log, "[BBE] DNS: manual applied on msm0") == 0);
    /* cloudflare was ours: the carrier pair stays. */
    read_data("dns-carrier", buf, sizeof(buf));
    assert(strcmp(buf, "10.7.7.7,10.7.7.8\n") == 0);
    mobile_dns_status(mode, sizeof(mode), servers, sizeof(servers), active, sizeof(active));
    assert(strcmp(mode, "manual") == 0 && strcmp(servers, "9.9.9.9,149.112.112.112") == 0);

    /* Invalid settings change nothing. */
    assert(mobile_dns_set("manual,300.1.1.1") == -1);
    assert(mobile_dns_set("manual") == -1);
    assert(mobile_dns_set("quad9") == -1);
    assert(mobile_dns_set(NULL) == -1);
    read_data("dns-mode", buf, sizeof(buf));
    assert(strcmp(buf, "manual,9.9.9.9,149.112.112.112\n") == 0);
    assert(run_for(30, 1) == 0);

    /* A net_pps that ignores us: 3 writes 10 s apart, then one per 5 minutes; what it keeps
       showing (our earlier manual pair) is not taken for the carrier's. */
    g_now += 30;
    assert(mobile_dns_set("manual,9.9.9.9") == 0);
    assert(take_sent(0) == 1);
    assert(run_for(60, 0) == 2);   /* +10 s, +20 s */
    assert(run_for(255, 0) == 0);  /* up to 295 s after the third */
    assert(run_for(10, 0) == 1);   /* 300 s */
    assert(run_for(290, 0) == 0);
    assert(run_for(10, 0) == 1);
    read_data("dns-carrier", buf, sizeof(buf));
    assert(strcmp(buf, "10.7.7.7,10.7.7.8\n") == 0);
    /* Choosing it again gets the quick tries back; net_pps takes it this time. */
    g_now += 10;
    assert(mobile_dns_set("manual,9.9.9.9") == 0);
    assert(take_sent(1) == 1);
    assert(run_for(60, 1) == 0);

    /* msm0 down: nothing, even with the carrier's servers on it. */
    set_iface(0, "\"10.0.0.1\",\"10.0.0.2\"");
    assert(run_for(60, 1) == 0);
    set_iface(1, NULL);
    assert(run_for(60, 1) == 0);
    /* No IPv4 server (IPv6-only APN): ours would only break it. */
    set_iface(1, "\"2a01:598::1\"");
    assert(run_for(60, 1) == 0);
    /* No interface object at all. */
    unlink(g_iface);
    assert(run_for(30, 1) == 0);

    /* A daemon restart with our servers still live: nothing to write, the carrier pair known. */
    set_iface(1, "\"9.9.9.9\"");
    restart_daemon();
    assert(run_for(60, 1) == 0);
    g_now += 30;
    assert(mobile_dns_set("carrier") == 0);
    assert(take_sent(1) == 1 && strstr(g_sent_msg, "\"10.7.7.7\",\"10.7.7.8\""));

    /* A restart in a manual mode while net_pps relearned the carrier's: applied again. */
    g_now += 30;
    assert(mobile_dns_set("manual,9.9.9.9") == 0);
    assert(take_sent(1) == 1);
    set_iface(1, "\"10.7.7.7\",\"10.7.7.8\"");
    restart_daemon();
    assert(run_for(5, 1) == 1 && strstr(g_sent_msg, "\"nameservers\":[\"9.9.9.9\"]"));

    /* A restart with our servers live, and carrier chosen before the first check: restored. */
    g_now += 30;
    assert(take_sent(1) == 0);
    restart_daemon();
    assert(mobile_dns_set("carrier") == 0);
    assert(take_sent(1) == 1 && strstr(g_sent_msg, "\"10.7.7.7\",\"10.7.7.8\""));

    /* A corrupt dns-mode reads as carrier. */
    snprintf(buf, sizeof(buf), "%s/dns-mode", g_data_path);
    assert(write_file(buf, "manual,999.1.1.1\n", 0644) == 0);
    restart_daemon();
    mobile_dns_status(mode, sizeof(mode), servers, sizeof(servers), active, sizeof(active));
    assert(strcmp(mode, "carrier") == 0 && servers[0] == '\0');
    assert(g_sent_count > 0);
}

/* The Classic on 2026-11-28 after an IMS restart: the ims PDN came up first and took msm0
   (cellular_system, no DNS), the internet APN is msm1. Google goes to msm1, msm0 is left alone. */
static void test_ims_on_msm0(void)
{
    char path[700], before[512], after[512], ifname[8], text[1024];
    char mode[16], servers[40], active[40];

    snprintf(path, sizeof(path), "%s/msm1", g_iface_dir);
    assert(write_file(g_iface, "@msm0\nconnected:b:true\nip_ok::yes\n"
                               "nameservers:json:[\"0.0.0.0\",\"0.0.0.0\"]\ntype::cellular_system\n", 0644) == 0);
    assert(write_file(path, "@msm1\nconnected:b:true\nip_ok::yes\n"
                            "nameservers:json:[\"91.81.133.18\",\"91.81.133.26\"]\ntype::cellular\n", 0644) == 0);
    assert(read_file(g_iface, before, sizeof(before)) > 0);

    assert(mobile_inet_iface(ifname, sizeof(ifname), text, sizeof(text)) == 1);
    assert(strcmp(ifname, "msm1") == 0 && strstr(text, "@msm1\n"));

    g_expect_if = "msm1";
    restart_daemon();
    g_now += 600;
    assert(mobile_dns_set("google") == 0);
    assert(take_sent(0) == 1 && strstr(g_sent_msg, "\"8.8.8.8\",\"8.8.4.4\""));
    assert(strstr(g_last_log, "on msm1"));
    mobile_dns_status(mode, sizeof(mode), servers, sizeof(servers), active, sizeof(active));
    assert(strcmp(active, "91.81.133.18,91.81.133.26") == 0);
    assert(read_file(g_iface, after, sizeof(after)) > 0 && strcmp(before, after) == 0);

    /* Neither connected: nothing found, nothing sent. */
    assert(write_file(path, "@msm1\nconnected:b:false\ntype::cellular\n", 0644) == 0);
    assert(mobile_inet_iface(ifname, sizeof(ifname), text, sizeof(text)) == 0 && ifname[0] == '\0');
    g_now += 600;
    mobile_dns_check();
    assert(take_sent(0) == 0);

    unlink(path);
    unlink(g_iface);
    g_expect_if = "msm0";
    restart_daemon();
}

int main(void)
{
    char dir[] = "/tmp/mobile-dns-XXXXXX";

    assert(mkdtemp(dir) != NULL);
    snprintf(g_data_path, sizeof(g_data_path), "%s", dir);
    snprintf(g_iface_dir, sizeof(g_iface_dir), "%s", dir);
    snprintf(g_iface, sizeof(g_iface), "%s/msm0", dir);
    snprintf(g_control, sizeof(g_control), "%s/control", dir);

    test_valid_ipv4();
    test_parse_nameservers();
    test_build_msg();
    test_parse_setting();
    test_preset();
    test_check();
    test_ims_on_msm0();

    char cmd[600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    assert(system(cmd) == 0);
    puts("mobile dns tests passed");
    return 0;
}
