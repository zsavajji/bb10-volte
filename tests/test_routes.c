/* Run with `make test`. Builds ims_routes.c against a fake ims-start.log and route command. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

/* The real header needs QNX's slog2. */
#define PLATFORM_PATHS_H
#define PLATFORM_LOG_H
#define RUN_PATH "/tmp/route-test"
int run_cmd_spawn(char *const argv[], const char *log_path);
void log_msg(const char *fmt, ...);
int run_cmd_capture(const char *cmd, char *out, size_t max_len);

#include <time.h>
static time_t g_now = 1000;
#define time(p) (g_now)

/* The interfaces the code sees: lo0 always holds ::1 and 127.0.0.1; g_alias_first puts an "alias0" with ::1
   ahead of it, as after a handover that moved the address. */
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
static int g_alias_first;
static const char *g_tunnel_ip;     /* ipsec2's IPv4 address, or NULL */
static int g_alias_has_tunnel_ip;   /* alias0 holds it too, and comes first */
static int fake_getifaddrs(struct ifaddrs **out)
{
    static struct sockaddr_in6 six;
    static struct sockaddr_in four;
    static struct ifaddrs alias, lo6, lo4;
    six.sin6_family = AF_INET6;
    inet_pton(AF_INET6, "::1", &six.sin6_addr);
    four.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &four.sin_addr);
    alias = (struct ifaddrs){.ifa_next = &lo6, .ifa_name = "alias0", .ifa_addr = (struct sockaddr *)&six};
    lo6 = (struct ifaddrs){.ifa_next = &lo4, .ifa_name = "lo0", .ifa_addr = (struct sockaddr *)&six};
    lo4 = (struct ifaddrs){.ifa_name = "lo0", .ifa_addr = (struct sockaddr *)&four};
    static struct sockaddr_in tun;
    static struct ifaddrs ipsec, alias4;
    *out = g_alias_first ? &alias : &lo6;
    if (g_tunnel_ip)
    {
        tun.sin_family = AF_INET;
        inet_pton(AF_INET, g_tunnel_ip, &tun.sin_addr);
        ipsec = (struct ifaddrs){.ifa_next = *out, .ifa_name = "ipsec2", .ifa_flags = IFF_UP, .ifa_addr = (struct sockaddr *)&tun};
        alias4 = (struct ifaddrs){.ifa_next = &ipsec, .ifa_name = "alias0", .ifa_flags = IFF_UP, .ifa_addr = (struct sockaddr *)&tun};
        *out = g_alias_has_tunnel_ip ? &alias4 : &ipsec;
    }
    return 0;
}
static void fake_freeifaddrs(struct ifaddrs *list) { (void)list; }
#define getifaddrs fake_getifaddrs
#define freeifaddrs fake_freeifaddrs

#include "../src/ims_routes.c"

static char g_calls[16][128];
static int g_ncalls;
static int g_route_exists; /* "route add" fails, as for a route that is there */
static int g_registered;
static const char *g_netstat = "";
static int g_netstat_runs;

int ims_status_registered(void) { return g_registered; }

int run_cmd_capture(const char *cmd, char *out, size_t max_len)
{
    assert(strncmp(cmd, "netstat -an", 11) == 0);
    g_netstat_runs++;
    return snprintf(out, max_len, "%s", g_netstat);
}

int run_cmd_spawn(char *const argv[], const char *log_path)
{
    (void)log_path;
    char *out = g_calls[g_ncalls++];
    out[0] = '\0';
    for (int i = 0; argv[i]; i++)
        snprintf(out + strlen(out), 128 - strlen(out), "%s%s", i ? " " : "", argv[i]);
    return g_route_exists && strcmp(argv[1], "add") == 0;
}

void log_msg(const char *fmt, ...)
{
    (void)fmt;
}

/* The sockets of a Beeline phone registered over the tunnel (2026-12-19). */
#define SOCKETS \
    "tcp        0      0  203.0.113.129.50002    10.9.9.9.9900          FIN_WAIT_1 \n" \
    "tcp        0      0  192.168.1.5.50004    10.8.8.8.9900          ESTABLISHED\n" \
    "tcp        0      0  203.0.113.129.50005    *.*                    LISTEN     \n" \
    "udp        0      0  203.0.113.129.50004    10.7.7.7.9900                  \n"
#define CONNECTED "tcp        0      0  203.0.113.129.50004    192.0.2.90.9900       ESTABLISHED\n"

static void calls_are(int n, const char *first, const char *second)
{
    assert(g_ncalls == n);
    assert(n < 1 || strcmp(g_calls[0], first) == 0);
    assert(n < 2 || strcmp(g_calls[1], second) == 0);
    g_ncalls = 0;
}

static void test_tunnel_peer(void)
{
    static const char del[] = "route delete -host 192.0.2.90";
    static const char add[] = "route add -host 192.0.2.90 203.0.113.129";
    char host[64];

    assert(ims_routes_parse_peer(CONNECTED, "203.0.113.129", host, sizeof(host)) && strcmp(host, "192.0.2.90") == 0);
    assert(!ims_routes_parse_peer(CONNECTED, "203.0.113.12", host, sizeof(host)));
    assert(!ims_routes_parse_peer("tcp6 0 0 2a00:1fa1:f871:4.50007 2a00:1fa4:40:111.5067 ESTABLISHED", "2a00:1fa1:f871:4", host, sizeof(host)));
    assert(!ims_routes_parse_peer("tcp 0 0 203.0.113.129.50005 *.* LISTEN", "203.0.113.129", host, sizeof(host)));
    assert(!ims_routes_parse_peer("", "203.0.113.129", host, sizeof(host)));

    remove(RUN_PATH "/ims-start.log");
    g_ncalls = 0;

    /* No IPv4 tunnel, or not registered: netstat is not even run. */
    g_netstat = SOCKETS CONNECTED;
    g_registered = 1;
    ims_routes_add_missing();
    g_tunnel_ip = "203.0.113.129";
    g_alias_has_tunnel_ip = 1;
    g_registered = 0;
    ims_routes_add_missing();
    assert(g_netstat_runs == 0);

    /* Registered, but no connection from the tunnel address yet: looks again on the next pass. */
    g_registered = 1;
    g_netstat = SOCKETS;
    ims_routes_add_missing();
    calls_are(0, NULL, NULL);
    g_netstat = SOCKETS CONNECTED;
    ims_routes_add_missing();
    calls_are(2, del, add);

    /* Quiet for a minute, then only the add, which fails while the route is there. */
    g_netstat_runs = 0;
    g_route_exists = 1;
    ims_routes_add_missing();
    calls_are(0, NULL, NULL);
    assert(g_netstat_runs == 0);
    g_now += PEER_ROUTE_CHECK_SEC;
    ims_routes_add_missing();
    calls_are(1, add, NULL);

    /* The route lives only as long as the registration: the next login gets another address. */
    g_route_exists = 0;
    g_registered = 0;
    ims_routes_add_missing();
    calls_are(1, del, NULL);
    ims_routes_add_missing();
    calls_are(0, NULL, NULL);
    g_registered = 1;
    ims_routes_add_missing();
    calls_are(2, del, add);

    /* The address moves to another interface: deleted and added again in one pass. */
    g_alias_has_tunnel_ip = 0;
    ims_routes_add_missing();
    assert(g_ncalls == 3 && strcmp(g_calls[2], add) == 0);
    g_ncalls = 0;

    /* Another P-CSCF: the old route goes. */
    g_netstat = "tcp 0 0 203.0.113.129.50004 192.0.2.91.9900 ESTABLISHED\n";
    g_now += PEER_ROUTE_CHECK_SEC;
    ims_routes_add_missing();
    assert(g_ncalls == 3 && strcmp(g_calls[0], del) == 0);
    assert(strcmp(g_calls[2], "route add -host 192.0.2.91 203.0.113.129") == 0);
    g_ncalls = 0;

    /* The tunnel goes: the route goes with it, once. */
    g_tunnel_ip = NULL;
    ims_routes_add_missing();
    calls_are(1, "route delete -host 192.0.2.91", NULL);
    ims_routes_add_missing();
    calls_are(0, NULL, NULL);

    /* An ims_rrm start clears it too. */
    g_tunnel_ip = "203.0.113.129";
    ims_routes_add_missing();
    g_ncalls = 0;
    ims_routes_clear();
    calls_are(1, "route delete -host 192.0.2.91", NULL);

    /* A daemon restart forgets the route, the file does not: the next ims_rrm start clears it, once. */
    ims_routes_add_missing();
    g_ncalls = 0;
    g_peer_host[0] = '\0';
    ims_routes_clear();
    calls_are(1, "route delete -host 192.0.2.91", NULL);
    ims_routes_clear();
    calls_are(0, NULL, NULL);

    /* Anything but an address in the file is ignored. */
    FILE *f = fopen(RUN_PATH "/tunnel-route", "w");
    fputs("-f\n", f);
    fclose(f);
    ims_routes_clear();
    calls_are(0, NULL, NULL);
    remove(RUN_PATH "/tunnel-route");
}

int main(void)
{
    char host[64], gateway[64];
    assert(ims_routes_parse_failure("add host 192.0.2.1: gateway 198.51.100.1: Permission denied\n", host, gateway));
    assert(strcmp(host, "192.0.2.1") == 0 && strcmp(gateway, "198.51.100.1") == 0);
    assert(ims_routes_parse_failure("add host 2a02:ce0:7:c000::c2b4: gateway 2a02:9b0:4106:d1f6:885b:9ef8:5c89:fcc3: Permission denied\n",
                               host, gateway));
    assert(strcmp(host, "2a02:ce0:7:c000::c2b4") == 0 && strcmp(gateway, "2a02:9b0:4106:d1f6:885b:9ef8:5c89:fcc3") == 0);
    assert(!ims_routes_parse_failure("delete host 2a02:ce0:7:c000::c2b4: Permission denied\n", host, gateway));
    assert(!ims_routes_parse_failure("route: writing to routing socket: Permission denied\n", host, gateway));
    assert(!ims_routes_parse_failure("add host 1.2.3.4;rm: gateway 5.6.7.8: Permission denied\n", host, gateway));

    /* The log as a tester's phone on Mobily wrote it: an IPv6 route needs -inet6. The gateway is the phone's own address. */
    mkdir(RUN_PATH, 0755);
    FILE *f = fopen(RUN_PATH "/ims-start.log", "w");
    assert(f);
    fputs("route: writing to routing socket: Permission denied\n"
          "delete host 2a02:ce0:7:c000::c2b4: Permission denied\n"
          "add host 2a02:ce0:7:c000::c2b4: gateway ::1: Permission denied\n",
          f);
    fclose(f);
    ims_routes_add_missing();
    assert(g_ncalls == 2);
    assert(strcmp(g_calls[0], "route delete -inet6 -host 2a02:ce0:7:c000::c2b4") == 0);
    assert(strcmp(g_calls[1], "route add -inet6 -host 2a02:ce0:7:c000::c2b4 ::1") == 0);

    /* Nothing new in the log and the address still on the same interface: nothing to do. */
    g_ncalls = 0;
    ims_routes_add_missing();
    assert(g_ncalls == 0);

    /* A handover moved the address to another interface: the route is deleted and added again, which binds it
       to that interface. Once only. */
    g_alias_first = 1;
    ims_routes_add_missing();
    assert(g_ncalls == 3);
    assert(strcmp(g_calls[0], "route delete -inet6 -host 2a02:ce0:7:c000::c2b4") == 0);
    assert(strcmp(g_calls[1], "route delete -inet6 -host 2a02:ce0:7:c000::c2b4") == 0);
    assert(strcmp(g_calls[2], "route add -inet6 -host 2a02:ce0:7:c000::c2b4 ::1") == 0);
    assert(strcmp(g_route_ifname, "alias0") == 0);
    g_ncalls = 0;
    ims_routes_add_missing();
    assert(g_ncalls == 0);

    /* A line whose gateway is no longer an address of this machine (written before a reload) is not applied. */
    f = fopen(RUN_PATH "/ims-start.log", "w");
    fputs("add host 10.0.0.1: gateway 198.51.100.1: Permission denied\n"
          "add host 10.0.0.3: gateway 127.0.0.1: Permission denied\n",
          f);
    fclose(f);
    g_ncalls = 0;
    ims_routes_add_missing();
    assert(g_ncalls == 2);
    assert(strcmp(g_calls[0], "route delete -host 10.0.0.3") == 0);
    assert(strcmp(g_calls[1], "route add -host 10.0.0.3 127.0.0.1") == 0);

    /* Every ims_rrm start deletes all the logged routes, whatever their gateway. */
    g_ncalls = 0;
    ims_routes_clear();
    assert(g_ncalls == 2);
    assert(strcmp(g_calls[0], "route delete -host 10.0.0.1") == 0);
    assert(strcmp(g_calls[1], "route delete -host 10.0.0.3") == 0);

    /* The next ims_rrm writes a new log and asks again. By the next pass that log may be as long as the old one was,
       or longer: its requests are read from the start all the same. */
    static const char *const logs[] = {"", "ims_rrm wrote more this time\n"};
    for (int i = 0; i < 2; i++)
    {
        f = fopen(RUN_PATH "/ims-start.log", "w");
        fprintf(f, "add host 10.0.0.%d: gateway 127.0.0.1: Permission denied\n"
                   "add host 10.0.0.1: gateway 198.51.100.1: Permission denied\n%s", 5 + i, logs[i]);
        fclose(f);
        g_ncalls = 0;
        ims_routes_add_missing();
        assert(g_ncalls == 2);
        assert(strcmp(g_calls[1], i ? "route add -host 10.0.0.6 127.0.0.1" : "route add -host 10.0.0.5 127.0.0.1") == 0);
        ims_routes_clear();
    }

    /* After a clear there is no gateway to watch, so a monitor pass deletes nothing. */
    g_ncalls = 0;
    ims_routes_delete_stale();
    assert(g_ncalls == 0);

    /* Only the /48 of a PDN address is logged, groups without zero padding. */
    const unsigned char pdn[16] = {0x26, 0x04, 0x55, 0x80, 0x04, 0x05, 0x2a, 0x93, 0xde, 0xad};
    char prefix[16];
    ims_routes_format_prefix48(pdn, prefix, sizeof(prefix));
    assert(strcmp(prefix, "2604:5580:405") == 0);

    /* A local IPv6 gateway is kept: no cleanup. */
    assert(address_is_local("::1"));

    test_tunnel_peer();
    rmdir(RUN_PATH);
    puts("route tests passed");
    return 0;
}
