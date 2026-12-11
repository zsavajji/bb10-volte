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

/* The interfaces the code sees: lo0 always holds ::1 and 127.0.0.1; g_alias_first puts an "alias0" with ::1
   ahead of it, as after a handover that moved the address. */
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
static int g_alias_first;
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
    *out = g_alias_first ? &alias : &lo6;
    return 0;
}
static void fake_freeifaddrs(struct ifaddrs *list) { (void)list; }
#define getifaddrs fake_getifaddrs
#define freeifaddrs fake_freeifaddrs

#include "../src/ims_routes.c"

static char g_calls[16][128];
static int g_ncalls;

int run_cmd_spawn(char *const argv[], const char *log_path)
{
    (void)log_path;
    char *out = g_calls[g_ncalls++];
    out[0] = '\0';
    for (int i = 0; argv[i]; i++)
        snprintf(out + strlen(out), 128 - strlen(out), "%s%s", i ? " " : "", argv[i]);
    return 0;
}

void log_msg(const char *fmt, ...)
{
    (void)fmt;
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

    remove(RUN_PATH "/ims-start.log");
    rmdir(RUN_PATH);
    puts("route tests passed");
    return 0;
}
